#include "plat.h"

#include <signal.h>
#include <stdlib.h>
#include <time.h>

static void (*g_shutdown_fn)(void);

#ifdef _WIN32

void mutex_init(mutex_t *m) { InitializeCriticalSection(m); }
void mutex_lock(mutex_t *m) { EnterCriticalSection(m); }
void mutex_unlock(mutex_t *m) { LeaveCriticalSection(m); }
void mutex_destroy(mutex_t *m) { DeleteCriticalSection(m); }
void cond_init(cond_t *c) { InitializeConditionVariable(c); }
void cond_wait(cond_t *c, mutex_t *m) { SleepConditionVariableCS(c, m, INFINITE); }
void cond_timedwait(cond_t *c, mutex_t *m, int ms) { SleepConditionVariableCS(c, m, (DWORD)ms); }
void cond_broadcast(cond_t *c) { WakeAllConditionVariable(c); }
void cond_destroy(cond_t *c) { (void)c; }

typedef struct { void *(*fn)(void *); void *arg; } tramp_t;

static DWORD WINAPI tramp(LPVOID p) {
    tramp_t t = *(tramp_t *)p;
    free(p);
    t.fn(t.arg);
    return 0;
}

int thread_start(thread_t *t, void *(*fn)(void *), void *arg) {
    tramp_t *x = malloc(sizeof *x);
    if (!x) return -1;
    x->fn = fn;
    x->arg = arg;
    *t = CreateThread(NULL, 0, tramp, x, 0, NULL);
    if (!*t) { free(x); return -1; }
    return 0;
}

void thread_join(thread_t t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }

int64_t now_ms(void) { return (int64_t)GetTickCount64(); }
void sleep_ms(int ms) { Sleep((DWORD)ms); }

static BOOL WINAPI ctrl_handler(DWORD type) {
    (void)type;
    if (g_shutdown_fn) g_shutdown_fn();
    return TRUE;
}

void plat_on_shutdown(void (*fn)(void)) {
    g_shutdown_fn = fn;
    SetConsoleCtrlHandler(ctrl_handler, TRUE);
}

int plat_init(void) {
    WSADATA w;
    SetConsoleOutputCP(CP_UTF8);
    return WSAStartup(MAKEWORD(2, 2), &w) ? -1 : 0;
}

void plat_cleanup(void) { WSACleanup(); }

#else /* POSIX */

#include <errno.h>
#include <sys/time.h>

void mutex_init(mutex_t *m) { pthread_mutex_init(m, NULL); }
void mutex_lock(mutex_t *m) { pthread_mutex_lock(m); }
void mutex_unlock(mutex_t *m) { pthread_mutex_unlock(m); }
void mutex_destroy(mutex_t *m) { pthread_mutex_destroy(m); }
void cond_init(cond_t *c) { pthread_cond_init(c, NULL); }
void cond_wait(cond_t *c, mutex_t *m) { pthread_cond_wait(c, m); }
void cond_broadcast(cond_t *c) { pthread_cond_broadcast(c); }
void cond_destroy(cond_t *c) { pthread_cond_destroy(c); }

void cond_timedwait(cond_t *c, mutex_t *m, int ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    pthread_cond_timedwait(c, m, &ts);
}

int thread_start(thread_t *t, void *(*fn)(void *), void *arg) {
    return pthread_create(t, NULL, fn, arg) ? -1 : 0;
}

void thread_join(thread_t t) { pthread_join(t, NULL); }

int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void sleep_ms(int ms) {
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
}

static void sig_handler(int sig) {
    (void)sig;
    if (g_shutdown_fn) g_shutdown_fn();
}

void plat_on_shutdown(void (*fn)(void)) {
    g_shutdown_fn = fn;
    struct sigaction sa;
    sa.sa_handler = sig_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
}

int plat_init(void) {
    signal(SIGPIPE, SIG_IGN);
    return 0;
}

void plat_cleanup(void) {}

#endif

int64_t wall_s(void) { return (int64_t)time(NULL); }
