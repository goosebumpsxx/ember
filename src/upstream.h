/* upstream.h - libcurl forwarding with a byte tee */
#ifndef EMBER_UPSTREAM_H
#define EMBER_UPSTREAM_H

#include "http.h"
#include "util.h"

typedef struct {
    /* called once, before the first body byte; hdrs = forwardable "Name: v\r\n" lines */
    void (*on_headers)(void *ud, int status, const char *hdrs, size_t len);
    void (*on_data)(void *ud, const char *p, size_t n);
    void *ud;
} up_sink_t;

typedef struct {
    int   status;
    int   ok;           /* transfer completed without a transport error */
    int   headers_sent; /* on_headers was called */
    buf_t headers;
    buf_t body;
    char  err[256];
} up_result_t;

int  upstream_init(void);
void upstream_cleanup(void);

void upstream_result_init(up_result_t *r);
void upstream_result_free(up_result_t *r);

/* Request headers in hdrs are forwarded except hop-by-hop ones and X-Ember. */
int upstream_call(const char *url, const char *method, const hdr_t *hdrs, int nh,
                  const char *body, size_t blen, up_sink_t *sink, up_result_t *res);

#endif
