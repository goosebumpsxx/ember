/* cache.h - SQLite (WAL) response cache */
#ifndef EMBER_CACHE_H
#define EMBER_CACHE_H

#include <stddef.h>
#include <stdint.h>

#include "config.h"

typedef struct {
    int    status;
    char  *headers;
    size_t hlen;
    char  *body;
    size_t blen;
    int    is_stream;
    long long in_tokens, out_tokens;
} cache_entry_t;

int  cache_open(const char *path);
void cache_close(void);
int  cache_get(const uint8_t key[32], long ttl_s, cache_entry_t *e); /* 1 hit, 0 miss */
int  cache_put(const uint8_t key[32], const char *provider, const char *model, int status,
               const char *hdrs, size_t hlen, const char *body, size_t blen, int is_stream,
               long long in_tokens, long long out_tokens);
int  cache_flush(void);
int  cache_housekeep(const config_t *cfg);
int  cache_counts(long long *entries, long long *bytes);
void cache_entry_free(cache_entry_t *e);

#endif
