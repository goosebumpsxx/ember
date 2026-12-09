/* keepalive.h - keep provider prompt caches warm for active sessions */
#ifndef EMBER_KEEPALIVE_H
#define EMBER_KEEPALIVE_H

#include <stdint.h>

#include "config.h"
#include "http.h"
#include "stats.h"
#include "util.h"

int  keepalive_start(const config_t *cfg);
void keepalive_stop(void);

/* Record a successful real request for a session (only for providers with keepalive on). */
void keepalive_touch(const provider_t *pv, const uint8_t session[32], const char *url, const http_req_t *req,
                     const char *fwd_body, size_t blen, const char *model, const usage_t *u);

/* Run one scheduler pass at time now_ms (exposed so tests can drive a fake clock). */
void keepalive_tick(int64_t now);
void keepalive_dump(buf_t *out); /* "keepalive":{...} JSON member */

#endif
