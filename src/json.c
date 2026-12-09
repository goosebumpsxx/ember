#include "json.h"

#include <stdlib.h>
#include <string.h>

#define MAX_DEPTH 256

typedef struct {
    const char *s, *e;
    int depth;
} P;

json_t *json_new(int type) {
    json_t *j = calloc(1, sizeof *j);
    if (j) j->type = type;
    return j;
}

json_t *json_new_strn(const char *s, size_t n) {
    json_t *j = json_new(J_STR);
    if (!j) return NULL;
    j->str = xstrndup(s, n);
    j->slen = n;
    if (!j->str) { free(j); return NULL; }
    return j;
}

json_t *json_new_str(const char *s) { return json_new_strn(s, strlen(s)); }

json_t *json_new_num(const char *text) {
    json_t *j = json_new_strn(text, strlen(text));
    if (j) j->type = J_NUM;
    return j;
}

void json_free(json_t *j) {
    if (!j) return;
    for (size_t i = 0; i < j->n; i++) {
        json_free(j->items[i]);
        if (j->keys) free(j->keys[i]);
    }
    free(j->items);
    free(j->keys);
    free(j->str);
    free(j);
}

static int grow(json_t *j) {
    if (j->n < j->cap) return 0;
    size_t nc = j->cap ? j->cap * 2 : 4;
    json_t **ni = realloc(j->items, nc * sizeof *ni);
    if (!ni) return -1;
    j->items = ni;
    if (j->type == J_OBJ) {
        char **nk = realloc(j->keys, nc * sizeof *nk);
        if (!nk) return -1;
        j->keys = nk;
    }
    j->cap = nc;
    return 0;
}

int json_arr_push(json_t *arr, json_t *val) {
    if (!arr || !val || grow(arr)) return -1;
    arr->items[arr->n++] = val;
    return 0;
}

static long find_key(const json_t *obj, const char *key) {
    if (!obj || obj->type != J_OBJ) return -1;
    for (size_t i = 0; i < obj->n; i++)
        if (!strcmp(obj->keys[i], key)) return (long)i;
    return -1;
}

json_t *json_obj_get(const json_t *obj, const char *key) {
    long i = find_key(obj, key);
    return i < 0 ? NULL : obj->items[i];
}

/* takes ownership of k (heap) and val */
static int obj_put(json_t *obj, char *k, json_t *val) {
    long i = find_key(obj, k);
    if (i >= 0) {
        json_free(obj->items[i]);
        obj->items[i] = val;
        free(k);
        return 0;
    }
    if (grow(obj)) return -1;
    obj->keys[obj->n] = k;
    obj->items[obj->n++] = val;
    return 0;
}

int json_obj_set(json_t *obj, const char *key, json_t *val) {
    if (!obj || obj->type != J_OBJ || !val) { json_free(val); return -1; }
    char *k = xstrdup(key);
    if (!k || obj_put(obj, k, val)) { free(k); json_free(val); return -1; }
    return 0;
}

int json_obj_remove(json_t *obj, const char *key) {
    long i = find_key(obj, key);
    if (i < 0) return 0;
    json_free(obj->items[i]);
    free(obj->keys[i]);
    memmove(obj->items + i, obj->items + i + 1, (obj->n - (size_t)i - 1) * sizeof *obj->items);
    memmove(obj->keys + i, obj->keys + i + 1, (obj->n - (size_t)i - 1) * sizeof *obj->keys);
    obj->n--;
    return 1;
}

int json_contains_key(const json_t *j, const char *key) {
    if (!j) return 0;
    for (size_t i = 0; i < j->n; i++) {
        if (j->type == J_OBJ && !strcmp(j->keys[i], key)) return 1;
        if (json_contains_key(j->items[i], key)) return 1;
    }
    return 0;
}

double json_num(const json_t *j) {
    return (j && j->type == J_NUM) ? strtod(j->str, NULL) : 0.0;
}

long long json_int(const json_t *j, long long def) {
    return (j && j->type == J_NUM) ? (long long)strtod(j->str, NULL) : def;
}

int json_is_str(const json_t *j, const char *s) {
    return j && j->type == J_STR && !strcmp(j->str, s);
}

/* ---------- parser ---------- */

static void ws(P *p) {
    while (p->s < p->e && (*p->s == ' ' || *p->s == '\t' || *p->s == '\n' || *p->s == '\r')) p->s++;
}

