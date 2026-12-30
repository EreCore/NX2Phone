/* SPDX-License-Identifier: GPL-2.0-or-later
 * Exclusive scratch file access confined to the current log directory.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_SD_IO_H
#define NX2P_SD_IO_H

#include <stddef.h>
#include <stdint.h>
#ifdef NX2_SWITCH2
#include <switch.h>
#endif

#define SD_PHASE NX2P_STAGE ".CARD"

struct sd_file {
	int created, open;
#ifdef NX2_SWITCH2
	char path[FS_MAX_PATH];
	FsFileSystem *fs;
	FsFile file;
#else
	char path[4096];
	int fd;
#endif
};

/* Errors are Horizon results, errno or a negative simulator error. */
int sd_space(uint64_t *total, uint64_t *left);
int sd_create(struct sd_file *file, const char *name);
int sd_write(struct sd_file *file, uint64_t offset, const void *buf, size_t size, int flush);
int sd_flush(struct sd_file *file);
int sd_reopen_read(struct sd_file *file);
int sd_read(struct sd_file *file, uint64_t offset, void *buf, size_t size);
int sd_cleanup(struct sd_file *file);

#endif
