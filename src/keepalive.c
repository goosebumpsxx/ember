/* keepalive.c
 * A session is one agent conversation family: same API key + model + system + tools.
 * After each real request we remember its body. If no real request arrives for
 * ping_after_s, we resend that body with max_tokens=1 (non-streaming), which reads
 * the whole prefix from the provider cache and refreshes its TTL. Sessions idle for
 * longer than idle_window_s are dropped, so warming always stops on its own. */
#include "keepalive.h"

#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "plat.h"
#include "upstream.h"

#define MAX_HDRS 8

typedef struct {
    int               used;
    uint8_t           id[32];
    const provider_t *pv;
    char              url[600];
    char              model[96];
    hdr_t             hdrs[MAX_HDRS];
    int               nh;
    char             *body;
    size_t            blen;
    int64_t           last_real, last_ping;
    long long         pings, ping_failures;
    double            cost_usd, saved_usd;
    int               pinged_since_real;
    int               busy;
} sess_t;

static const config_t *g_cfg;
static sess_t         *g_tab;
static int             g_cap;
static mutex_t         g_mu;
static thread_t        g_thread;
static volatile int    g_stop;
static int             g_running;
static int64_t         g_hour_start, g_day_start;
static int             g_pings_hour;
static double          g_usd_day;
static long long       g_pings_total;
static double          g_cost_total, g_saved_total;

static const char *const k_keep_hdrs[] = {"x-api-key", "authorization", "api-key", "anthropic-version",
                                          "anthropic-beta", "openai-organization", "openai-project",
                                          "content-type", NULL};

static void sess_clear(sess_t *s) {
    for (int i = 0; i < s->nh; i++) {
        free((char *)s->hdrs[i].name);
        free((char *)s->hdrs[i].value);
    }
    free(s->body);
    memset(s, 0, sizeof *s);
}

/* Same request, cheapest possible answer. */
static char *make_ping_body(const char *fwd, size_t len, size_t *out_len) {
    json_t *root = json_parse(fwd, len);
    if (!root || root->type != J_OBJ) { json_free(root); return NULL; }
    json_obj_remove(root, "stream");
    json_obj_remove(root, "stream_options");
    /* extended thinking requires max_tokens > budget; drop it so 1 token is legal */
    json_obj_remove(root, "thinking");
    if (json_obj_get(root, "max_completion_tokens")) json_obj_set(root, "max_completion_tokens", json_new_num("1"));
    else if (json_obj_get(root, "max_output_tokens")) json_obj_set(root, "max_output_tokens", json_new_num("16"));
    else json_obj_set(root, "max_tokens", json_new_num("1"));
    buf_t b;
    buf_init(&b);
    json_dump(root, 1, &b);
    json_free(root);
    *out_len = b.len;
    return b.p;
}

void keepalive_touch(const provider_t *pv, const uint8_t id[32], const char *url, const http_req_t *req,
                     const char *fwd, size_t blen, const char *model, const usage_t *u) {
    if (!g_running || !pv->keepalive) return;
    size_t plen = 0;
    char *ping = make_ping_body(fwd, blen, &plen);
    if (!ping) return;
    int64_t now = now_ms();
    mutex_lock(&g_mu);
    sess_t *s = NULL, *oldest = NULL;
    for (int i = 0; i < g_cap; i++) {
        if (g_tab[i].used && !memcmp(g_tab[i].id, id, 32)) { s = &g_tab[i]; break; }
    }
    if (s && s->busy) { mutex_unlock(&g_mu); free(ping); return; } /* a ping is using it */
    if (!s) {
        for (int i = 0; i < g_cap && !s; i++)
            if (!g_tab[i].used) s = &g_tab[i];
        if (!s) {
            for (int i = 0; i < g_cap; i++)
                if (!g_tab[i].busy && (!oldest || g_tab[i].last_real < oldest->last_real)) oldest = &g_tab[i];
            if (!oldest) { mutex_unlock(&g_mu); free(ping); return; }
            sess_clear(oldest);
            s = oldest;
        }
        s->used = 1;
        memcpy(s->id, id, 32);
    } else if (s->pinged_since_real && u->cache_read > 0) {
        /* the ping kept the prefix warm: this read would otherwise have been a write */
        double saved = (double)u->cache_read * (pv->price_cache_write - pv->price_cache_read) / 1e6;
        s->saved_usd += saved;
        g_saved_total += saved;
    }
    for (int i = 0; i < s->nh; i++) {
        free((char *)s->hdrs[i].name);
        free((char *)s->hdrs[i].value);
    }
    s->nh = 0;
    for (int i = 0; i < req->nhdrs && s->nh < MAX_HDRS; i++) {
        for (int k = 0; k_keep_hdrs[k]; k++) {
            if (str_ieq(req->hdrs[i].name, k_keep_hdrs[k])) {
                s->hdrs[s->nh].name = xstrdup(req->hdrs[i].name);
                s->hdrs[s->nh].value = xstrdup(req->hdrs[i].value);
                s->nh++;
                break;
            }
        }
    }
    free(s->body);
    s->body = ping;
    s->blen = plen;
    s->pv = pv;
    snprintf(s->url, sizeof s->url, "%s", url);
    snprintf(s->model, sizeof s->model, "%s", model);
    s->last_real = now;
    s->pinged_since_real = 0;
    mutex_unlock(&g_mu);
}