static void put_utf8(buf_t *b, unsigned cp) {
    char c[4];
    size_t n;
    if (cp < 0x80) { c[0] = (char)cp; n = 1; }
    else if (cp < 0x800) { c[0] = (char)(0xC0 | (cp >> 6)); c[1] = (char)(0x80 | (cp & 0x3F)); n = 2; }
    else if (cp < 0x10000) {
        c[0] = (char)(0xE0 | (cp >> 12)); c[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        c[2] = (char)(0x80 | (cp & 0x3F)); n = 3;
    } else {
        c[0] = (char)(0xF0 | (cp >> 18)); c[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        c[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); c[3] = (char)(0x80 | (cp & 0x3F)); n = 4;
    }
    buf_append(b, c, n);
}

static int hex4(const char *s, unsigned *out) {
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return -1;
    }
    *out = v;
    return 0;
}

static int parse_string(P *p, char **out, size_t *olen) {
    buf_t b;
    buf_init(&b);
    buf_append(&b, "", 0);
    p->s++; /* opening quote */
    while (p->s < p->e) {
        unsigned char c = (unsigned char)*p->s++;
        if (c == '"') { *out = b.p; *olen = b.len; return 0; }
        if (c < 0x20) break;
        if (c != '\\') { buf_putc(&b, (char)c); continue; }
        if (p->s >= p->e) break;
        char e = *p->s++;
        switch (e) {
        case '"': buf_putc(&b, '"'); break;
        case '\\': buf_putc(&b, '\\'); break;
        case '/': buf_putc(&b, '/'); break;
        case 'b': buf_putc(&b, '\b'); break;
        case 'f': buf_putc(&b, '\f'); break;
        case 'n': buf_putc(&b, '\n'); break;
        case 'r': buf_putc(&b, '\r'); break;
        case 't': buf_putc(&b, '\t'); break;
        case 'u': {
            unsigned cp, lo;
            if (p->e - p->s < 4 || hex4(p->s, &cp)) goto fail;
            p->s += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                if (p->e - p->s >= 6 && p->s[0] == '\\' && p->s[1] == 'u' && !hex4(p->s + 2, &lo) &&
                    lo >= 0xDC00 && lo <= 0xDFFF) {
                    p->s += 6;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                } else cp = 0xFFFD;
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) cp = 0xFFFD;
            put_utf8(&b, cp);
            break;
        }
        default: goto fail;
        }
    }
fail:
    buf_free(&b);
    return -1;
}

static int is_digit(char c) { return c >= '0' && c <= '9'; }

static json_t *pv(P *p);

static json_t *parse_obj(P *p) {
    json_t *j = json_new(J_OBJ);
    if (!j) return NULL;
    p->s++;
    ws(p);
    if (p->s < p->e && *p->s == '}') { p->s++; return j; }
    for (;;) {
        ws(p);
        if (p->s >= p->e || *p->s != '"') goto fail;
        char *k;
        size_t kl;
        if (parse_string(p, &k, &kl)) goto fail;
        ws(p);
        if (p->s >= p->e || *p->s != ':') { free(k); goto fail; }
        p->s++;
        json_t *v = pv(p);
        if (!v) { free(k); goto fail; }
        if (obj_put(j, k, v)) { free(k); json_free(v); goto fail; }
        ws(p);
        if (p->s < p->e && *p->s == ',') { p->s++; continue; }
        if (p->s < p->e && *p->s == '}') { p->s++; return j; }
        goto fail;
    }
fail:
    json_free(j);
    return NULL;
}

static json_t *parse_arr(P *p) {
    json_t *j = json_new(J_ARR);
    if (!j) return NULL;
    p->s++;
    ws(p);
    if (p->s < p->e && *p->s == ']') { p->s++; return j; }
    for (;;) {
        json_t *v = pv(p);
        if (!v || json_arr_push(j, v)) { json_free(v); goto fail; }
        ws(p);
        if (p->s < p->e && *p->s == ',') { p->s++; continue; }
        if (p->s < p->e && *p->s == ']') { p->s++; return j; }
        goto fail;
    }
fail:
    json_free(j);
    return NULL;
}

static int lit(P *p, const char *w) {
    size_t n = strlen(w);
    if ((size_t)(p->e - p->s) < n || memcmp(p->s, w, n)) return 0;
    p->s += n;
    return 1;
}

