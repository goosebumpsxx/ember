#include "http.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "util.h"

static char *trim_sp(char *s, char *e) {
    while (s < e && (*s == ' ' || *s == '\t')) s++;
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
    *e = 0;
    return s;
}

int http_parse_head(char *head, http_req_t *r) {
    char *line = head;
    char *eol = strstr(line, "\r\n");
    if (!eol) return 400;
    *eol = 0;
    char *sp1 = strchr(line, ' ');
    if (!sp1 || sp1 - line >= (long)sizeof r->method || sp1 == line) return 400;
    memcpy(r->method, line, (size_t)(sp1 - line));
    r->method[sp1 - line] = 0;
    char *target = sp1 + 1;
    char *sp2 = strchr(target, ' ');
    if (!sp2 || sp2 == target) return 400;
    *sp2 = 0;
    if (strncmp(sp2 + 1, "HTTP/1.", 7)) return 505;
    if (target[0] != '/') {
        /* absolute-form: http://host/path -> /path */
        char *p = strstr(target, "://");
        p = p ? strchr(p + 3, '/') : NULL;
        if (!p) return 400;
        target = p;
    }
    r->path = target;
    r->nhdrs = 0;
    line = eol + 2;
    while (*line) {
        eol = strstr(line, "\r\n");
        if (!eol) eol = line + strlen(line);
        if (eol == line) break;
        char *colon = memchr(line, ':', (size_t)(eol - line));
        if (!colon || colon == line) return 400;
        if (r->nhdrs >= HTTP_MAX_HEADERS) return 431;
        char *next = *eol ? eol + 2 : eol;
        *colon = 0;
        r->hdrs[r->nhdrs].name = trim_sp(line, colon);
        r->hdrs[r->nhdrs].value = trim_sp(colon + 1, eol);
        r->nhdrs++;
        line = next;
    }
    return 0;
}

const char *http_hdr(const http_req_t *r, const char *name) {
    for (int i = 0; i < r->nhdrs; i++)
        if (str_ieq(r->hdrs[i].name, name)) return r->hdrs[i].value;
    return NULL;
}

void http_req_free(http_req_t *r) {
    free(r->head);
    free(r->body);
    r->head = r->body = NULL;
}

int http_read_request(sock_t s, http_req_t *r, size_t max_body) {
    memset(r, 0, sizeof *r);
    buf_t b;
    buf_init(&b);
    char tmp[8192];
    const char *end = NULL;
    while (!end) {
        long k = net_recv(s, tmp, sizeof tmp);
        if (k <= 0) { buf_free(&b); return -1; }
        buf_append(&b, tmp, (size_t)k);
        end = mem_find(b.p, b.len, "\r\n\r\n");
        if (!end && b.len > HTTP_MAX_HEAD) { buf_free(&b); return 431; }
    }
    size_t head_len = (size_t)(end - b.p) + 4;
    if (head_len > HTTP_MAX_HEAD) { buf_free(&b); return 431; }
    size_t extra = b.len - head_len;

    /* split off any body bytes that arrived with the head */
    char *pre = NULL;
    if (extra) {
        pre = malloc(extra);
        if (!pre) { buf_free(&b); return 500; }
        memcpy(pre, b.p + head_len, extra);
    }
    b.p[head_len - 2] = 0; /* keep the final header's CRLF */
    r->head = b.p;
    int rc = http_parse_head(r->head, r);
    if (rc) { free(pre); return rc; }

    const char *te = http_hdr(r, "transfer-encoding");
    if (te && !str_ieq(te, "identity")) { free(pre); return 411; }
    const char *cl = http_hdr(r, "content-length");
    unsigned long long len = 0;
    if (cl) {
        char *ep;
        len = strtoull(cl, &ep, 10);
        if (ep == cl || *ep) { free(pre); return 400; }
        if (len > max_body) { free(pre); return 413; }
    }
    r->body = malloc((size_t)len + 1);
    if (!r->body) { free(pre); return 500; }
    size_t have = extra < len ? extra : (size_t)len;
    if (have) memcpy(r->body, pre, have);
    free(pre);
    while (have < len) {
        long k = net_recv(s, r->body + have, (size_t)len - have);
        if (k <= 0) return -1;
        have += (size_t)k;
    }
    r->body[len] = 0;
    r->body_len = (size_t)len;
    return 0;
}

const char *http_reason(int st) {
    switch (st) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    case 505: return "HTTP Version Not Supported";
    case 529: return "Overloaded";
    default: return "Status";
    }
}

int http_send_head(sock_t s, int status, const char *hdrs, size_t hlen, const char *ember_status) {
    buf_t b;
    buf_init(&b);
    buf_printf(&b, "HTTP/1.1 %d %s\r\n", status, http_reason(status));
    if (hdrs && hlen) buf_append(&b, hdrs, hlen);
    if (ember_status) buf_printf(&b, "X-Ember-Status: %s\r\n", ember_status);
    buf_puts(&b, "Connection: close\r\n\r\n");
    int rc = net_send_all(s, b.p, b.len);
    buf_free(&b);
    return rc;
}

int http_send_simple(sock_t s, int status, const char *ctype, const char *body, size_t len) {
    char h[256];
    int n = snprintf(h, sizeof h, "Content-Type: %s\r\nContent-Length: %lu\r\n", ctype, (unsigned long)len);
    if (http_send_head(s, status, h, (size_t)n, NULL)) return -1;
    return len ? net_send_all(s, body, len) : 0;
}

int http_send_error(sock_t s, int status, const char *msg) {
    buf_t b;
    buf_init(&b);
    buf_puts(&b, "{\"type\":\"error\",\"error\":{\"type\":\"ember_error\",\"message\":");
    json_dump_str(&b, msg, strlen(msg));
    buf_puts(&b, "}}");
    int rc = http_send_simple(s, status, "application/json", b.p, b.len);
    buf_free(&b);
    return rc;
}
