/* plat.h - the only place OS differences are visible.
 * Implementations: net.c (sockets), thread.c (threads, time, signals),
 * paths.c (dirs, files), service.c (background service install). */
#ifndef EMBER_PLAT_H
#define EMBER_PLAT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <windows.h>
typedef SOCKET sock_t;
#  define SOCK_INVALID INVALID_SOCKET
typedef CRITICAL_SECTION   mutex_t;
typedef CONDITION_VARIABLE cond_t;
typedef HANDLE             thread_t;
#  define PATH_SEP "\\"
#else
#  include <pthread.h>
typedef int sock_t;
#  define SOCK_INVALID (-1)
typedef pthread_mutex_t mutex_t;
typedef pthread_cond_t  cond_t;
typedef pthread_t       thread_t;
#  define PATH_SEP "/"
#endif

/* --- init --- */
int  plat_init(void);
void plat_cleanup(void);

/* --- threads (thread.c) --- */
void mutex_init(mutex_t *m);
void mutex_lock(mutex_t *m);
void mutex_unlock(mutex_t *m);
void mutex_destroy(mutex_t *m);
void cond_init(cond_t *c);
void cond_wait(cond_t *c, mutex_t *m);
void cond_timedwait(cond_t *c, mutex_t *m, int ms);
void cond_broadcast(cond_t *c);
void cond_destroy(cond_t *c);
int  thread_start(thread_t *t, void *(*fn)(void *), void *arg);
void thread_join(thread_t t);

int64_t now_ms(void);   /* monotonic */
int64_t wall_s(void);   /* unix time */
void    sleep_ms(int ms);

/* Ctrl+C / SIGINT / SIGTERM: fn must only set a flag. */
void plat_on_shutdown(void (*fn)(void));

/* --- sockets (net.c) --- */
sock_t net_listen(const char *host, int port);
int    net_wait_readable(sock_t s, int ms); /* >0 ready, 0 timeout, <0 error */
sock_t net_accept(sock_t ls);
long   net_recv(sock_t s, void *buf, size_t n);
int    net_send_all(sock_t s, const void *buf, size_t n);
void   net_set_timeouts(sock_t s, int ms);
int    net_peer_is_loopback(sock_t s);
void   net_close(sock_t s);

/* --- paths and files (paths.c) --- */
int   plat_default_dir(char *out, size_t n);    /* per-user config/data dir */
int   plat_mkdir_p(const char *path);
FILE *plat_fopen(const char *utf8_path, const char *mode);
int   plat_file_exists(const char *utf8_path);
int   plat_secure_create(const char *utf8_path); /* create with owner-only access */
int   plat_exe_path(char *out, size_t n);

/* --- background service (service.c) --- */
int service_install(const char *conf_path);
int service_uninstall(void);

#endif
