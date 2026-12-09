#include "plat.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32

static wchar_t *to_wide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = malloc((size_t)n * sizeof(wchar_t));
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

static int from_wide(const wchar_t *w, char *out, size_t n) {
    return WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)n, NULL, NULL) > 0 ? 0 : -1;
}

int plat_default_dir(char *out, size_t n) {
    const wchar_t *ad = _wgetenv(L"APPDATA");
    char tmp[1024];
    if (!ad || from_wide(ad, tmp, sizeof tmp)) return -1;
    snprintf(out, n, "%s\\ember", tmp);
    return 0;
}

int plat_mkdir_p(const char *path) {
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; ; p++) {
        if (*p == '\\' || *p == '/' || *p == 0) {
            char c = *p;
            *p = 0;
            if (!(p - tmp == 2 && tmp[1] == ':')) { /* skip "C:" */
                wchar_t *w = to_wide(tmp);
                if (w) { CreateDirectoryW(w, NULL); free(w); }
            }
            if (!c) break;
            *p = c;
        }
    }
    return 0;
}

FILE *plat_fopen(const char *path, const char *mode) {
    wchar_t *w = to_wide(path), *m = to_wide(mode);
    FILE *f = (w && m) ? _wfopen(w, m) : NULL;
    free(w);
    free(m);
    return f;
}

int plat_file_exists(const char *path) {
    wchar_t *w = to_wide(path);
    if (!w) return 0;
    DWORD a = GetFileAttributesW(w);
    free(w);
    return a != INVALID_FILE_ATTRIBUTES;
}

/* %APPDATA% is already private to the user; a file created there inherits
 * that ACL. For other locations we still just create the file. */
int plat_secure_create(const char *path) {
    wchar_t *w = to_wide(path);
    if (!w) return -1;
    HANDLE h = CreateFileW(w, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return -1;
    CloseHandle(h);
    return 0;
}

int plat_exe_path(char *out, size_t n) {
    wchar_t w[1024];
    DWORD k = GetModuleFileNameW(NULL, w, 1024);
    if (!k || k >= 1024) return -1;
    return from_wide(w, out, n);
}

#else /* POSIX */

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#  include <mach-o/dyld.h>
#endif

int plat_default_dir(char *out, size_t n) {
    const char *home = getenv("HOME");
#ifdef __APPLE__
    if (!home) return -1;
    snprintf(out, n, "%s/Library/Application Support/ember", home);
#else
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) snprintf(out, n, "%s/ember", xdg);
    else if (home) snprintf(out, n, "%s/.config/ember", home);
    else return -1;
#endif
    return 0;
}

int plat_mkdir_p(const char *path) {
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; ; p++) {
        if (*p == '/' || *p == 0) {
            char c = *p;
            *p = 0;
            mkdir(tmp, 0700);
            if (!c) break;
            *p = c;
        }
    }
    return 0;
}

FILE *plat_fopen(const char *path, const char *mode) { return fopen(path, mode); }

int plat_file_exists(const char *path) { return access(path, F_OK) == 0; }

int plat_secure_create(const char *path) {
    int fd = open(path, O_CREAT | O_WRONLY, 0600);
    if (fd < 0) return -1;
    close(fd);
    chmod(path, 0600);
    return 0;
}

int plat_exe_path(char *out, size_t n) {
#ifdef __APPLE__
    uint32_t sz = (uint32_t)n;
    return _NSGetExecutablePath(out, &sz) == 0 ? 0 : -1;
#else
    ssize_t k = readlink("/proc/self/exe", out, n - 1);
    if (k <= 0) return -1;
    out[k] = 0;
    return 0;
#endif
}

#endif
