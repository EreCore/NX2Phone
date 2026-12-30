/* SPDX-License-Identifier: GPL-2.0-or-later
 * Use Horizon file operations directly and equivalent positional I/O on Linux.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "sd_io.h"
#include "mem_common.h"

#include <errno.h>
#include <string.h>
#ifndef NX2_SWITCH2
#include <fcntl.h>
#include <stdlib.h>
#include <sys/statvfs.h>
#include <unistd.h>
#endif

int sd_space(uint64_t *total, uint64_t *left)
{
	const char *dir = nx2p_log_dir();
	if (!nx2p_log_is_open() || !*dir)
		return ENOENT;
#ifdef NX2_SWITCH2
	FsFileSystem *fs = fsdevGetDeviceFileSystem("sdmc");
	if (!fs)
		return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
	char root[FS_MAX_PATH] = "/";
	s64 size, avail;
	Result rc = fsFsGetTotalSpace(fs, root, &size);
	if (R_FAILED(rc))
		return (int)rc;
	nx2p_beat();
	rc = fsFsGetFreeSpace(fs, root, &avail);
	if (R_FAILED(rc))
		return (int)rc;
	if (size <= 0 || avail < 0 || avail > size)
		return EIO;
	*total = (uint64_t)size;
	*left = (uint64_t)avail;
#else
	if (getenv("NX2SIM_SD_MB")) {
		NX2P_INFO(NX2P_PREBOOT, SD_PHASE, "using configured simulator card budget");
		return nx2h_card_space(total, left);
	}
	struct statvfs v;
	if (statvfs(dir, &v))
		return errno;
	*total = (uint64_t)v.f_blocks * v.f_frsize;
	*left = (uint64_t)v.f_bavail * v.f_frsize;
#endif
	return 0;
}

int sd_create(struct sd_file *f, const char *name)
{
	const char *dir = nx2p_log_dir();
	if (!nx2p_log_is_open() || !*dir || !*name || strpbrk(name, "/\\:") || !strcmp(name, "..") || !strcmp(name, "."))
		return EINVAL;
#ifdef NX2_SWITCH2
	if (strncmp(dir, "sdmc:/", 6))
		return EINVAL;
	dir += 5;
	f->fs = fsdevGetDeviceFileSystem("sdmc");
	if (!f->fs)
		return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
#endif
	/* The Horizon service reads FS_MAX_PATH bytes, including the tail. */
	memset(f->path, 0, sizeof(f->path));
	int n = nx2p_snprintf(f->path, sizeof(f->path), "%s/%s", dir, name);
	if (n < 0 || (size_t)n >= sizeof(f->path))
		return ENAMETOOLONG;
#ifdef NX2_SWITCH2
	Result rc = fsFsCreateFile(f->fs, f->path, 0, 0);
	if (R_FAILED(rc))
		return (int)rc;
	f->created = 1;
	rc = fsFsOpenFile(f->fs, f->path, FsOpenMode_Write | FsOpenMode_Append, &f->file);
	if (R_FAILED(rc))
		return (int)rc;
#else
	f->fd = open(f->path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (f->fd < 0)
		return errno;
	f->created = 1;
#endif
	f->open = 1;
	return 0;
}

int sd_flush(struct sd_file *f)
{
#ifdef NX2_SWITCH2
	return (int)fsFileFlush(&f->file);
#else
	return fsync(f->fd) ? errno : 0;
#endif
}

int sd_write(struct sd_file *f, uint64_t offset, const void *buf, size_t size, int flush)
{
#ifdef NX2_SWITCH2
	return (int)fsFileWrite(&f->file, (s64)offset, buf, size, flush ? FsWriteOption_Flush : FsWriteOption_None);
#else
	ssize_t n = pwrite(f->fd, buf, size, (off_t)offset);
	if (n < 0)
		return errno;
	if ((size_t)n != size)
		return EIO;
	return flush ? sd_flush(f) : 0;
#endif
}

static int sd_close(struct sd_file *f)
{
	if (!f->open)
		return 0;
	f->open = 0;
#ifdef NX2_SWITCH2
	fsFileClose(&f->file);
	return 0;
#else
	return close(f->fd) ? errno : 0;
#endif
}

int sd_reopen_read(struct sd_file *f)
{
	int rc = sd_close(f);
	if (rc)
		return rc;
#ifdef NX2_SWITCH2
	Result result = fsFsOpenFile(f->fs, f->path, FsOpenMode_Read, &f->file);
	if (R_FAILED(result))
		return (int)result;
#else
	f->fd = open(f->path, O_RDONLY | O_CLOEXEC);
	if (f->fd < 0)
		return errno;
#endif
	f->open = 1;
	return 0;
}

int sd_read(struct sd_file *f, uint64_t offset, void *buf, size_t size)
{
#ifdef NX2_SWITCH2
	u64 n;
	Result rc = fsFileRead(&f->file, (s64)offset, buf, size, FsReadOption_None, &n);
	if (R_FAILED(rc))
		return (int)rc;
#else
	ssize_t n = pread(f->fd, buf, size, (off_t)offset);
	if (n < 0)
		return errno;
#endif
	return (size_t)n == size ? 0 : EIO;
}

int sd_cleanup(struct sd_file *f)
{
	int rc = sd_close(f);
	if (rc)
		nx2p_log(NX2P_PREBOOT, NX2P_K, SD_PHASE, "FAIL", "close %s rc=%d", f->path, rc);
	/* Never unlink a file that happened to have the same name before this probe. */
	if (f->created) {
#ifdef NX2_SWITCH2
		int err = (int)fsFsDeleteFile(f->fs, f->path);
#else
		int err = unlink(f->path) ? errno : 0;
#endif
		if (err) {
			nx2p_log(NX2P_PREBOOT, NX2P_K, SD_PHASE, "FAIL", "delete %s rc=%d", f->path, err);
			return err;
		}
		f->created = 0;
	}
	return rc;
}
