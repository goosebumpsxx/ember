/* stats.h - token usage extraction and counters */
#ifndef EMBER_STATS_H
#define EMBER_STATS_H

#include <stddef.h>

#include "config.h"
#include "util.h"

typedef struct {
    long long in;          /* uncached input tokens */
    long long out;
    long long cache_read;
    long long cache_write;
} usage_t;

void   usage_extract(const char *body, size_t len, int is_stream, usage_t *u);
double usage_cost(const usage_t *u, const provider_t *p);
int    response_complete(const char *body, size_t len, int is_stream);

enum { ST_HIT, ST_MISS, ST_BYPASS, ST_COALESCED, ST_ERROR };

void stats_init(void);
void stats_request(const char *provider, const char *model, int kind);
void stats_usage(const char *provider, const char *model, const usage_t *u, double saved_provider_usd);
void stats_saved_local(const char *provider, const char *model, double usd);
void stats_dump(buf_t *out); /* JSON object body fields, without braces */

#endif
