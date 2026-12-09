#include "normalize.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "sha256.h"

static void rtrim_str(json_t *s) {
    while (s->slen) {
        char c = s->str[s->slen - 1];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') s->slen--;
        else break;
    }
    s->str[s->slen] = 0;
}

/* Drop every line whose first non-blank text starts with prefix. */
static void strip_prefix_lines(json_t *s, const char *prefix) {
    size_t pl = strlen(prefix);
    if (!pl) return;
    buf_t out;
    buf_init(&out);
    buf_append(&out, "", 0);
    const char *p = s->str, *e = s->str + s->slen;
    int changed = 0;
    while (p < e) {
        const char *nl = memchr(p, '\n', (size_t)(e - p));
        const char *le = nl ? nl + 1 : e;
        const char *q = p;
        while (q < le && (*q == ' ' || *q == '\t')) q++;
        if ((size_t)(le - q) >= pl && !memcmp(q, prefix, pl)) changed = 1;
        else buf_append(&out, p, (size_t)(le - p));
        p = le;
    }
    if (changed) {
        free(s->str);
        s->str = out.p;
        s->slen = out.len;
    } else buf_free(&out);
}

static void clean_text(json_t *s, const config_t *c) {
    if (!s || s->type != J_STR) return;
    strip_prefix_lines(s, c->strip_line_prefix);
    rtrim_str(s);
}

static void clean_blocks(json_t *content, const config_t *c) {
    if (!content) return;
    if (content->type == J_STR) { clean_text(content, c); return; }
    if (content->type != J_ARR) return;
    for (size_t i = 0; i < content->n; i++) {
        json_t *b = content->items[i];
        if (b->type == J_OBJ && json_is_str(json_obj_get(b, "type"), "text"))
            clean_text(json_obj_get(b, "text"), c);
    }
}

static void clean_system(json_t *root, int anthropic, const config_t *c) {
    if (anthropic) { clean_blocks(json_obj_get(root, "system"), c); return; }
    json_t *msgs = json_obj_get(root, "messages");
    if (!msgs || msgs->type != J_ARR) return;
    for (size_t i = 0; i < msgs->n; i++) {
        json_t *m = msgs->items[i];
        json_t *role = json_obj_get(m, "role");
        if (json_is_str(role, "system") || json_is_str(role, "developer"))
            clean_blocks(json_obj_get(m, "content"), c);
    }
}

/* ---- Anthropic cache_control injection ---- */

static json_t *ephemeral(void) {
    json_t *o = json_new(J_OBJ);
    json_obj_set(o, "type", json_new_str("ephemeral"));
    return o;
}

static int block_can_cache(const json_t *b) {
    if (!b || b->type != J_OBJ) return 0;
    const json_t *t = json_obj_get(b, "type");
    if (json_is_str(t, "thinking") || json_is_str(t, "redacted_thinking")) return 0;
    if (json_is_str(t, "text")) {
        const json_t *tx = json_obj_get(b, "text");
        if (!tx || tx->type != J_STR || !tx->slen) return 0; /* empty text can't carry a breakpoint */
    }
    return 1;
}

static int mark_last(json_t *arr) {
    for (size_t i = arr->n; i-- > 0;) {
        if (block_can_cache(arr->items[i])) {
            json_obj_set(arr->items[i], "cache_control", ephemeral());
            return 1;
        }
    }
    return 0;
}

/* Turn a string field into [{"type":"text","text":...}] so it can carry a breakpoint. */
static json_t *string_to_blocks(json_t *parent, const char *key) {
    json_t *s = json_obj_get(parent, key);
    if (!s || s->type != J_STR || !s->slen) return s;
    json_t *blk = json_new(J_OBJ);
    json_obj_set(blk, "type", json_new_str("text"));
    json_obj_set(blk, "text", json_new_strn(s->str, s->slen));
    json_t *arr = json_new(J_ARR);
    json_arr_push(arr, blk);
    json_obj_set(parent, key, arr); /* frees s */
    return arr;
}

