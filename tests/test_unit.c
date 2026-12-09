/* Unit tests: normalization, keys, injection, JSON, SHA-256, config, cache, usage, HTTP parsing. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cache.h"
#include "config.h"
#include "http.h"
#include "json.h"
#include "normalize.h"
#include "plat.h"
#include "sha256.h"
#include "stats.h"
#include "util.h"

static int g_fail, g_run;
#define CHECK(c)                                                         \
    do {                                                                 \
        g_run++;                                                         \
        if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } \
    } while (0)

static void test_sha256(void) {
    uint8_t h[32];
    char hx[65];
    sha256("abc", 3, h);
    hex_encode(h, 32, hx);
    CHECK(!strcmp(hx, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    sha256("", 0, h);
    hex_encode(h, 32, hx);
    CHECK(!strcmp(hx, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
}

static void test_json(void) {
    const char *in = "{ \"b\" : 1.50, \"a\": [true, null, \"x\\u00e9\\n\", {\"z\":0,\"y\":-2e3}] }";
    json_t *j = json_parse(in, strlen(in));
    CHECK(j != NULL);
    buf_t b;
    buf_init(&b);
    json_dump(j, 1, &b);
    CHECK(!strcmp(b.p, "{\"a\":[true,null,\"x\xc3\xa9\\n\",{\"y\":-2e3,\"z\":0}],\"b\":1.50}"));
    json_free(j);
    buf_free(&b);
    CHECK(json_parse("{\"a\":}", 6) == NULL);
    CHECK(json_parse("[1,]", 4) == NULL);
    CHECK(json_parse("01x", 3) == NULL);
    CHECK(json_parse("\"\\ud83d\\ude00\"", 14) != NULL);
    /* deep nesting is rejected, not a stack overflow */
    char deep[2001];
    memset(deep, '[', 2000);
    deep[2000] = 0;
    CHECK(json_parse(deep, 2000) == NULL);
}

static config_t cfg;

static void test_normalize_keys(void) {
    provider_t *pv = config_provider(&cfg, "anthropic", 9);
    norm_t a, b, c, d;
    const char *ra = "{\"model\":\"claude-x\",\"max_tokens\":10,\"temperature\":0,"
                     "\"system\":\"You are helpful.   \\n\",\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}],"
                     "\"stream\":true,\"metadata\":{\"user_id\":\"u1\"}}";
    const char *rb = "{ \"messages\" : [ {\"content\":\"hi\", \"role\":\"user\"} ],\n \"stream\":true,"
                     " \"system\":\"You are helpful.\", \"temperature\":0, \"max_tokens\":10,"
                     " \"model\":\"claude-x\", \"metadata\":{\"user_id\":\"someone-else\"}}";
    const char *rc = "{\"model\":\"claude-x\",\"max_tokens\":10,\"temperature\":0,\"system\":\"You are helpful.\","
                     "\"messages\":[{\"role\":\"user\",\"content\":\"hello\"}],\"stream\":true}";
    CHECK(normalize_request(&cfg, pv, "/v1/messages", "k1", ra, strlen(ra), &a) == 0);
    CHECK(normalize_request(&cfg, pv, "/v1/messages", "k1", rb, strlen(rb), &b) == 0);
    CHECK(normalize_request(&cfg, pv, "/v1/messages", "k1", rc, strlen(rc), &c) == 0);
    CHECK(normalize_request(&cfg, pv, "/v1/messages", "k2", ra, strlen(ra), &d) == 0);
    CHECK(!memcmp(a.key, b.key, 32));             /* same meaning -> same key */
    CHECK(!strcmp(a.keybody.p, b.keybody.p));     /* canonical form ignores order/whitespace/user_id */
    CHECK(memcmp(a.key, c.key, 32) != 0);          /* different message -> different key */
    CHECK(memcmp(a.key, d.key, 32) != 0);          /* different API key -> never shared */
    CHECK(!memcmp(a.session, c.session, 32));     /* same system/tools -> same keep-alive session */
    CHECK(a.stream == 1 && a.has_temp && a.temp == 0.0);
    CHECK(!strcmp(a.model, "claude-x"));
    CHECK(a.injected == 2); /* system + last message */
    CHECK(mem_find(a.forward.p, a.forward.len, "\"cache_control\":{\"type\":\"ephemeral\"}") != NULL);
    CHECK(mem_find(a.forward.p, a.forward.len, "helpful.   ") == NULL); /* trailing space trimmed */
    norm_free(&a); norm_free(&b); norm_free(&c); norm_free(&d);
}

