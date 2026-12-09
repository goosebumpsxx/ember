#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cache.h"
#include "config.h"
#include "keepalive.h"
#include "plat.h"
#include "server.h"
#include "stats.h"
#include "upstream.h"
#include "util.h"

static void on_shutdown(void) { server_stop(); }

static void usage(void) {
    printf("ember %s - caching proxy for LLM APIs\n\n"
           "usage:\n"
           "  ember [-c ember.conf]          run the proxy\n"
           "  ember stats [-c ember.conf]    print live stats (JSON)\n"
           "  ember flush [-c ember.conf]    clear the local response cache\n"
           "  ember install [-c ember.conf]  run in the background at login\n"
           "  ember uninstall                remove the background service\n"
           "  ember --version\n\n"
           "Point agents at http://127.0.0.1:8787/<provider>, e.g. ANTHROPIC_BASE_URL=http://127.0.0.1:8787/anthropic\n",
           EMBER_VERSION);
}

static size_t print_cb(char *p, size_t sz, size_t n, void *ud) {
    (void)ud;
    fwrite(p, sz, n, stdout);
    return sz * n;
}

static int admin_call(const config_t *cfg, const char *method, const char *path) {
    char url[256];
    const char *host = cfg->listen_host;
    if (!strcmp(host, "0.0.0.0") || !*host) host = "127.0.0.1";
    if (!strcmp(host, "::")) host = "::1";
    if (strchr(host, ':')) snprintf(url, sizeof url, "http://[%s]:%d%s", host, cfg->listen_port, path);
    else snprintf(url, sizeof url, "http://%s:%d%s", host, cfg->listen_port, path);
    curl_global_init(CURL_GLOBAL_DEFAULT);
    CURL *c = curl_easy_init();
    if (!c) return 1;
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, print_cb);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 10L);
    if (!strcmp(method, "POST")) {
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, "");
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, 0L);
    }
    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    curl_global_cleanup();
    printf("\n");
    if (rc != CURLE_OK) {
        fprintf(stderr, "ember is not reachable at %s (%s)\n", url, curl_easy_strerror(rc));
        return 1;
    }
    return code == 200 ? 0 : 1;
}

int main(int argc, char **argv) {
    const char *conf = NULL, *cmd = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-c") && i + 1 < argc) conf = argv[++i];
        else if (!strcmp(argv[i], "--version") || !strcmp(argv[i], "-v")) { printf("ember %s\n", EMBER_VERSION); return 0; }
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { usage(); return 0; }
        else if (!cmd && argv[i][0] != '-') cmd = argv[i];
        else { usage(); return 2; }
    }

    if (plat_init()) { fprintf(stderr, "platform init failed\n"); return 1; }

    char dir[1024] = ".", def_conf[1100];
    if (plat_default_dir(dir, sizeof dir) == 0) plat_mkdir_p(dir);
    snprintf(def_conf, sizeof def_conf, "%s%sember.conf", dir, PATH_SEP);

    static config_t cfg;
    config_defaults(&cfg);
    if (conf) {
        if (config_load(&cfg, conf)) { fprintf(stderr, "cannot load config %s\n", conf); return 1; }
    } else if (plat_file_exists(def_conf)) {
        if (config_load(&cfg, def_conf)) { fprintf(stderr, "cannot load config %s\n", def_conf); return 1; }
        conf = def_conf;
    }
    g_log_level = cfg.log_level;
    if (!cfg.db[0]) snprintf(cfg.db, sizeof cfg.db, "%s%sember.db", dir, PATH_SEP);

    if (cmd && !strcmp(cmd, "stats")) return admin_call(&cfg, "GET", "/ember/stats");
    if (cmd && !strcmp(cmd, "flush")) return admin_call(&cfg, "POST", "/ember/flush");
    if (cmd && !strcmp(cmd, "health")) return admin_call(&cfg, "GET", "/ember/health");
    if (cmd && !strcmp(cmd, "install")) {
        if (!conf) {
            /* write a default config so the service has something to read */
            FILE *f = plat_fopen(def_conf, "wb");
            if (f) { fprintf(f, "[server]\nlisten = 127.0.0.1:8787\n"); fclose(f); }
            conf = def_conf;
        }
        return service_install(conf) ? 1 : 0;
    }
    if (cmd && !strcmp(cmd, "uninstall")) return service_uninstall() ? 1 : 0;
    if (cmd) { usage(); return 2; }

    if (upstream_init()) { log_msg(LOG_ERROR, "libcurl init failed"); return 1; }
    if (cache_open(cfg.db)) return 1;
    log_msg(LOG_INFO, "cache: %s", cfg.db);
    stats_init();
    if (keepalive_start(&cfg)) { log_msg(LOG_ERROR, "keep-alive init failed"); return 1; }
    plat_on_shutdown(on_shutdown);

    int rc = server_run(&cfg);

    keepalive_stop();
    cache_close();
    upstream_cleanup();
    plat_cleanup();
    return rc ? 1 : 0;
}
