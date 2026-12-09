/* normalize.h - canonical JSON, cache keys, Anthropic cache_control injection */
#ifndef EMBER_NORMALIZE_H
#define EMBER_NORMALIZE_H

#include <stdint.h>

#include "config.h"
#include "util.h"

typedef struct {
    buf_t   forward;   /* body sent upstream (canonical + injected breakpoints) */
    buf_t   keybody;   /* body used for the cache key (volatile fields removed) */
    char    model[96];
    int     stream;
    int     has_temp;
    double  temp;
    int     injected;  /* number of cache_control breakpoints ember added */
    uint8_t key[32];
    uint8_t session[32];
} norm_t;

/* Returns 0, or -1 if the body is not a JSON object (then forward raw, no caching). */
int  normalize_request(const config_t *cfg, const provider_t *pv, const char *path,
                       const char *apikey_hash, const char *body, size_t len, norm_t *out);
void norm_free(norm_t *n);
int  norm_temperature_cacheable(const config_t *cfg, const norm_t *n);

/* Exposed for tests */
int inject_anthropic_cache_control(void *json_root);

#endif
