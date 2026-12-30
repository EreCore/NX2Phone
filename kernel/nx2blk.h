/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NX2BLK_H
#define NX2BLK_H
#include <stdint.h>
#include <sys/uio.h>
#include <lkl.h>
#include <lkl_host.h>

struct nx2_blk;
struct nx2_blk_stats {
	uint64_t reads, writes, flushes, rbytes, wbytes, errors, service_ns, delay_ns;
	uint64_t hits, misses, card_reads, card_bytes, cache_size, card_requests, card_ns /* waited for the card */;
};
/* base: path without the ".NNN" suffix of the segment files. The cache takes
 * what the machine can spare, or at most what is asked for: a disk that is
 * mostly written needs little, the kernel has a cache of its own. */
enum { NX2_BLK_READONLY = 1, NX2_BLK_BOOT_CACHE = 2 };
#define NX2_BLK_CACHE(mib) ((mib) << 8)
struct nx2_blk *nx2_blk_open(const char *base, int flags);
const char *nx2_blk_problem(void);            /* why it did not open, for the user ("": no disk) */
int nx2_blk_add(struct nx2_blk *b);           /* 0: it is vda, 1: vdb; call before nx2k_start */
void nx2_blk_report(struct nx2_blk *b);
void nx2_blk_close(struct nx2_blk *b);
void nx2_blk_stats(struct nx2_blk *b, struct nx2_blk_stats *s);
/* Give the boot-only part of the read cache back. 0 if busy, retry later. */
int nx2_blk_trim_boot(struct nx2_blk *b);
/* Or keep it, for what is read from this disk again and again. Likewise. And give that back when memory is short: 1 if
 * it was there and is free now. After that nx2_blk_settle asks for as much again, and reads the file once more. */
int nx2_blk_settle(struct nx2_blk *b);
int nx2_blk_let_go(struct nx2_blk *b);
/* Snapshot stats of the active primary root block device (0 if active, -1 if none). */
int nx2_blk_global_stats(struct nx2_blk_stats *s);
/* 1: the whole read came from the cache, without waiting for anything */
int nx2_blk_read_cached(struct nx2_blk *b, uint64_t sector, const struct iovec *v, int n);

int nx2_blk_readonly(const struct nx2_blk *b);   /* opened so: the kernel can only mount it so */

/* The first disk nx2_blk_add gave to the kernel, or NULL */
struct nx2_blk *nx2_blk_primary(void);
struct nx2_blk *nx2_blk_of(const char *dev);   /* "/dev/vda", "/dev/vdb" */
/* Bytes: of a segment, of all of them, of the ext4 on them when the disk was
 * opened (0: none), and what the disk can have at most */
struct nx2_blk_shape { uint64_t segment, capacity, fs, most; };
void nx2_blk_shape(struct nx2_blk *b, struct nx2_blk_shape *s);
/* The size of the file system from its superblock (1 KiB), 0: not ext4 */
uint64_t nx2_ext4_bytes(const unsigned char *superblock);
/* One more segment file at the end of a disk in use; the kernel does not know
 * of it yet (nx2_vblk_resized). 0 or -errno, then the disk is as before.
 * Ends early when *stop is set. One caller at a time. */
int nx2_blk_extend(struct nx2_blk *b, const volatile int *stop);

/* The virtio devices in front of them, each with its own thread (vblk.c). The
 * handle of a disk is a struct nx2_blk. */
int nx2_vblk_add(struct lkl_disk disk);       /* its place: 0 is the kernel's first disk; before its start */
void nx2_vblk_resized(const struct nx2_blk *b, uint64_t bytes);   /* tells the running kernel the new size */
void nx2_vblk_stop(void);                     /* after its stop */
#endif
