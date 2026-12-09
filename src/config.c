#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat.h"
#include "util.h"

/* Prices are rough list-price estimates (USD / 1M tokens) used only for the
 * "estimated USD saved" stats. Override per provider in ember.conf. */
static provider_t *add_provider(config_t *c, const char *name, size_t len) {
    provider_t *p = config_provider(c, name, len);
    if (p) return p;
    if (c->nproviders >= MAX_PROVIDERS || len >= sizeof p->name) return NULL;
    p = &c->providers[c->nproviders++];
    memset(p, 0, sizeof *p);
    memcpy(p->name, name, len);
    p->name[len] = 0;
    p->kind = PK_OPENAI;
    p->ping_after_s = 270;
    p->idle_window_s = 1200;
    p->inject_cache_control = 1;
    p->ttl_days = -1;
    if (!strcmp(p->name, "anthropic")) {
        p->kind = PK_ANTHROPIC;
        p->keepalive = 1;
        snprintf(p->upstream, sizeof p->upstream, "https://api.anthropic.com");
        p->price_in = 3.0; p->price_out = 15.0; p->price_cache_read = 0.30; p->price_cache_write = 3.75;
    } else if (!strcmp(p->name, "deepseek")) {
        snprintf(p->upstream, sizeof p->upstream, "https://api.deepseek.com");
        p->price_in = 0.28; p->price_out = 0.42; p->price_cache_read = 0.028; p->price_cache_write = 0.28;
    } else if (!strcmp(p->name, "openai")) {
        snprintf(p->upstream, sizeof p->upstream, "https://api.openai.com");
        p->price_in = 2.5; p->price_out = 10.0; p->price_cache_read = 1.25; p->price_cache_write = 2.5;
    }
    return p;
}

provider_t *config_provider(config_t *c, const char *name, size_t len) {
    for (int i = 0; i < c->nproviders; i++)
        if (strlen(c->providers[i].name) == len && !memcmp(c->providers[i].name, name, len))
            return &c->providers[i];
    return NULL;
}

void config_defaults(config_t *c) {
    memset(c, 0, sizeof *c);
    snprintf(c->listen_host, sizeof c->listen_host, "127.0.0.1");
    c->listen_port = 8787;
    c->workers = 64;
    c->max_body_mb = 16;
    c->log_level = LOG_INFO;
    c->ttl_days = 30;
    c->max_db_mb = 2048;
    c->cache_nonzero_temperature = 0;
    c->cache_absent_temperature = 0;
    c->housekeeping_s = 600;
    c->max_sessions = 8;
    c->max_pings_per_hour = 60;
    c->ping_budget_usd_per_day = 1.0;
    add_provider(c, "anthropic", 9);
    add_provider(c, "deepseek", 8);
    add_provider(c, "openai", 6);
}

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    return s;
}

static int boolv(const char *v) {
    return str_ieq(v, "on") || str_ieq(v, "true") || str_ieq(v, "yes") || !strcmp(v, "1");
}

static int set_listen(config_t *c, const char *v) {
    const char *colon;
    if (v[0] == '[') {
        const char *rb = strchr(v, ']');
        if (!rb || rb[1] != ':') return -1;
        snprintf(c->listen_host, sizeof c->listen_host, "%.*s", (int)(rb - v - 1), v + 1);
        colon = rb + 1;
    } else {
        colon = strrchr(v, ':');
        if (!colon) return -1;
        snprintf(c->listen_host, sizeof c->listen_host, "%.*s", (int)(colon - v), v);
    }
    c->listen_port = atoi(colon + 1);
    return c->listen_port > 0 && c->listen_port < 65536 ? 0 : -1;
}

