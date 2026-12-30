/* SPDX-License-Identifier: GPL-2.0-or-later
 * OS abstraction isolating freestanding bionic arm64 ABI from PC host test builds.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_EGL_OS_H
#define NX2_EGL_OS_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#ifdef NX2_EGL_BIONIC

#ifndef INT_MAX
#define INT_MAX __INT_MAX__
#endif
#ifndef UINT_MAX
#define UINT_MAX (__INT_MAX__ * 2U + 1U)
#endif

/* Exact arm64 LP64 bionic ABI (external/android_bionic/libc/include/bits/pthread_types.h).
 * Never include glibc headers here: glibc's pthread_mutex_t is 48 bytes while bionic's is 40. */
typedef struct {
	int32_t __private[10];
} nx2_mutex_t;

#define NX2_MUTEX_INIT { { 0 } }

typedef int nx2_once_t;
#define NX2_ONCE_INIT 0

typedef int nx2_tls_key_t;

struct nx2_pollfd {
	int fd;
	short events;
	short revents;
};

#define NX2_POLLIN	0x0001
#define NX2_POLLERR	0x0008
#define NX2_POLLHUP	0x0010
#define NX2_POLLNVAL	0x0020

#define NX2_EINTR	4
#define NX2_EAGAIN	11
#define NX2_EINVAL	22
#define NX2_O_RDWR	00000002
#define NX2_O_CLOEXEC	02000000
#define NX2_EFD_CLOEXEC	02000000

/* AArch64 Linux syscall numbers */
#define NX2_SYS_EVENTFD2	19L

/* Strictly symbols exported by bionic libc.so (external/android_bionic/libc/libc.map.txt) */
void *malloc(size_t size);
void *calloc(size_t nmemb, size_t size);
void *realloc(void *ptr, size_t size);
void free(void *ptr);

void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *s, int c, size_t n);
int memcmp(const void *s1, const void *s2, size_t n);

size_t strlen(const char *s);
int strcmp(const char *s1, const char *s2);
int strncmp(const char *s1, const char *s2, size_t n);
char *strchr(const char *s, int c);
char *strstr(const char *haystack, const char *needle);

int pthread_mutex_lock(nx2_mutex_t *m);
int pthread_mutex_unlock(nx2_mutex_t *m);
int pthread_once(nx2_once_t *once, void (*fn)(void));
int pthread_key_create(nx2_tls_key_t *key, void (*dtor)(void *));
int pthread_key_delete(nx2_tls_key_t key);
void *pthread_getspecific(nx2_tls_key_t key);
int pthread_setspecific(nx2_tls_key_t key, const void *val);

int *__errno(void);
#define nx2_errno (*__errno())

long syscall(long nr, ...);
int open(const char *path, int flags, ...);
int close(int fd);
int dup(int oldfd);
int poll(struct nx2_pollfd *fds, unsigned long nfds, int timeout);

static inline int nx2_mutex_lock(nx2_mutex_t *m) { return pthread_mutex_lock(m); }
static inline int nx2_mutex_unlock(nx2_mutex_t *m) { return pthread_mutex_unlock(m); }
static inline int nx2_once(nx2_once_t *o, void (*fn)(void)) { return pthread_once(o, fn); }
static inline int nx2_tls_create(nx2_tls_key_t *k, void (*dtor)(void *)) { return pthread_key_create(k, dtor); }
static inline int nx2_tls_delete(nx2_tls_key_t k) { return pthread_key_delete(k); }
static inline void *nx2_tls_get(nx2_tls_key_t k) { return pthread_getspecific(k); }
static inline int nx2_tls_set(nx2_tls_key_t k, const void *v) { return pthread_setspecific(k, v); }
static inline int nx2_eventfd(unsigned int initval) { return (int)syscall(NX2_SYS_EVENTFD2, initval, NX2_EFD_CLOEXEC); }

#else /* PC host test build (POSIX / glibc) */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <unistd.h>

typedef pthread_mutex_t nx2_mutex_t;
#define NX2_MUTEX_INIT PTHREAD_MUTEX_INITIALIZER

typedef pthread_once_t nx2_once_t;
#define NX2_ONCE_INIT PTHREAD_ONCE_INIT

typedef pthread_key_t nx2_tls_key_t;

#define nx2_pollfd pollfd
#define NX2_POLLIN	POLLIN
#define NX2_POLLERR	POLLERR
#define NX2_POLLHUP	POLLHUP
#define NX2_POLLNVAL	POLLNVAL

#define NX2_EINTR	EINTR
#define NX2_EAGAIN	EAGAIN
#define NX2_EINVAL	EINVAL
#define NX2_O_RDWR	O_RDWR
#define NX2_O_CLOEXEC	O_CLOEXEC
#define NX2_EFD_CLOEXEC	EFD_CLOEXEC

#define nx2_errno errno

static inline int nx2_mutex_lock(nx2_mutex_t *m) { return pthread_mutex_lock(m); }
static inline int nx2_mutex_unlock(nx2_mutex_t *m) { return pthread_mutex_unlock(m); }
static inline int nx2_once(nx2_once_t *o, void (*fn)(void)) { return pthread_once(o, fn); }
static inline int nx2_tls_create(nx2_tls_key_t *k, void (*dtor)(void *)) { return pthread_key_create(k, dtor); }
static inline int nx2_tls_delete(nx2_tls_key_t k) { return pthread_key_delete(k); }
static inline void *nx2_tls_get(nx2_tls_key_t k) { return pthread_getspecific(k); }
static inline int nx2_tls_set(nx2_tls_key_t k, const void *v) { return pthread_setspecific(k, v); }
static inline int nx2_eventfd(unsigned int initval) { return eventfd(initval, EFD_CLOEXEC); }

#endif /* NX2_EGL_BIONIC */

#endif