static json_t *pv(P *p) {
    json_t *j = NULL;
    ws(p);
    if (p->s >= p->e || p->depth >= MAX_DEPTH) return NULL;
    p->depth++;
    char c = *p->s;
    if (c == '{') j = parse_obj(p);
    else if (c == '[') j = parse_arr(p);
    else if (c == '"') {
        char *s;
        size_t n;
        if (!parse_string(p, &s, &n)) {
            j = json_new(J_STR);
            if (j) { j->str = s; j->slen = n; } else free(s);
        }
    } else if (c == 't') { if (lit(p, "true")) j = json_new(J_TRUE); }
    else if (c == 'f') { if (lit(p, "false")) j = json_new(J_FALSE); }
    else if (c == 'n') { if (lit(p, "null")) j = json_new(J_NULL); }
    else if (c == '-' || is_digit(c)) {
        const char *st = p->s;
        if (*p->s == '-') p->s++;
        if (p->s >= p->e || !is_digit(*p->s)) goto out;
        while (p->s < p->e && is_digit(*p->s)) p->s++;
        if (p->s < p->e && *p->s == '.') {
            p->s++;
            if (p->s >= p->e || !is_digit(*p->s)) goto out;
            while (p->s < p->e && is_digit(*p->s)) p->s++;
        }
        if (p->s < p->e && (*p->s == 'e' || *p->s == 'E')) {
            p->s++;
            if (p->s < p->e && (*p->s == '+' || *p->s == '-')) p->s++;
            if (p->s >= p->e || !is_digit(*p->s)) goto out;
            while (p->s < p->e && is_digit(*p->s)) p->s++;
        }
        j = json_new_strn(st, (size_t)(p->s - st));
        if (j) j->type = J_NUM;
    }
out:
    p->depth--;
    return j;
}

json_t *json_parse(const char *s, size_t len) {
    P p = {s, s + len, 0};
    json_t *j = pv(&p);
    if (!j) return NULL;
    ws(&p);
    if (p.s != p.e) { json_free(j); return NULL; }
    return j;
}

/* ---------- serializer ---------- */

void json_dump_str(buf_t *b, const char *s, size_t n) {
    buf_putc(b, '"');
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"': buf_puts(b, "\\\""); break;
        case '\\': buf_puts(b, "\\\\"); break;
        case '\n': buf_puts(b, "\\n"); break;
        case '\r': buf_puts(b, "\\r"); break;
        case '\t': buf_puts(b, "\\t"); break;
        case '\b': buf_puts(b, "\\b"); break;
        case '\f': buf_puts(b, "\\f"); break;
        default:
            if (c < 0x20) buf_printf(b, "\\u%04x", c);
            else buf_putc(b, (char)c);
        }
    }
    buf_putc(b, '"');
}

typedef struct { const char *k; const json_t *v; } kv_t;

static int kv_cmp(const void *a, const void *b) {
    return strcmp(((const kv_t *)a)->k, ((const kv_t *)b)->k);
}

void json_dump(const json_t *j, int sorted, buf_t *b) {
    if (!j) { buf_puts(b, "null"); return; }
    switch (j->type) {
    case J_NULL: buf_puts(b, "null"); break;
    case J_TRUE: buf_puts(b, "true"); break;
    case J_FALSE: buf_puts(b, "false"); break;
    case J_NUM: buf_append(b, j->str, j->slen); break;
    case J_STR: json_dump_str(b, j->str, j->slen); break;
    case J_ARR:
        buf_putc(b, '[');
        for (size_t i = 0; i < j->n; i++) {
            if (i) buf_putc(b, ',');
            json_dump(j->items[i], sorted, b);
        }
        buf_putc(b, ']');
        break;
    case J_OBJ: {
        kv_t *kv = malloc((j->n ? j->n : 1) * sizeof *kv);
        if (!kv) return;
        for (size_t i = 0; i < j->n; i++) { kv[i].k = j->keys[i]; kv[i].v = j->items[i]; }
        if (sorted && j->n > 1) qsort(kv, j->n, sizeof *kv, kv_cmp);
        buf_putc(b, '{');
        for (size_t i = 0; i < j->n; i++) {
            if (i) buf_putc(b, ',');
            json_dump_str(b, kv[i].k, strlen(kv[i].k));
            buf_putc(b, ':');
            json_dump(kv[i].v, sorted, b);
        }
        buf_putc(b, '}');
        free(kv);
        break;
    }
    }
}