static int set_kv(config_t *c, const char *sec, const char *k, const char *v) {
    if (!strcmp(sec, "server")) {
        if (!strcmp(k, "listen")) return set_listen(c, v);
        if (!strcmp(k, "workers")) { c->workers = atoi(v); return 0; }
        if (!strcmp(k, "db")) { snprintf(c->db, sizeof c->db, "%s", v); return 0; }
        if (!strcmp(k, "max_body_mb")) { c->max_body_mb = atol(v); return 0; }
        if (!strcmp(k, "log_level")) {
            c->log_level = !strcmp(v, "debug") ? LOG_DEBUG : !strcmp(v, "warn") ? LOG_WARN
                         : !strcmp(v, "error") ? LOG_ERROR : LOG_INFO;
            return 0;
        }
    } else if (!strcmp(sec, "cache")) {
        if (!strcmp(k, "ttl_days")) { c->ttl_days = atoi(v); return 0; }
        if (!strcmp(k, "max_db_mb")) { c->max_db_mb = atol(v); return 0; }
        if (!strcmp(k, "cache_nonzero_temperature")) { c->cache_nonzero_temperature = boolv(v); return 0; }
        if (!strcmp(k, "cache_absent_temperature")) { c->cache_absent_temperature = boolv(v); return 0; }
        if (!strcmp(k, "housekeeping_s")) { c->housekeeping_s = atoi(v); return 0; }
    } else if (!strcmp(sec, "keepalive")) {
        if (!strcmp(k, "max_sessions")) { c->max_sessions = atoi(v); return 0; }
        if (!strcmp(k, "max_pings_per_hour")) { c->max_pings_per_hour = atoi(v); return 0; }
        if (!strcmp(k, "budget_usd_per_day")) { c->ping_budget_usd_per_day = atof(v); return 0; }
    } else if (!strcmp(sec, "normalize")) {
        if (!strcmp(k, "strip_line_prefix")) {
            snprintf(c->strip_line_prefix, sizeof c->strip_line_prefix, "%s", v);
            return 0;
        }
    } else if (!strncmp(sec, "provider.", 9)) {
        provider_t *p = add_provider(c, sec + 9, strlen(sec + 9));
        if (!p) return -1;
        if (!strcmp(k, "upstream")) {
            snprintf(p->upstream, sizeof p->upstream, "%s", v);
            size_t n = strlen(p->upstream);
            while (n && p->upstream[n - 1] == '/') p->upstream[--n] = 0;
            return 0;
        }
        if (!strcmp(k, "type")) { p->kind = str_ieq(v, "anthropic") ? PK_ANTHROPIC : PK_OPENAI; return 0; }
        if (!strcmp(k, "keepalive")) { p->keepalive = boolv(v); return 0; }
        if (!strcmp(k, "ping_after_s")) { p->ping_after_s = atoi(v); return 0; }
        if (!strcmp(k, "idle_window_s")) { p->idle_window_s = atoi(v); return 0; }
        if (!strcmp(k, "inject_cache_control")) { p->inject_cache_control = boolv(v); return 0; }
        if (!strcmp(k, "ttl_days")) { p->ttl_days = atoi(v); return 0; }
        if (!strcmp(k, "price_in")) { p->price_in = atof(v); return 0; }
        if (!strcmp(k, "price_out")) { p->price_out = atof(v); return 0; }
        if (!strcmp(k, "price_cache_read")) { p->price_cache_read = atof(v); return 0; }
        if (!strcmp(k, "price_cache_write")) { p->price_cache_write = atof(v); return 0; }
    }
    log_msg(LOG_WARN, "config: unknown key [%s] %s", sec, k);
    return 0;
}

int config_parse_string(config_t *c, const char *text) {
    char sec[64] = "";
    int lineno = 0;
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[1024];
        snprintf(line, sizeof line, "%.*s", (int)(len < sizeof line ? len : sizeof line - 1), p);
        p = nl ? nl + 1 : p + len;
        lineno++;
        char *s = trim(line);
        if (!*s || *s == '#' || *s == ';') continue;
        if (*s == '[') {
            char *e = strchr(s, ']');
            if (!e) { log_msg(LOG_ERROR, "config line %d: bad section", lineno); return -1; }
            *e = 0;
            snprintf(sec, sizeof sec, "%s", trim(s + 1));
            continue;
        }
        char *eq = strchr(s, '=');
        if (!eq) { log_msg(LOG_ERROR, "config line %d: expected key = value", lineno); return -1; }
        *eq = 0;
        char *k = trim(s), *v = trim(eq + 1);
        size_t vl = strlen(v);
        if (vl >= 2 && (v[0] == '"' || v[0] == '\'') && v[vl - 1] == v[0]) { v[vl - 1] = 0; v++; }
        if (set_kv(c, sec, k, v)) { log_msg(LOG_ERROR, "config line %d: bad value for %s", lineno, k); return -1; }
    }
    return 0;
}

int config_load(config_t *c, const char *path) {
    FILE *f = plat_fopen(path, "rb");
    if (!f) return -1;
    buf_t b;
    buf_init(&b);
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) buf_append(&b, tmp, n);
    fclose(f);
    snprintf(c->conf_path, sizeof c->conf_path, "%s", path);
    int rc = config_parse_string(c, b.p ? b.p : "");
    buf_free(&b);
    return rc;
}