static void test_injection(void) {
    const char *in = "{\"tools\":[{\"name\":\"a\"},{\"name\":\"b\"}],\"system\":[{\"type\":\"text\",\"text\":\"S\"}],"
                     "\"messages\":[{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"q\"},"
                     "{\"type\":\"text\",\"text\":\"\"}]}]}";
    json_t *j = json_parse(in, strlen(in));
    CHECK(inject_anthropic_cache_control(j) == 3);
    json_t *tools = json_obj_get(j, "tools");
    CHECK(json_obj_get(tools->items[1], "cache_control") != NULL);
    CHECK(json_obj_get(tools->items[0], "cache_control") == NULL);
    json_t *content = json_obj_get(json_obj_get(j, "messages")->items[0], "content");
    CHECK(json_obj_get(content->items[0], "cache_control") != NULL); /* skipped the empty block */
    CHECK(json_obj_get(content->items[1], "cache_control") == NULL);
    /* agent already set breakpoints: leave the request alone */
    CHECK(inject_anthropic_cache_control(j) == 0);
    json_free(j);
}

static void test_openai_and_temperature(void) {
    provider_t *pv = config_provider(&cfg, "openai", 6);
    norm_t a;
    const char *r = "{\"model\":\"gpt\",\"messages\":[{\"role\":\"system\",\"content\":\"Rules  \"}],\"temperature\":0.7}";
    CHECK(normalize_request(&cfg, pv, "/v1/chat/completions", "k", r, strlen(r), &a) == 0);
    CHECK(a.injected == 0 && !mem_find(a.forward.p, a.forward.len, "cache_control"));
    CHECK(!norm_temperature_cacheable(&cfg, &a));
    cfg.cache_nonzero_temperature = 1;
    CHECK(norm_temperature_cacheable(&cfg, &a));
    cfg.cache_nonzero_temperature = 0;
    norm_free(&a);
    CHECK(normalize_request(&cfg, pv, "/x", "k", "not json", 8, &a) == -1);
}

static void test_strip_prefix(void) {
    config_t c2;
    config_defaults(&c2);
    snprintf(c2.strip_line_prefix, sizeof c2.strip_line_prefix, "Current time:");
    provider_t *pv = config_provider(&c2, "anthropic", 9);
    const char *r1 = "{\"model\":\"m\",\"system\":\"Be nice.\\nCurrent time: 10:01\\nBye\",\"messages\":[]}";
    const char *r2 = "{\"model\":\"m\",\"system\":\"Be nice.\\nCurrent time: 11:57\\nBye\",\"messages\":[]}";
    norm_t a, b;
    normalize_request(&c2, pv, "/v1/messages", "k", r1, strlen(r1), &a);
    normalize_request(&c2, pv, "/v1/messages", "k", r2, strlen(r2), &b);
    CHECK(!memcmp(a.key, b.key, 32));
    CHECK(!mem_find(a.forward.p, a.forward.len, "Current time"));
    norm_free(&a);
    norm_free(&b);
}

static void test_config(void) {
    config_t c;
    config_defaults(&c);
    const char *txt = "# comment\n[server]\nlisten = 0.0.0.0:9000\nworkers=3\n"
                      "[cache]\nttl_days = 7\ncache_nonzero_temperature = yes\n"
                      "[provider.openrouter]\nupstream = https://openrouter.ai/api/\nkeepalive = on\n"
                      "[provider.anthropic]\nping_after_s = 100\n";
    CHECK(config_parse_string(&c, txt) == 0);
    CHECK(!strcmp(c.listen_host, "0.0.0.0") && c.listen_port == 9000 && c.workers == 3);
    CHECK(c.ttl_days == 7 && c.cache_nonzero_temperature == 1);
    provider_t *p = config_provider(&c, "openrouter", 10);
    CHECK(p && !strcmp(p->upstream, "https://openrouter.ai/api") && p->keepalive && p->kind == PK_OPENAI);
    CHECK(config_provider(&c, "anthropic", 9)->ping_after_s == 100);
    CHECK(config_provider(&c, "anthropic", 9)->kind == PK_ANTHROPIC);
    CHECK(config_parse_string(&c, "[server]\nlisten = nope\n") != 0);
    CHECK(config_parse_string(&c, "[server]\nlisten = [::1]:8080\n") == 0 && c.listen_port == 8080 &&
          !strcmp(c.listen_host, "::1"));
}

