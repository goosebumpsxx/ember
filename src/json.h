/* json.h - small JSON DOM with canonical (sorted, compact) serialization.
 * Numbers keep their original text so re-serialization never changes them. */
#ifndef EMBER_JSON_H
#define EMBER_JSON_H

#include <stddef.h>

#include "util.h"

enum { J_NULL, J_FALSE, J_TRUE, J_NUM, J_STR, J_ARR, J_OBJ };

typedef struct json json_t;
struct json {
    int      type;
    char    *str;   /* J_STR value (NUL-terminated, may contain NUL) or J_NUM text */
    size_t   slen;
    json_t **items; /* J_ARR / J_OBJ values */
    char   **keys;  /* J_OBJ keys */
    size_t   n, cap;
};

json_t *json_parse(const char *s, size_t len);
void    json_free(json_t *j);

json_t *json_new(int type);
json_t *json_new_str(const char *s);
json_t *json_new_strn(const char *s, size_t n);
json_t *json_new_num(const char *text);

json_t   *json_obj_get(const json_t *obj, const char *key);
int       json_obj_set(json_t *obj, const char *key, json_t *val); /* takes ownership */
int       json_obj_remove(json_t *obj, const char *key);
int       json_arr_push(json_t *arr, json_t *val);
int       json_contains_key(const json_t *j, const char *key); /* recursive */
double    json_num(const json_t *j);
long long json_int(const json_t *j, long long def);
int       json_is_str(const json_t *j, const char *s);

void json_dump(const json_t *j, int sorted, buf_t *out);
void json_dump_str(buf_t *out, const char *s, size_t n);

#endif
