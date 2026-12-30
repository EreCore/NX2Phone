/* SPDX-License-Identifier: GPL-2.0-or-later
 * Unversioned link-time bionic libc.so stub for freestanding AArch64 guest library links.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Never installed at runtime: only supplies DT_NEEDED "libc.so" and lets -Wl,--no-undefined
 * verify that guest libraries reference nothing outside bionic's libc.map.txt.
 */
#define STUB(sym) __attribute__((visibility("default"))) void sym(void) {}

STUB(__errno)
STUB(calloc)
STUB(close)
STUB(dup)
STUB(free)
STUB(ioctl)
STUB(malloc)
STUB(memcmp)
STUB(memcpy)
STUB(memmove)
STUB(memset)
STUB(open)
STUB(poll)
STUB(pthread_getspecific)
STUB(pthread_key_create)
STUB(pthread_key_delete)
STUB(pthread_mutex_lock)
STUB(pthread_mutex_unlock)
STUB(pthread_once)
STUB(pthread_setspecific)
STUB(realloc)
STUB(strchr)
STUB(strcmp)
STUB(strlen)
STUB(strncmp)
STUB(strstr)
STUB(syscall)
