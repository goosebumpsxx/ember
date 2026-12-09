#include <stddef.h>
#include <stdint.h>

#include "json.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    json_t *j = json_parse((const char *)data, size);
    if (j) {
        buf_t b;
        buf_init(&b);
        json_dump(j, 1, &b);
        /* canonical output must re-parse */
        json_t *k = json_parse(b.p, b.len);
        if (!k) __builtin_trap();
        json_free(k);
        buf_free(&b);
        json_free(j);
    }
    return 0;
}
