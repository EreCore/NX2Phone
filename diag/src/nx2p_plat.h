/* SPDX-License-Identifier: GPL-2.0-or-later
 * What the log needs from the system, once for Horizon and once for POSIX.
 * Project maintainer: EreCore (Dean Schroeder)
 * Errors are Horizon results or errno values, 0 is success.
 */
#ifndef NX2P_PLAT_H
#define NX2P_PLAT_H
#include <stddef.h>
#include <stdint.h>

#ifdef NX2_SWITCH2
#include <switch.h>
struct plat_file { FsFile f; int open; };
#else
struct plat_file { int fd; int open; };
#endif

uint64_t plat_now_ns(void);                 /* monotonic, any start */
uint64_t plat_first_ns(void);               /* the same clock at the first instruction */
int64_t plat_wall(void);                    /* UTC seconds, 0 if unknown */
void plat_sleep_ns(uint64_t ns);
uint64_t plat_thread_key(void);             /* tells threads apart, needs no thread state */

/* paths are "sdmc:/..." on Horizon */
uint32_t plat_open(struct plat_file *f, const char *path);     /* new, empty, for writing */
uint32_t plat_open_end(struct plat_file *f, const char *path, uint64_t *size);   /* an existing file, to add to it */
uint32_t plat_write(struct plat_file *f, uint64_t off, const void *p, size_t n, int flush);
uint32_t plat_flush(struct plat_file *f);
void plat_close(struct plat_file *f);
uint32_t plat_read(const char *path, uint64_t off, void *p, size_t n, size_t *got);
uint32_t plat_mkdir(const char *path);      /* an existing folder is fine */
uint32_t plat_remove(const char *path);     /* one file */
/* calls fn for every entry of a folder until it returns nonzero */
uint32_t plat_list(const char *path, int (*fn)(const char *name, void *arg), void *arg);

/* which: 0 the log's helper, 1 the flight recorder's writer */
uint32_t plat_thread_start(int which, void (*fn)(void *), void *arg);
void plat_thread_wait(int which);

void plat_memory(uint64_t *used, uint64_t *total, uint64_t *sysres_used, uint64_t *sysres_total);
int plat_readable(uint64_t addr, size_t len);
/* "NX2Phone-S0+0x1234" or what kind of memory the address is in */
void plat_describe(uint64_t addr, char *out, size_t size);
/* the process' memory map, one line per region; returns the number */
int plat_maps(void (*line)(const char *text, void *arg), void *arg);
#endif
