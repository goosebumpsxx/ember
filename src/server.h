/* server.h - listener, worker pool and the request pipeline */
#ifndef EMBER_SERVER_H
#define EMBER_SERVER_H

#include "config.h"

int  server_run(config_t *cfg);   /* blocks until server_stop() */
void server_stop(void);           /* async-signal-safe */

/* router.c */
provider_t *router_match(config_t *cfg, const char *path, const char **rest);

#endif
