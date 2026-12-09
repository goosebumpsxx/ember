/* inflight.h - coalesce identical concurrent requests into one upstream call */
#ifndef EMBER_INFLIGHT_H
#define EMBER_INFLIGHT_H

#include <stdint.h>

#include "plat.h"
#include "util.h"

typedef struct inflight inflight_t;

void inflight_init(void);
/* Leader (*is_leader=1) must call inflight_finish; everyone calls inflight_release. */
inflight_t *inflight_join(const uint8_t key[32], int *is_leader);
void inflight_headers(inflight_t *f, int status, const char *hdrs, size_t n);
void inflight_data(inflight_t *f, const char *p, size_t n);
void inflight_finish(inflight_t *f, int failed);
void inflight_release(inflight_t *f);
/* Waiter: stream the leader's response to the client as it arrives. 0 ok, -1 failed. */
int inflight_follow(inflight_t *f, sock_t client);

#endif
