#include "server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cache.h"
#include "http.h"
#include "inflight.h"
#include "keepalive.h"
#include "normalize.h"
#include "plat.h"
#include "sha256.h"
#include "stats.h"
#include "upstream.h"
#include "util.h"

static config_t    *g_cfg;
static volatile int g_stop;

/* ---------- connection queue ---------- */

#define QCAP 1024
static sock_t  g_q[QCAP];
static int     g_qh, g_qn;
static mutex_t g_qmu;
static cond_t  g_qcv;

static int q_push(sock_t s) {
    mutex_lock(&g_qmu);
    if (g_qn == QCAP) { mutex_unlock(&g_qmu); return -1; }
    g_q[(g_qh + g_qn++) % QCAP] = s;
    cond_broadcast(&g_qcv);
    mutex_unlock(&g_qmu);
    return 0;
}

static sock_t q_pop(void) {
    mutex_lock(&g_qmu);
    while (!g_qn && !g_stop) cond_timedwait(&g_qcv, &g_qmu, 500);
    sock_t s = SOCK_INVALID;
    if (g_qn) { s = g_q[g_qh]; g_qh = (g_qh + 1) % QCAP; g_qn--; }
    mutex_unlock(&g_qmu);
    return s;
}

/* ---------- client sink (tee upstream bytes to the agent) ---------- */

typedef struct {
    sock_t      s;
    inflight_t *inf;
    int         client_ok;
    const char *tag;
} csink_t;

static void cs_headers(void *ud, int status, const char *h, size_t n) {
    csink_t *c = ud;
    if (c->inf) inflight_headers(c->inf, status, h, n);
    if (c->client_ok && http_send_head(c->s, status, h, n, c->tag)) c->client_ok = 0;
}

static void cs_data(void *ud, const char *p, size_t n) {
    csink_t *c = ud;
    if (c->inf) inflight_data(c->inf, p, n);
    /* keep downloading even if the agent went away: waiters and the cache still want it */
    if (c->client_ok && net_send_all(c->s, p, n)) c->client_ok = 0;
}

/* ---------- admin endpoints ---------- */

static void send_json(sock_t s, int status, buf_t *b) {
    http_send_simple(s, status, "application/json", b->p ? b->p : "{}", b->len);
}

static void admin(sock_t s, const http_req_t *r) {
    buf_t b;
    buf_init(&b);
    if (!strcmp(r->path, "/ember/health")) {
        buf_printf(&b, "{\"status\":\"ok\",\"version\":\"%s\"}", EMBER_VERSION);
        send_json(s, 200, &b);
    } else if (!strcmp(r->path, "/ember/stats")) {
        long long entries = 0, bytes = 0;
        cache_counts(&entries, &bytes);
        buf_printf(&b, "{\"version\":\"%s\",", EMBER_VERSION);
        stats_dump(&b);
        buf_putc(&b, ',');
        keepalive_dump(&b);
        buf_printf(&b, ",\"local_cache\":{\"entries\":%lld,\"body_bytes\":%lld}}", entries, bytes);
        send_json(s, 200, &b);
    } else if (!strcmp(r->path, "/ember/flush")) {
        if (strcmp(r->method, "POST")) http_send_error(s, 405, "use POST");
        else if (!net_peer_is_loopback(s)) http_send_error(s, 403, "flush is allowed from localhost only");
        else {
            int ok = cache_flush() == 0;
            log_msg(LOG_INFO, "cache flushed via API");
            buf_printf(&b, "{\"flushed\":%s}", ok ? "true" : "false");
            send_json(s, ok ? 200 : 500, &b);
        }
    } else {
        http_send_error(s, 404, "unknown ember endpoint");
    }
    buf_free(&b);
}

/* ---------- request pipeline ---------- */

static void api_key_hash(const http_req_t *r, char out[65]) {
    const char *k = http_hdr(r, "x-api-key");
    if (!k) k = http_hdr(r, "authorization");
    if (!k) k = http_hdr(r, "api-key");
    if (!k) { snprintf(out, 65, "anon"); return; }
    uint8_t h[32];
    sha256(k, strlen(k), h);
    hex_encode(h, 32, out);
}

