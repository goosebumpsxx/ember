#include "util.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int g_log_level = LOG_INFO;

void buf_init(buf_t *b) { b->p = NULL; b->len = b->cap = 0; }
void buf_free(buf_t *b) { free(b->p); buf_init(b); }
void buf_reset(buf_t *b) { b->len = 0; if (b->p) b->p[0] = 0; }

static int buf_grow(buf_t *b, size_t need) {
    if (b->len + need + 1 <= b->cap) return 0;
    size_t nc = b->cap ? b->cap : 256;
    while (nc < b->len + need + 1) {
        if (nc > SIZE_MAX / 2) return -1;
        nc *= 2;
    }
    char *np = realloc(b->p, nc);
    if (!np) return -1;
    b->p = np;
    b->cap = nc;
    return 0;
}

int buf_append(buf_t *b, const void *data, size_t n) {
    if (buf_grow(b, n)) return -1;
    if (n) memcpy(b->p + b->len, data, n);
    b->len += n;
    b->p[b->len] = 0;
    return 0;
}

int buf_putc(buf_t *b, char c) { return buf_append(b, &c, 1); }
int buf_puts(buf_t *b, const char *s) { return buf_append(b, s, strlen(s)); }

int buf_printf(buf_t *b, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0 || buf_grow(b, (size_t)n)) { va_end(ap2); return -1; }
    vsnprintf(b->p + b->len, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    b->len += (size_t)n;
    return 0;
}

char *xstrndup(const char *s, size_t n) {
    char *d = malloc(n + 1);
    if (!d) return NULL;
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

char *xstrdup(const char *s) { return s ? xstrndup(s, strlen(s)) : NULL; }

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

int str_nieq(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (lower((unsigned char)a[i]) != lower((unsigned char)b[i])) return 0;
        if (!a[i]) return 1;
    }
    return 1;
}

int str_ieq(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    return la == lb && str_nieq(a, b, la);
}

const char *mem_find(const char *hay, size_t hlen, const char *needle) {
    size_t nl = strlen(needle);
    if (!nl || nl > hlen) return NULL;
    for (size_t i = 0; i + nl <= hlen; i++)
        if (hay[i] == needle[0] && !memcmp(hay + i, needle, nl)) return hay + i;
    return NULL;
}

void hex_encode(const uint8_t *in, size_t n, char *out) {
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = hx[in[i] >> 4];
        out[2 * i + 1] = hx[in[i] & 15];
    }
    out[2 * n] = 0;
}

void log_msg(int level, const char *fmt, ...) {
    static const char *names[] = {"debug", "info", "warn", "error"};
    if (level < g_log_level) return;
    char ts[32];
    time_t t = time(NULL);
    struct tm tmv;
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tmv);
    char line[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s [%s] %s\n", ts, names[level], line);
}
