#include <string.h>

#include "server.h"

/* "/anthropic/v1/messages" -> provider "anthropic", rest "/v1/messages" */
provider_t *router_match(config_t *cfg, const char *path, const char **rest) {
    if (!path || path[0] != '/') return NULL;
    const char *seg = path + 1;
    size_t n = strcspn(seg, "/?");
    if (!n) return NULL;
    provider_t *p = config_provider(cfg, seg, n);
    if (!p || !p->upstream[0]) return NULL;
    *rest = seg + n;
    return p;
}
