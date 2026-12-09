#include "stats.h"

#include <stdio.h>
#include <string.h>

#include "json.h"
#include "plat.h"

/* ---------- usage ---------- */

static void take(long long *d, long long v) {
    if (v > *d) *d = v;
}

static void from_usage_obj(const json_t *us, usage_t *u) {
    const json_t *x;
    /* Anthropic */
    if ((x = json_obj_get(us, "input_tokens"))) take(&u->in, json_int(x, 0));
    if ((x = json_obj_get(us, "output_tokens"))) take(&u->out, json_int(x, 0));
    if ((x = json_obj_get(us, "cache_read_input_tokens"))) take(&u->cache_read, json_int(x, 0));
    if ((x = json_obj_get(us, "cache_creation_input_tokens"))) take(&u->cache_write, json_int(x, 0));
    /* OpenAI / DeepSeek */
    if ((x = json_obj_get(us, "completion_tokens"))) take(&u->out, json_int(x, 0));
    const json_t *pt = json_obj_get(us, "prompt_tokens");
    if (pt) {
        long long cached = 0;
        const json_t *d = json_obj_get(us, "prompt_tokens_details");
        if (d && (x = json_obj_get(d, "cached_tokens"))) cached = json_int(x, 0);
        if ((x = json_obj_get(us, "prompt_cache_hit_tokens"))) cached = json_int(x, 0);
        take(&u->in, json_int(pt, 0) - cached);
        take(&u->cache_read, cached);
    }
}

static void usage_from_json(const json_t *j, usage_t *u) {
    if (!j || j->type != J_OBJ) return;
    const json_t *us = json_obj_get(j, "usage");
    if (us && us->type == J_OBJ) from_usage_obj(us, u);
    const json_t *m = json_obj_get(j, "message"); /* Anthropic message_start */
    if (m && m->type == J_OBJ && (us = json_obj_get(m, "usage")) && us->type == J_OBJ) from_usage_obj(us, u);
    const json_t *r = json_obj_get(j, "response"); /* OpenAI Responses API stream */
    if (r && r->type == J_OBJ && (us = json_obj_get(r, "usage")) && us->type == J_OBJ) from_usage_obj(us, u);
}

void usage_extract(const char *body, size_t len, int is_stream, usage_t *u) {
    memset(u, 0, sizeof *u);
    if (!body || !len) return;
    if (!is_stream) {
        json_t *j = json_parse(body, len);
        usage_from_json(j, u);
        json_free(j);
        return;
    }
    const char *p = body, *e = body + len;
    while (p < e) {
        const char *nl = memchr(p, '\n', (size_t)(e - p));
        const char *le = nl ? nl : e;
        if (le - p > 5 && !memcmp(p, "data:", 5)) {
            const char *d = p + 5;
            while (d < le && *d == ' ') d++;
            size_t dl = (size_t)(le - d);
            if (dl && d[dl - 1] == '\r') dl--;
            if (dl && d[0] == '{' && mem_find(d, dl, "usage")) {
                json_t *j = json_parse(d, dl);
                usage_from_json(j, u);
                json_free(j);
            }
        }
        p = nl ? nl + 1 : e;
    }
}

double usage_cost(const usage_t *u, const provider_t *p) {
    return ((double)u->in * p->price_in + (double)u->out * p->price_out +
            (double)u->cache_read * p->price_cache_read + (double)u->cache_write * p->price_cache_write) / 1e6;
}

int response_complete(const char *body, size_t len, int is_stream) {
    if (!body || !len) return 0;
    if (!is_stream) {
        json_t *j = json_parse(body, len);
        int ok = j != NULL;
        json_free(j);
        return ok;
    }
    return mem_find(body, len, "event: message_stop") || mem_find(body, len, "\"type\":\"message_stop\"") ||
           mem_find(body, len, "data: [DONE]") || mem_find(body, len, "event: response.completed");
}

/* ---------- counters ---------- */

#define MAX_ROWS 256

typedef struct {
    char      provider[32], model[96];
    long long requests, hits, misses, bypass, coalesced, errors;
    long long in, out, cache_read, cache_write;
    double    saved_local, saved_provider;
} row_t;