static void handle(sock_t s) {
    http_req_t r;
    norm_t n;
    int have_norm = 0;
    memset(&n, 0, sizeof n);
    int rc = http_read_request(s, &r, (size_t)g_cfg->max_body_mb * 1024 * 1024);
    if (rc) {
        if (rc > 0) http_send_error(s, rc, http_reason(rc));
        http_req_free(&r);
        return;
    }
    if (!strncmp(r.path, "/ember/", 7)) { admin(s, &r); goto done; }

    const char *rest = NULL;
    provider_t *pv = router_match(g_cfg, r.path, &rest);
    if (!pv) { http_send_error(s, 404, "unknown route: use /{provider}/... (see ember.conf)"); goto done; }

    char url[2048];
    snprintf(url, sizeof url, "%s%s", pv->upstream, rest);
    char akh[65];
    api_key_hash(&r, akh);
    const char *mode = http_hdr(&r, "x-ember");
    int force = mode && str_ieq(mode, "force");
    int bypass = mode && str_ieq(mode, "bypass");
    int refresh = mode && str_ieq(mode, "refresh");

    if (r.body_len && !strcmp(r.method, "POST"))
        have_norm = normalize_request(g_cfg, pv, rest, akh, r.body, r.body_len, &n) == 0;
    const char *fwd = have_norm ? n.forward.p : r.body;
    size_t flen = have_norm ? n.forward.len : r.body_len;
    const char *model = have_norm ? n.model : "";
    int cacheable = have_norm && !bypass && (force || refresh || norm_temperature_cacheable(g_cfg, &n));
    long ttl = (long)(pv->ttl_days >= 0 ? pv->ttl_days : g_cfg->ttl_days) * 86400L;

    /* 1. local cache */
    if (cacheable && !refresh) {
        cache_entry_t e;
        if (cache_get(n.key, ttl, &e)) {
            http_send_head(s, e.status, e.headers, e.hlen, "HIT");
            net_send_all(s, e.body, e.blen);
            double saved = ((double)e.in_tokens * pv->price_in + (double)e.out_tokens * pv->price_out) / 1e6;
            stats_request(pv->name, model, ST_HIT);
            stats_saved_local(pv->name, model, saved);
            log_msg(LOG_INFO, "%s %s -> HIT (%s, saved ~$%.4f)", r.method, r.path, model, saved);
            cache_entry_free(&e);
            goto done;
        }
    }

    /* 2. join an identical in-flight request */
    inflight_t *inf = NULL;
    int leader = 1;
    if (cacheable) {
        inf = inflight_join(n.key, &leader);
        if (inf && !leader) {
            inflight_follow(inf, s);
            inflight_release(inf);
            stats_request(pv->name, model, ST_COALESCED);
            log_msg(LOG_INFO, "%s %s -> COALESCED (%s)", r.method, r.path, model);
            goto done;
        }
    }

    /* 3. upstream, teeing bytes to the agent */
    csink_t cs = {s, inf, 1, cacheable ? "MISS" : "BYPASS"};
    up_sink_t sink = {cs_headers, cs_data, &cs};
    up_result_t res;
    upstream_result_init(&res);
    int64_t t0 = now_ms();
    upstream_call(url, r.method, r.hdrs, r.nhdrs, fwd, flen, &sink, &res);
    if (!res.headers_sent) http_send_error(s, 502, res.err[0] ? res.err : "upstream request failed");

    int is_stream = res.headers.p && (mem_find(res.headers.p, res.headers.len, "text/event-stream") != NULL);
    int complete = res.ok && res.status == 200 && response_complete(res.body.p, res.body.len, is_stream);
    usage_t u;
    usage_extract(res.body.p, res.body.len, is_stream, &u);

    /* store before releasing waiters so later arrivals find it in the cache */
    if (cacheable && complete)
        cache_put(n.key, pv->name, model, res.status, res.headers.p, res.headers.len, res.body.p, res.body.len,
                  is_stream, u.in + u.cache_read + u.cache_write, u.out);
    if (inf) {
        inflight_finish(inf, !res.ok);
        inflight_release(inf);
    }

    int failed = !res.ok || res.status >= 400;
    stats_request(pv->name, model, failed ? ST_ERROR : cacheable ? ST_MISS : ST_BYPASS);
    if (res.ok) stats_usage(pv->name, model, &u, (double)u.cache_read * (pv->price_in - pv->price_cache_read) / 1e6);
    if (have_norm && !failed && pv->keepalive)
        keepalive_touch(pv, n.session, url, &r, fwd, flen, model, &u);

    log_msg(failed ? LOG_WARN : LOG_INFO, "%s %s -> %d %s (%s) %lldms in=%lld out=%lld cache_read=%lld cache_write=%lld%s%s",
            r.method, r.path, res.status, cs.tag, model, (long long)(now_ms() - t0), u.in, u.out, u.cache_read,
            u.cache_write, res.err[0] ? " err=" : "", res.err);
    upstream_result_free(&res);

done:
    if (have_norm) norm_free(&n);
    http_req_free(&r);
}

