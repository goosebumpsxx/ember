/* service.c - `ember install` / `ember uninstall` for each OS.
 * Windows: Task Scheduler task that starts at logon (no admin rights needed).
 * Linux:   systemd user service.  macOS: launchd LaunchAgent.
 * Termux:  prints instructions for termux-services. */
#include "plat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32

int service_install(const char *conf) {
    char exe[1024], cmd[3072];
    if (plat_exe_path(exe, sizeof exe)) return -1;
    snprintf(cmd, sizeof cmd,
             "schtasks /Create /F /SC ONLOGON /RL LIMITED /TN Ember /TR \"\\\"%s\\\" -c \\\"%s\\\"\"", exe, conf);
    if (system(cmd)) return -1;
    system("schtasks /Run /TN Ember");
    printf("Installed scheduled task 'Ember' (starts at logon).\n");
    return 0;
}

int service_uninstall(void) {
    system("schtasks /End /TN Ember");
    return system("schtasks /Delete /F /TN Ember") ? -1 : 0;
}

#elif defined(__ANDROID__)

int service_install(const char *conf) {
    char exe[1024];
    if (plat_exe_path(exe, sizeof exe)) snprintf(exe, sizeof exe, "ember");
    printf("Termux: install termux-services, then:\n"
           "  mkdir -p $PREFIX/var/service/ember/log\n"
           "  printf '#!/bin/sh\\nexec %s -c %s 2>&1\\n' > $PREFIX/var/service/ember/run\n"
           "  chmod +x $PREFIX/var/service/ember/run && sv-enable ember\n", exe, conf);
    return 0;
}

int service_uninstall(void) {
    printf("Termux: sv-disable ember && rm -rf $PREFIX/var/service/ember\n");
    return 0;
}

#elif defined(__APPLE__)

static void plist_path(char *out, size_t n) {
    snprintf(out, n, "%s/Library/LaunchAgents/dev.ember.proxy.plist", getenv("HOME") ? getenv("HOME") : ".");
}

int service_install(const char *conf) {
    char exe[1024], path[1024], cmd[2048];
    if (plat_exe_path(exe, sizeof exe)) return -1;
    plist_path(path, sizeof path);
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fprintf(f,
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
            "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict>\n"
            "  <key>Label</key><string>dev.ember.proxy</string>\n"
            "  <key>ProgramArguments</key><array><string>%s</string><string>-c</string><string>%s</string></array>\n"
            "  <key>RunAtLoad</key><true/>\n  <key>KeepAlive</key><true/>\n"
            "</dict></plist>\n", exe, conf);
    fclose(f);
    snprintf(cmd, sizeof cmd, "launchctl load -w '%s'", path);
    return system(cmd) ? -1 : 0;
}

int service_uninstall(void) {
    char path[1024], cmd[2048];
    plist_path(path, sizeof path);
    snprintf(cmd, sizeof cmd, "launchctl unload -w '%s'", path);
    system(cmd);
    return remove(path);
}

#else /* Linux */

static void unit_path(char *dir, size_t dn, char *out, size_t n) {
    const char *home = getenv("HOME") ? getenv("HOME") : ".";
    snprintf(dir, dn, "%s/.config/systemd/user", home);
    snprintf(out, n, "%s/ember.service", dir);
}

int service_install(const char *conf) {
    char exe[1024], dir[1024], path[1100];
    if (plat_exe_path(exe, sizeof exe)) return -1;
    unit_path(dir, sizeof dir, path, sizeof path);
    plat_mkdir_p(dir);
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fprintf(f,
            "[Unit]\nDescription=Ember LLM caching proxy\nAfter=network-online.target\n\n"
            "[Service]\nExecStart=\"%s\" -c \"%s\"\nRestart=on-failure\n\n"
            "[Install]\nWantedBy=default.target\n", exe, conf);
    fclose(f);
    return system("systemctl --user daemon-reload && systemctl --user enable --now ember") ? -1 : 0;
}

int service_uninstall(void) {
    char dir[1024], path[1100];
    unit_path(dir, sizeof dir, path, sizeof path);
    system("systemctl --user disable --now ember");
    remove(path);
    return system("systemctl --user daemon-reload") ? -1 : 0;
}

#endif