typedef struct {
    sess_t *s;
} job_t;

void keepalive_tick(int64_t now) {
    job_t jobs[64];
    int nj = 0;
    mutex_lock(&g_mu);
    if (now - g_hour_start >= 3600000) { g_hour_start = now; g_pings_hour = 0; }
    if (now - g_day_start >= 86400000) { g_day_start = now; g_usd_day = 0; }
    for (int i = 0; i < g_cap; i++) {
        sess_t *s = &g_tab[i];
        if (!s->used || s->busy) continue;
        if (now - s->last_real > (int64_t)s->pv->idle_window_s * 1000) {
            log_msg(LOG_DEBUG, "keepalive: session idle, dropping (%s)", s->model);
            sess_clear(s);
            continue;
        }
        int64_t last = s->last_ping > s->last_real ? s->last_ping : s->last_real;
        if (now - last < (int64_t)s->pv->ping_after_s * 1000) continue;
        if (g_pings_hour >= g_cfg->max_pings_per_hour || g_usd_day >= g_cfg->ping_budget_usd_per_day) continue;
        if (nj >= (int)(sizeof jobs / sizeof jobs[0])) break;
        s->busy = 1;
        s->last_ping = now;
        g_pings_hour++;
        jobs[nj++].s = s;
    }
    mutex_unlock(&g_mu);

    for (int j = 0; j < nj; j++) {
        sess_t *s = jobs[j].s; /* busy: nobody else mutates it */
        up_result_t res;
        upstream_result_init(&res);
        upstream_call(s->url, "POST", s->hdrs, s->nh, s->body, s->blen, NULL, &res);
        usage_t u;
        usage_extract(res.body.p, res.body.len, 0, &u);
        double cost = usage_cost(&u, s->pv);
        int ok = res.ok && res.status == 200;
        log_msg(ok ? LOG_INFO : LOG_WARN, "keepalive: ping %s %s -> %d, cache_read=%lld cost=$%.5f", s->pv->name,
                s->model, res.status, u.cache_read, cost);
        upstream_result_free(&res);
        mutex_lock(&g_mu);
        s->busy = 0;
        s->pings++;
        s->cost_usd += cost;
        g_pings_total++;
        g_cost_total += cost;
        g_usd_day += cost;
        if (ok) s->pinged_since_real = 1;
        else if (++s->ping_failures >= 3) sess_clear(s); /* stop pinging a broken session */
        mutex_unlock(&g_mu);
    }
}

static void *ka_thread(void *arg) {
    (void)arg;
    int64_t next = now_ms() + 5000;
    while (!g_stop) {
        sleep_ms(250);
        int64_t now = now_ms();
        if (now >= next) {
            keepalive_tick(now);
            next = now + 5000;
        }
    }
    return NULL;
}

int keepalive_start(const config_t *cfg) {
    g_cfg = cfg;
    g_cap = cfg->max_sessions > 0 ? cfg->max_sessions : 1;
    g_tab = calloc((size_t)g_cap, sizeof *g_tab);
    if (!g_tab) return -1;
    mutex_init(&g_mu);
    g_hour_start = g_day_start = now_ms();
    g_stop = 0;
    g_running = 1;
    int any = 0;
    for (int i = 0; i < cfg->nproviders; i++) any |= cfg->providers[i].keepalive;
    if (any && thread_start(&g_thread, ka_thread, NULL)) return -1;
    if (!any) g_running = 2; /* table exists, no thread */
    return 0;
}

void keepalive_stop(void) {
    if (!g_running) return;
    g_stop = 1;
    if (g_running == 1) thread_join(g_thread);
    for (int i = 0; i < g_cap; i++) sess_clear(&g_tab[i]);
    free(g_tab);
    g_tab = NULL;
    g_running = 0;
    mutex_destroy(&g_mu);
}

void keepalive_dump(buf_t *b) {
    buf_puts(b, "\"keepalive\":{");
    if (!g_tab) { buf_puts(b, "\"enabled\":false}"); return; }
    mutex_lock(&g_mu);
    int64_t now = now_ms();
    buf_printf(b,
               "\"pings_sent\":%lld,\"ping_cost_usd\":%.5f,\"estimated_saved_usd\":%.5f,"
               "\"net_saved_usd\":%.5f,\"pings_this_hour\":%d,\"spent_today_usd\":%.5f,\"sessions\":[",
               g_pings_total, g_cost_total, g_saved_total, g_saved_total - g_cost_total, g_pings_hour, g_usd_day);
    int first = 1;
    for (int i = 0; i < g_cap; i++) {
        const sess_t *s = &g_tab[i];
        if (!s->used) continue;
        char id[17];
        hex_encode(s->id, 8, id);
        buf_printf(b, "%s{\"id\":\"%s\",\"provider\":", first ? "" : ",", id);
        json_dump_str(b, s->pv->name, strlen(s->pv->name));
        buf_puts(b, ",\"model\":");
        json_dump_str(b, s->model, strlen(s->model));
        buf_printf(b, ",\"idle_s\":%lld,\"pings\":%lld,\"cost_usd\":%.5f,\"saved_usd\":%.5f}",
                   (long long)((now - s->last_real) / 1000), s->pings, s->cost_usd, s->saved_usd);
        first = 0;
    }
    buf_puts(b, "]}");
    mutex_unlock(&g_mu);
}
