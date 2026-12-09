/* config.h - ember.conf (INI) */
#ifndef EMBER_CONFIG_H
#define EMBER_CONFIG_H

#include <stddef.h>

#define MAX_PROVIDERS 16

enum { PK_OPENAI = 0, PK_ANTHROPIC = 1 };

typedef struct {
    char   name[32];
    char   upstream[256];
    int    kind;                 /* PK_ANTHROPIC or PK_OPENAI (any OpenAI-compatible API) */
    int    keepalive;
    int    ping_after_s;
    int    idle_window_s;
    int    inject_cache_control;
    int    ttl_days;             /* local cache TTL; -1 = use [cache] ttl_days */
    double price_in, price_out;  /* USD per million tokens, for savings estimates */
    double price_cache_read, price_cache_write;
} provider_t;

typedef struct {
    char   listen_host[64];
    int    listen_port;
    int    workers;
    char   db[512];
    char   conf_path[512];
    long   max_body_mb;
    int    log_level;

    int    ttl_days;
    long   max_db_mb;
    int    cache_nonzero_temperature;
    int    cache_absent_temperature;
    int    housekeeping_s;

    int    max_sessions;
    int    max_pings_per_hour;
    double ping_budget_usd_per_day;

    char   strip_line_prefix[128]; /* drop system-prompt lines starting with this (e.g. "Current time:") */

    provider_t providers[MAX_PROVIDERS];
    int        nproviders;
} config_t;

void        config_defaults(config_t *c);
int         config_parse_string(config_t *c, const char *text);
int         config_load(config_t *c, const char *path);
provider_t *config_provider(config_t *c, const char *name, size_t len);

#endif
