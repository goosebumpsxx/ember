/* util.h - growable buffers, string helpers, logging */
#ifndef EMBER_UTIL_H
#define EMBER_UTIL_H

#include <stddef.h>
#include <stdint.h>

#define EMBER_VERSION "0.1.0"

typedef struct {
    char  *p;
    size_t len, cap;
} buf_t;

void buf_init(buf_t *b);
void buf_free(buf_t *b);
void buf_reset(buf_t *b);
int  buf_append(buf_t *b, const void *data, size_t n);
int  buf_putc(buf_t *b, char c);
int  buf_puts(buf_t *b, const char *s);
int  buf_printf(buf_t *b, const char *fmt, ...);

char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
int   str_ieq(const char *a, const char *b);
int   str_nieq(const char *a, const char *b, size_t n);
const char *mem_find(const char *hay, size_t hlen, const char *needle);
void  hex_encode(const uint8_t *in, size_t n, char *out); /* out: 2n+1 */

enum { LOG_DEBUG, LOG_INFO, LOG_WARN, LOG_ERROR };
extern int g_log_level;
void log_msg(int level, const char *fmt, ...);

#endif