static row_t   g_rows[MAX_ROWS];
static int     g_nrows;
static mutex_t g_mu;
static int64_t g_start;

void stats_init(void) {
    mutex_init(&g_mu);
    g_start = wall_s();
}

static row_t *row(const char *prov, const char *model) {
    if (!model || !*model) model = "(none)";
    for (int i = 0; i < g_nrows; i++)
        if (!strcmp(g_rows[i].provider, prov) && !strcmp(g_rows[i].model, model)) return &g_rows[i];
    if (g_nrows >= MAX_ROWS) model = "(other)";
    for (int i = 0; i < g_nrows; i++)
        if (!strcmp(g_rows[i].provider, prov) && !strcmp(g_rows[i].model, model)) return &g_rows[i];
    if (g_nrows >= MAX_ROWS) return &g_rows[MAX_ROWS - 1];
    row_t *r = &g_rows[g_nrows++];
    memset(r, 0, sizeof *r);
    snprintf(r->provider, sizeof r->provider, "%s", prov);
    snprintf(r->model, sizeof r->model, "%s", model);
    return r;
}

void stats_request(const char *prov, const char *model, int kind) {
    mutex_lock(&g_mu);
    row_t *r = row(prov, model);
    r->requests++;
    switch (kind) {
    case ST_HIT: r->hits++; break;
    case ST_MISS: r->misses++; break;
    case ST_BYPASS: r->bypass++; break;
    case ST_COALESCED: r->coalesced++; break;
    default: r->errors++; break;
    }
    mutex_unlock(&g_mu);
}

void stats_usage(const char *prov, const char *model, const usage_t *u, double saved_provider) {
    mutex_lock(&g_mu);
    row_t *r = row(prov, model);
    r->in += u->in;
    r->out += u->out;
    r->cache_read += u->cache_read;
    r->cache_write += u->cache_write;
    r->saved_provider += saved_provider;
    mutex_unlock(&g_mu);
}

void stats_saved_local(const char *prov, const char *model, double usd) {
    mutex_lock(&g_mu);
    row(prov, model)->saved_local += usd;
    mutex_unlock(&g_mu);
}

static void dump_row(buf_t *b, const row_t *r, int with_names) {
    buf_putc(b, '{');
    if (with_names) {
        buf_puts(b, "\"provider\":");
        json_dump_str(b, r->provider, strlen(r->provider));
        buf_puts(b, ",\"model\":");
        json_dump_str(b, r->model, strlen(r->model));
        buf_putc(b, ',');
    }
    buf_printf(b,
               "\"requests\":%lld,\"local_hits\":%lld,\"local_misses\":%lld,\"bypassed\":%lld,"
               "\"coalesced\":%lld,\"errors\":%lld,\"input_tokens\":%lld,\"output_tokens\":%lld,"
               "\"provider_cache_read_tokens\":%lld,\"provider_cache_write_tokens\":%lld,"
               "\"saved_usd_local_cache\":%.4f,\"saved_usd_provider_cache\":%.4f}",
               r->requests, r->hits, r->misses, r->bypass, r->coalesced, r->errors, r->in, r->out, r->cache_read,
               r->cache_write, r->saved_local, r->saved_provider);
}

void stats_dump(buf_t *b) {
    mutex_lock(&g_mu);
    row_t tot;
    memset(&tot, 0, sizeof tot);
    for (int i = 0; i < g_nrows; i++) {
        const row_t *r = &g_rows[i];
        tot.requests += r->requests; tot.hits += r->hits; tot.misses += r->misses;
        tot.bypass += r->bypass; tot.coalesced += r->coalesced; tot.errors += r->errors;
        tot.in += r->in; tot.out += r->out; tot.cache_read += r->cache_read; tot.cache_write += r->cache_write;
        tot.saved_local += r->saved_local; tot.saved_provider += r->saved_provider;
    }
    buf_printf(b, "\"uptime_s\":%lld,\"totals\":", (long long)(wall_s() - g_start));
    dump_row(b, &tot, 0);
    buf_puts(b, ",\"by_model\":[");
    for (int i = 0; i < g_nrows; i++) {
        if (i) buf_putc(b, ',');
        dump_row(b, &g_rows[i], 1);
    }
    buf_putc(b, ']');
    mutex_unlock(&g_mu);
}
