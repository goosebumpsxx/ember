#include "upstream.h"

#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>

#include "plat.h"

/* A shared handle keeps TLS connections and DNS warm across requests. */
static CURLSH *g_share;
static mutex_t g_locks[CURL_LOCK_DATA_LAST];

static void share_lock(CURL *h, curl_lock_data d, curl_lock_access a, void *u) {
    (void)h; (void)a; (void)u;
    mutex_lock(&g_locks[d]);
}

static void share_unlock(CURL *h, curl_lock_data d, void *u) {
    (void)h; (void)u;
    mutex_unlock(&g_locks[d]);
}

int upstream_init(void) {
    if (curl_global_init(CURL_GLOBAL_DEFAULT)) return -1;
    for (int i = 0; i < CURL_LOCK_DATA_LAST; i++) mutex_init(&g_locks[i]);
    g_share = curl_share_init();
    if (!g_share) return -1;
    curl_share_setopt(g_share, CURLSHOPT_LOCKFUNC, share_lock);
    curl_share_setopt(g_share, CURLSHOPT_UNLOCKFUNC, share_unlock);
    curl_share_setopt(g_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
    curl_share_setopt(g_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
    curl_share_setopt(g_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_CONNECT);
    return 0;
}

void upstream_cleanup(void) {
    if (g_share) curl_share_cleanup(g_share);
    g_share = NULL;
    curl_global_cleanup();
}

void upstream_result_init(up_result_t *r) {
    memset(r, 0, sizeof *r);
    buf_init(&r->headers);
    buf_init(&r->body);
}

void upstream_result_free(up_result_t *r) {
    buf_free(&r->headers);
    buf_free(&r->body);
}

typedef struct {
    up_sink_t   *sink;
    up_result_t *res;
    int          status;
} uctx_t;

static const char *const k_resp_skip[] = {"transfer-encoding", "content-length", "connection", "keep-alive",
                                          "content-encoding", "proxy-connection", "alt-svc", NULL};
static const char *const k_req_skip[] = {"host", "connection", "content-length", "transfer-encoding",
                                         "accept-encoding", "expect", "keep-alive", "proxy-connection",
                                         "proxy-authorization", "te", "upgrade", "x-ember", NULL};

static int in_list(const char *const *list, const char *name, size_t n) {
    for (int i = 0; list[i]; i++)
        if (strlen(list[i]) == n && str_nieq(name, list[i], n)) return 1;
    return 0;
}

static size_t on_header(char *b, size_t sz, size_t nm, void *ud) {
    uctx_t *u = ud;
    size_t len = sz * nm;
    if (len >= 5 && !memcmp(b, "HTTP/", 5)) {
        buf_reset(&u->res->headers); /* new response (e.g. after 100 Continue) */
        const char *sp = memchr(b, ' ', len);
        u->status = sp ? atoi(sp + 1) : 0;
        return len;
    }
    const char *colon = memchr(b, ':', len);
    if (!colon || len <= 2) return len;
    if (in_list(k_resp_skip, b, (size_t)(colon - b))) return len;
    size_t l = len;
    while (l && (b[l - 1] == '\r' || b[l - 1] == '\n')) l--;
    buf_append(&u->res->headers, b, l);
    buf_puts(&u->res->headers, "\r\n");
    return len;
}

static void ensure_headers(uctx_t *u) {
    if (u->res->headers_sent) return;
    u->res->headers_sent = 1;
    u->res->status = u->status;
    if (u->sink && u->sink->on_headers)
        u->sink->on_headers(u->sink->ud, u->status, u->res->headers.p ? u->res->headers.p : "",
                            u->res->headers.len);
}

static size_t on_write(char *b, size_t sz, size_t nm, void *ud) {
    uctx_t *u = ud;
    size_t len = sz * nm;
    ensure_headers(u);
    if (buf_append(&u->res->body, b, len)) return 0;
    if (u->sink && u->sink->on_data) u->sink->on_data(u->sink->ud, b, len);
    return len;
}

int upstream_call(const char *url, const char *method, const hdr_t *hdrs, int nh,
                  const char *body, size_t blen, up_sink_t *sink, up_result_t *res) {
    CURL *c = curl_easy_init();
    if (!c) { snprintf(res->err, sizeof res->err, "curl init failed"); return -1; }
    struct curl_slist *hl = NULL;
    buf_t line;
    buf_init(&line);
    for (int i = 0; i < nh; i++) {
        if (in_list(k_req_skip, hdrs[i].name, strlen(hdrs[i].name))) continue;
        buf_reset(&line);
        buf_printf(&line, "%s: %s", hdrs[i].name, hdrs[i].value);
        hl = curl_slist_append(hl, line.p);
    }
    buf_free(&line);
    hl = curl_slist_append(hl, "Expect:");
    hl = curl_slist_append(hl, "Accept-Encoding: identity");

    uctx_t u = {sink, res, 0};
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_SHARE, g_share);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hl);
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, &u);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &u);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 600L);
    curl_easy_setopt(c, CURLOPT_TCP_NODELAY, 1L);
    if (!strcmp(method, "GET") && !blen) {
        curl_easy_setopt(c, CURLOPT_HTTPGET, 1L);
    } else {
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, body ? body : "");
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)blen);
        if (strcmp(method, "POST")) curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, method);
    }
    CURLcode rc = curl_easy_perform(c);
    if (rc == CURLE_OK) {
        ensure_headers(&u); /* empty bodies */
        res->ok = 1;
    } else {
        snprintf(res->err, sizeof res->err, "%s", curl_easy_strerror(rc));
        res->status = u.status;
    }
    curl_slist_free_all(hl);
    curl_easy_cleanup(c);
    return res->ok ? 0 : -1;
}
