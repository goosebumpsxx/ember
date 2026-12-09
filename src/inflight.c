#include "inflight.h"

#include <stdlib.h>
#include <string.h>

#include "http.h"

struct inflight {
    uint8_t     key[32];
    mutex_t     mu;
    cond_t      cv;
    int         headers_ready, status, done, failed, refs, in_table;
    buf_t       headers, body;
    inflight_t *next;
};

static mutex_t     g_mu;
static inflight_t *g_head;

void inflight_init(void) { mutex_init(&g_mu); }

inflight_t *inflight_join(const uint8_t key[32], int *is_leader) {
    mutex_lock(&g_mu);
    for (inflight_t *f = g_head; f; f = f->next) {
        if (!memcmp(f->key, key, 32)) {
            mutex_lock(&f->mu);
            f->refs++;
            mutex_unlock(&f->mu);
            mutex_unlock(&g_mu);
            *is_leader = 0;
            return f;
        }
    }
    inflight_t *f = calloc(1, sizeof *f);
    if (!f) { mutex_unlock(&g_mu); return NULL; }
    memcpy(f->key, key, 32);
    mutex_init(&f->mu);
    cond_init(&f->cv);
    buf_init(&f->headers);
    buf_init(&f->body);
    f->refs = 1;
    f->in_table = 1;
    f->next = g_head;
    g_head = f;
    mutex_unlock(&g_mu);
    *is_leader = 1;
    return f;
}

void inflight_headers(inflight_t *f, int status, const char *h, size_t n) {
    mutex_lock(&f->mu);
    f->status = status;
    buf_append(&f->headers, h, n);
    f->headers_ready = 1;
    cond_broadcast(&f->cv);
    mutex_unlock(&f->mu);
}

void inflight_data(inflight_t *f, const char *p, size_t n) {
    mutex_lock(&f->mu);
    buf_append(&f->body, p, n);
    cond_broadcast(&f->cv);
    mutex_unlock(&f->mu);
}

void inflight_finish(inflight_t *f, int failed) {
    mutex_lock(&g_mu);
    for (inflight_t **pp = &g_head; *pp; pp = &(*pp)->next) {
        if (*pp == f) { *pp = f->next; break; }
    }
    f->in_table = 0;
    mutex_unlock(&g_mu);
    mutex_lock(&f->mu);
    f->done = 1;
    f->failed = failed;
    cond_broadcast(&f->cv);
    mutex_unlock(&f->mu);
}

void inflight_release(inflight_t *f) {
    mutex_lock(&f->mu);
    int last = --f->refs == 0;
    mutex_unlock(&f->mu);
    if (!last) return;
    buf_free(&f->headers);
    buf_free(&f->body);
    cond_destroy(&f->cv);
    mutex_destroy(&f->mu);
    free(f);
}

int inflight_follow(inflight_t *f, sock_t s) {
    size_t off = 0;
    int head_sent = 0, client_ok = 1;
    buf_t tmp;
    buf_init(&tmp);
    mutex_lock(&f->mu);
    for (;;) {
        if (!f->headers_ready && !f->done) { cond_wait(&f->cv, &f->mu); continue; }
        if (!f->headers_ready) { /* finished without a response */
            mutex_unlock(&f->mu);
            buf_free(&tmp);
            http_send_error(s, 502, "upstream request failed");
            return -1;
        }
        if (!head_sent) {
            int status = f->status;
            buf_reset(&tmp);
            buf_append(&tmp, f->headers.p, f->headers.len);
            mutex_unlock(&f->mu);
            if (http_send_head(s, status, tmp.p, tmp.len, "COALESCED")) client_ok = 0;
            head_sent = 1;
            mutex_lock(&f->mu);
            continue;
        }
        if (off < f->body.len) {
            size_t n = f->body.len - off;
            buf_reset(&tmp);
            buf_append(&tmp, f->body.p + off, n);
            off += n;
            mutex_unlock(&f->mu);
            if (client_ok && net_send_all(s, tmp.p, tmp.len)) client_ok = 0;
            mutex_lock(&f->mu);
            continue;
        }
        if (f->done) break;
        cond_wait(&f->cv, &f->mu);
    }
    int failed = f->failed;
    mutex_unlock(&f->mu);
    buf_free(&tmp);
    return failed ? -1 : 0;
}
