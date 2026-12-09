#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "http.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    char *s = malloc(size + 1);
    if (!s) return 0;
    memcpy(s, data, size);
    s[size] = 0;
    http_req_t r;
    memset(&r, 0, sizeof r);
    http_parse_head(s, &r);
    free(s);
    return 0;
}