int inject_anthropic_cache_control(void *vroot) {
    json_t *root = vroot;
    if (!root || root->type != J_OBJ || json_contains_key(root, "cache_control")) return 0;
    int n = 0;
    json_t *tools = json_obj_get(root, "tools");
    if (tools && tools->type == J_ARR && tools->n) n += mark_last(tools);
    json_t *sys = string_to_blocks(root, "system");
    if (sys && sys->type == J_ARR && sys->n) n += mark_last(sys);
    json_t *msgs = json_obj_get(root, "messages");
    if (msgs && msgs->type == J_ARR && msgs->n) {
        json_t *last = msgs->items[msgs->n - 1];
        if (last->type == J_OBJ) {
            json_t *c = string_to_blocks(last, "content");
            if (c && c->type == J_ARR && c->n) n += mark_last(c);
        }
    }
    return n;
}

/* ---- keys ---- */

static void upd_str(sha256_ctx *c, const char *s) {
    sha256_update(c, s, strlen(s) + 1); /* include NUL as separator */
}

int normalize_request(const config_t *cfg, const provider_t *pv, const char *path,
                      const char *akh, const char *body, size_t len, norm_t *o) {
    memset(o, 0, sizeof *o);
    buf_init(&o->forward);
    buf_init(&o->keybody);
    json_t *root = json_parse(body, len);
    if (!root || root->type != J_OBJ) { json_free(root); return -1; }

    json_t *m = json_obj_get(root, "model");
    if (m && m->type == J_STR) snprintf(o->model, sizeof o->model, "%s", m->str);
    json_t *st = json_obj_get(root, "stream");
    o->stream = st && st->type == J_TRUE;
    json_t *t = json_obj_get(root, "temperature");
    if (t && t->type == J_NUM) { o->has_temp = 1; o->temp = json_num(t); }

    int anth = pv->kind == PK_ANTHROPIC;
    clean_system(root, anth, cfg);
    if (anth && pv->inject_cache_control) o->injected = inject_anthropic_cache_control(root);
    json_dump(root, 1, &o->forward);

    /* session = same account + model + system + tools (one agent conversation family) */
    {
        sha256_ctx c;
        buf_t tmp;
        buf_init(&tmp);
        sha256_init(&c);
        upd_str(&c, akh);
        upd_str(&c, pv->name);
        upd_str(&c, o->model);
        json_dump(json_obj_get(root, "system"), 1, &tmp);
        buf_putc(&tmp, 0);
        json_dump(json_obj_get(root, "tools"), 1, &tmp);
        if (!anth) { /* OpenAI-style: system lives in messages[0] */
            json_t *msgs = json_obj_get(root, "messages");
            if (msgs && msgs->type == J_ARR && msgs->n) json_dump(msgs->items[0], 1, &tmp);
        }
        sha256_update(&c, tmp.p, tmp.len);
        sha256_final(&c, o->session);
        buf_free(&tmp);
    }

    /* fields that never change the model's output */
    json_obj_remove(root, "stream");
    json_obj_remove(root, "stream_options");
    json_obj_remove(root, "request_id");
    json_obj_remove(root, "user");
    json_t *md = json_obj_get(root, "metadata");
    if (md && md->type == J_OBJ) {
        json_obj_remove(md, "user_id");
        if (!md->n) json_obj_remove(root, "metadata");
    }
    json_dump(root, 1, &o->keybody);
    json_free(root);

    sha256_ctx c;
    sha256_init(&c);
    upd_str(&c, "ember-v1");
    upd_str(&c, pv->name);
    upd_str(&c, path);
    upd_str(&c, akh);
    upd_str(&c, o->model);
    upd_str(&c, o->stream ? "stream" : "json"); /* replay must match the response format */
    sha256_update(&c, o->keybody.p, o->keybody.len);
    sha256_final(&c, o->key);
    return 0;
}

void norm_free(norm_t *n) {
    buf_free(&n->forward);
    buf_free(&n->keybody);
}

int norm_temperature_cacheable(const config_t *cfg, const norm_t *n) {
    if (n->has_temp) return n->temp == 0.0 || cfg->cache_nonzero_temperature;
    return cfg->cache_absent_temperature || cfg->cache_nonzero_temperature;
}
