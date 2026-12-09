/* http.h - minimal HTTP/1.1 request parsing and response writing toward agents */
#ifndef EMBER_HTTP_H
#define EMBER_HTTP_H

#include <stddef.h>

#include "plat.h"

#define HTTP_MAX_HEAD    (64 * 1024)
#define HTTP_MAX_HEADERS 100

typedef struct {
    const char *name, *value;
} hdr_t;

typedef struct {
    char   method[16];
    char  *path;
    hdr_t  hdrs[HTTP_MAX_HEADERS];
    int    nhdrs;
    char  *body;
    size_t body_len;
    char  *head; /* owned buffer that name/value/path point into */
} http_req_t;

/* Parse a header block (request line + headers, NUL-terminated, modified in place).
 * Returns 0 or an HTTP error status. */
int http_parse_head(char *head, http_req_t *r);

/* Read one request. Returns 0 ok, -1 connection closed/timeout, or an HTTP error status. */
int  http_read_request(sock_t s, http_req_t *r, size_t max_body);
void http_req_free(http_req_t *r);
const char *http_hdr(const http_req_t *r, const char *name);

const char *http_reason(int status);
int http_send_head(sock_t s, int status, const char *hdrs, size_t hlen, const char *ember_status);
int http_send_simple(sock_t s, int status, const char *ctype, const char *body, size_t len);
int http_send_error(sock_t s, int status, const char *msg);

#endif