static void test_cache(void) {
    char path[] = "ember_test_cache.db";
    remove(path);
    CHECK(cache_open(path) == 0);
    uint8_t k[32] = {1, 2, 3};
    cache_entry_t e;
    CHECK(cache_get(k, 3600, &e) == 0);
    CHECK(cache_put(k, "anthropic", "m", 200, "Content-Type: x\r\n", 17, "body", 4, 0, 10, 5) == 0);
    CHECK(cache_get(k, 3600, &e) == 1);
    CHECK(e.status == 200 && e.blen == 4 && !memcmp(e.body, "body", 4) && e.in_tokens == 10 && e.out_tokens == 5);
    cache_entry_free(&e);
    long long n, bytes;
    cache_counts(&n, &bytes);
    CHECK(n == 1 && bytes == 4);
    CHECK(cache_get(k, -10, &e) == 0); /* expired */
    CHECK(cache_housekeep(&cfg) == 0);
    CHECK(cache_flush() == 0);
    CHECK(cache_get(k, 3600, &e) == 0);
    cache_close();
    remove(path);
    remove("ember_test_cache.db-wal");
    remove("ember_test_cache.db-shm");
}

static void test_usage(void) {
    const char *sse =
        "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":12,"
        "\"cache_read_input_tokens\":3000,\"cache_creation_input_tokens\":0,\"output_tokens\":1}}}\n\n"
        "event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"delta\":{\"text\":\"hi\"}}\n\n"
        "event: message_delta\ndata: {\"type\":\"message_delta\",\"usage\":{\"output_tokens\":42}}\n\n"
        "event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n";
    usage_t u;
    usage_extract(sse, strlen(sse), 1, &u);
    CHECK(u.in == 12 && u.cache_read == 3000 && u.out == 42 && u.cache_write == 0);
    CHECK(response_complete(sse, strlen(sse), 1));
    CHECK(!response_complete(sse, 100, 1));
    const char *oa = "{\"usage\":{\"prompt_tokens\":2000,\"completion_tokens\":7,"
                     "\"prompt_tokens_details\":{\"cached_tokens\":1536}}}";
    usage_extract(oa, strlen(oa), 0, &u);
    CHECK(u.in == 464 && u.cache_read == 1536 && u.out == 7);
    const char *ds = "{\"usage\":{\"prompt_tokens\":100,\"completion_tokens\":1,\"prompt_cache_hit_tokens\":64,"
                     "\"prompt_cache_miss_tokens\":36}}";
    usage_extract(ds, strlen(ds), 0, &u);
    CHECK(u.in == 36 && u.cache_read == 64);
}

static void test_http_parse(void) {
    char head[] = "POST /anthropic/v1/messages?beta=true HTTP/1.1\r\nHost: x\r\nX-Api-Key:  secret \r\n"
                  "Content-Length: 2\r\n";
    http_req_t r;
    memset(&r, 0, sizeof r);
    CHECK(http_parse_head(head, &r) == 0);
    CHECK(!strcmp(r.method, "POST") && !strcmp(r.path, "/anthropic/v1/messages?beta=true"));
    CHECK(r.nhdrs == 3 && !strcmp(http_hdr(&r, "x-api-key"), "secret"));
    char bad[] = "GARBAGE\r\n";
    CHECK(http_parse_head(bad, &r) == 400);
    char abs[] = "GET http://127.0.0.1:8787/ember/health HTTP/1.1\r\n";
    CHECK(http_parse_head(abs, &r) == 0 && !strcmp(r.path, "/ember/health"));
}

int main(void) {
    plat_init();
    g_log_level = LOG_ERROR;
    config_defaults(&cfg);
    test_sha256();
    test_json();
    test_normalize_keys();
    test_injection();
    test_openai_and_temperature();
    test_strip_prefix();
    test_config();
    test_cache();
    test_usage();
    test_http_parse();
    printf("%d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