/* ---------- threads ---------- */

static void *worker(void *arg) {
    (void)arg;
    while (!g_stop) {
        sock_t s = q_pop();
        if (s == SOCK_INVALID) continue;
        handle(s);
        net_close(s);
    }
    return NULL;
}

static void *housekeeper(void *arg) {
    (void)arg;
    int64_t next = now_ms() + 5000;
    while (!g_stop) {
        sleep_ms(250);
        if (now_ms() >= next) {
            cache_housekeep(g_cfg);
            next = now_ms() + (int64_t)g_cfg->housekeeping_s * 1000;
        }
    }
    return NULL;
}

void server_stop(void) { g_stop = 1; }

int server_run(config_t *cfg) {
    g_cfg = cfg;
    g_stop = 0;
    mutex_init(&g_qmu);
    cond_init(&g_qcv);
    inflight_init();

    sock_t ls = net_listen(cfg->listen_host, cfg->listen_port);
    if (ls == SOCK_INVALID) {
        log_msg(LOG_ERROR, "cannot listen on %s:%d", cfg->listen_host, cfg->listen_port);
        return -1;
    }
    if (!strcmp(cfg->listen_host, "0.0.0.0") || !strcmp(cfg->listen_host, "::")) {
        log_msg(LOG_WARN, "*************************************************************");
        log_msg(LOG_WARN, "* ember is listening on ALL interfaces (%s).", cfg->listen_host);
        log_msg(LOG_WARN, "* Anyone on your network can use it and read cached prompts.");
        log_msg(LOG_WARN, "* Bind to 127.0.0.1 or a LAN address unless you mean this.");
        log_msg(LOG_WARN, "*************************************************************");
    }

    int nw = cfg->workers > 0 ? cfg->workers : 1;
    thread_t *ws = calloc((size_t)nw, sizeof *ws);
    thread_t hk;
    if (!ws) return -1;
    for (int i = 0; i < nw; i++) thread_start(&ws[i], worker, NULL);
    thread_start(&hk, housekeeper, NULL);

    log_msg(LOG_INFO, "ember %s listening on http://%s:%d (%d workers)", EMBER_VERSION, cfg->listen_host,
            cfg->listen_port, nw);
    for (int i = 0; i < cfg->nproviders; i++) {
        const provider_t *p = &cfg->providers[i];
        log_msg(LOG_INFO, "  /%s -> %s%s", p->name, p->upstream, p->keepalive ? "  [keep-alive]" : "");
    }

    while (!g_stop) {
        if (net_wait_readable(ls, 500) <= 0) continue;
        sock_t c = net_accept(ls);
        if (c == SOCK_INVALID) continue;
        net_set_timeouts(c, 120000);
        if (q_push(c)) {
            http_send_error(c, 503, "ember is overloaded");
            net_close(c);
        }
    }

    log_msg(LOG_INFO, "shutting down...");
    net_close(ls);
    mutex_lock(&g_qmu);
    cond_broadcast(&g_qcv);
    mutex_unlock(&g_qmu);
    for (int i = 0; i < nw; i++) thread_join(ws[i]);
    thread_join(hk);
    free(ws);
    return 0;
}
