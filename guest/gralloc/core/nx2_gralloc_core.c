/* SPDX-License-Identifier: GPL-2.0-or-later
 * Allocator and process-local Mapper registry over /dev/nx2gfx and memfd.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "../../../common/nx2p_gfx.h"
#include "nx2_gralloc.h"

#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif

#define NX2G_STD_META_NAME "android.hardware.graphics.common.StandardMetadataType"

struct nx2g_imported_entry {
	struct nx2g_imported_entry *next;
	struct nx2g_native_handle *handle;
	struct nx2g_shared_meta *meta;
	size_t meta_size;
	uint32_t lock_count;
	uint32_t lock_mode;
	void *locked_addr;
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_gfx_fd = -1;
static struct nx2g_imported_entry *g_imported_head = NULL;

static int open_gfx_device_locked(void)
{
	if (g_gfx_fd >= 0)
		return g_gfx_fd;

	int fd = open(NX2P_GFX_DEVICE, O_RDWR | O_CLOEXEC);
	if (fd < 0)
		return -errno;

	uint32_t abi = 0;
	if (ioctl(fd, NX2P_GFX_VERSION, &abi) != 0 || abi != NX2P_GFX_ABI) {
		int err = errno ? -errno : -EPROTO;
		close(fd);
		return err;
	}
	g_gfx_fd = fd;
	return g_gfx_fd;
}

static int create_memfd(const char *name)
{
	return (int)syscall(SYS_memfd_create, name, MFD_CLOEXEC);
}

static size_t align_page(size_t n)
{
	size_t pg = (size_t)sysconf(_SC_PAGESIZE);
	if (pg == 0)
		pg = 4096U;
	return (n + pg - 1U) & ~(pg - 1U);
}

static struct nx2g_native_handle *alloc_handle_storage(void)
{
	size_t bytes = sizeof(struct nx2g_native_handle) +
		       (size_t)(NX2G_HANDLE_NUM_FDS + NX2G_HANDLE_NUM_INTS) * sizeof(int);
	struct nx2g_native_handle *h = calloc(1, bytes);
	if (!h)
		return NULL;
	h->version = (int)sizeof(struct nx2g_native_handle);
	h->num_fds = NX2G_HANDLE_NUM_FDS;
	h->num_ints = NX2G_HANDLE_NUM_INTS;
	h->data[0] = -1;
	h->data[1] = -1;
	return h;
}

void nx2g_raw_handle_free(struct nx2g_native_handle *h)
{
	if (!h)
		return;
	if (h->num_fds >= 1 && h->data[0] >= 0)
		close(h->data[0]);
	if (h->num_fds >= 2 && h->data[1] >= 0)
		close(h->data[1]);
	free(h);
}

static int alloc_one_buffer(int dev_fd, const struct nx2g_desc *desc, uint32_t resolved_fmt,
			    struct nx2g_native_handle **out_h, uint32_t *out_stride)
{
	struct nx2p_gfx_buffer kbuf;
	struct nx2g_native_handle *h = NULL;
	struct nx2g_shared_meta *meta = MAP_FAILED;
	struct nx2g_handle_ints *in;
	size_t meta_size;
	int meta_fd = -1;

	memset(&kbuf, 0, sizeof(kbuf));
	kbuf.width = (uint32_t)desc->width;
	kbuf.height = (uint32_t)desc->height;
	kbuf.layers = (uint32_t)desc->layers;
	kbuf.format = resolved_fmt;
	kbuf.usage = desc->usage;
	kbuf.fd = -1;
	memcpy(kbuf.name, desc->name, sizeof(kbuf.name) - 1U);
	kbuf.name[sizeof(kbuf.name) - 1U] = '\0';

	if (ioctl(dev_fd, NX2P_GFX_ALLOC, &kbuf) != 0) {
		if (errno == ENOMEM || errno == EMFILE || errno == ENFILE)
			return NX2G_ERR_NO_RESOURCES;
		if (errno == EINVAL)
			return NX2G_ERR_BAD_DESCRIPTOR;
		return NX2G_ERR_NO_RESOURCES;
	}
	if (kbuf.fd < 0 || kbuf.id == 0 || kbuf.size == 0) {
		if (kbuf.fd >= 0)
			close(kbuf.fd);
		return NX2G_ERR_NO_RESOURCES;
	}

	meta_size = align_page(NX2G_META_RESERVED_OFFSET + (size_t)desc->reserved_size);
	if (meta_size > NX2G_MAX_META_SIZE) {
		close(kbuf.fd);
		return NX2G_ERR_NO_RESOURCES;
	}

	meta_fd = create_memfd("nx2g-meta");
	if (meta_fd < 0) {
		close(kbuf.fd);
		return NX2G_ERR_NO_RESOURCES;
	}
	if (ftruncate(meta_fd, (off_t)meta_size) != 0) {
		close(meta_fd);
		close(kbuf.fd);
		return NX2G_ERR_NO_RESOURCES;
	}

	meta = mmap(NULL, meta_size, PROT_READ | PROT_WRITE, MAP_SHARED, meta_fd, 0);
	if (meta == MAP_FAILED) {
		close(meta_fd);
		close(kbuf.fd);
		return NX2G_ERR_NO_RESOURCES;
	}

	memset(meta, 0, meta_size);
	meta->magic = NX2G_META_MAGIC;
	meta->version = NX2G_META_VERSION;
	meta->buffer_id = kbuf.id;
	meta->reserved_offset = NX2G_META_RESERVED_OFFSET;
	meta->reserved_size = (uint64_t)desc->reserved_size;
	memcpy(meta->name, desc->name, sizeof(meta->name) - 1U);
	meta->name[sizeof(meta->name) - 1U] = '\0';
	meta->dataspace = 0;  /* Dataspace::UNKNOWN */
	meta->blend_mode = 0; /* BlendMode::INVALID */
	munmap(meta, meta_size);

	h = alloc_handle_storage();
	if (!h) {
		close(meta_fd);
		close(kbuf.fd);
		return NX2G_ERR_NO_RESOURCES;
	}

	h->data[0] = kbuf.fd;
	h->data[1] = meta_fd;

	in = nx2g_handle_ints_mut(h);
	in->magic = NX2G_HANDLE_MAGIC;
	in->abi_version = NX2G_HANDLE_ABI_VERSION;
	nx2g_u64_to_parts(kbuf.id, &in->id_lo, &in->id_hi);
	nx2g_u64_to_parts(kbuf.size, &in->size_lo, &in->size_hi);
	in->width = kbuf.width;
	in->height = kbuf.height;
	in->layers = kbuf.layers;
	in->stride = kbuf.stride;
	in->format_requested = desc->format;
	in->format_resolved = resolved_fmt;
	nx2g_u64_to_parts(desc->usage, &in->usage_lo, &in->usage_hi);
	for (int i = 0; i < 3; i++) {
		in->plane_offset[i] = kbuf.plane_offset[i];
		in->plane_stride[i] = kbuf.plane_stride[i];
	}
	in->meta_size = (uint32_t)meta_size;
	nx2g_u64_to_parts((uint64_t)desc->reserved_size, &in->reserved_size_lo, &in->reserved_size_hi);
	in->checksum = nx2g_handle_checksum(in);

	if (nx2g_validate_handle_struct(h) != NX2G_OK) {
		nx2g_raw_handle_free(h);
		return NX2G_ERR_NO_RESOURCES;
	}

	*out_h = h;
	*out_stride = kbuf.stride;
	return NX2G_OK;
}

int nx2g_alloc(const struct nx2g_desc *desc, uint32_t count,
	       struct nx2g_native_handle **out_handles, uint32_t *out_stride)
{
	uint32_t resolved_fmt = 0;
	int err, dev_fd;

	if (!desc || !out_handles || !out_stride || count == 0)
		return NX2G_ERR_BAD_DESCRIPTOR;

	err = nx2g_validate_desc(desc, &resolved_fmt);
	if (err != NX2G_OK)
		return err;

	pthread_mutex_lock(&g_lock);
	dev_fd = open_gfx_device_locked();
	pthread_mutex_unlock(&g_lock);
	if (dev_fd < 0)
		return NX2G_ERR_NO_RESOURCES;

	uint32_t stride = 0;
	for (uint32_t i = 0; i < count; i++) {
		uint32_t s = 0;
		out_handles[i] = NULL;
		err = alloc_one_buffer(dev_fd, desc, resolved_fmt, &out_handles[i], &s);
		if (err != NX2G_OK) {
			for (uint32_t j = 0; j < i; j++) {
				nx2g_raw_handle_free(out_handles[j]);
				out_handles[j] = NULL;
			}
			return err;
		}
		if (i == 0)
			stride = s;
	}
	*out_stride = stride;
	return NX2G_OK;
}

/* ---- Process-local imported buffer registry ---- */

static struct nx2g_imported_entry *find_imported_locked(const struct nx2g_native_handle *h)
{
	if (!h)
		return NULL;
	for (struct nx2g_imported_entry *e = g_imported_head; e; e = e->next) {
		if (e->handle == h)
			return e;
	}
	return NULL;
}

int nx2g_import(const struct nx2g_native_handle *raw, const struct nx2g_native_handle **out_imported)
{
	const struct nx2g_handle_ints *in;
	struct nx2p_gfx_buffer kinfo;
	struct stat st;
	struct nx2g_native_handle *copy = NULL;
	struct nx2g_shared_meta *meta = MAP_FAILED;
	struct nx2g_imported_entry *entry = NULL;
	int dup_buf = -1, dup_meta = -1;
	uint64_t id, size, res_size;

	if (!out_imported)
		return NX2G_ERR_BAD_VALUE;
	*out_imported = NULL;

	/* Step 1: Pure structural + checksum check before touching any fd or memory. */
	if (nx2g_validate_handle_struct(raw) != NX2G_OK)
		return NX2G_ERR_BAD_BUFFER;

	in = nx2g_handle_cints(raw);
	id = nx2g_u64_from_parts(in->id_lo, in->id_hi);
	size = nx2g_u64_from_parts(in->size_lo, in->size_hi);
	res_size = nx2g_u64_from_parts(in->reserved_size_lo, in->reserved_size_hi);

	/* Step 2: Cross-check buf_fd with kernel /dev/nx2gfx so forged fds/numbers are rejected. */
	memset(&kinfo, 0, sizeof(kinfo));
	if (ioctl(nx2g_handle_buf_fd(raw), NX2P_BUF_INFO, &kinfo) != 0)
		return NX2G_ERR_BAD_BUFFER;

	if (kinfo.id != id || kinfo.width != in->width || kinfo.height != in->height ||
	    kinfo.layers != in->layers || kinfo.stride != in->stride || kinfo.size != size ||
	    kinfo.format != in->format_resolved)
		return NX2G_ERR_BAD_BUFFER;
	for (int i = 0; i < 3; i++) {
		if (kinfo.plane_offset[i] != in->plane_offset[i] ||
		    kinfo.plane_stride[i] != in->plane_stride[i])
			return NX2G_ERR_BAD_BUFFER;
	}

	/* Step 3: Cross-check meta_fd size and file type before mapping. */
	if (fstat(nx2g_handle_meta_fd(raw), &st) != 0 || !S_ISREG(st.st_mode) ||
	    st.st_size < 0 || (uint64_t)st.st_size != (uint64_t)in->meta_size)
		return NX2G_ERR_BAD_BUFFER;

	/* Step 4: Dup both fds so imported handle lifetime is independent of raw. */
	dup_buf = fcntl(nx2g_handle_buf_fd(raw), F_DUPFD_CLOEXEC, 0);
	if (dup_buf < 0)
		return NX2G_ERR_NO_RESOURCES;
	dup_meta = fcntl(nx2g_handle_meta_fd(raw), F_DUPFD_CLOEXEC, 0);
	if (dup_meta < 0) {
		close(dup_buf);
		return NX2G_ERR_NO_RESOURCES;
	}

	meta = mmap(NULL, in->meta_size, PROT_READ | PROT_WRITE, MAP_SHARED, dup_meta, 0);
	if (meta == MAP_FAILED) {
		close(dup_meta);
		close(dup_buf);
		return NX2G_ERR_NO_RESOURCES;
	}

	/* Step 5: Verify shared metadata header matches handle ID and reserved bounds. */
	if (meta->magic != NX2G_META_MAGIC || meta->version != NX2G_META_VERSION ||
	    meta->buffer_id != id || meta->reserved_size != res_size ||
	    meta->reserved_offset < sizeof(struct nx2g_shared_meta) ||
	    (meta->reserved_offset & 7U) != 0 ||
	    meta->reserved_offset > in->meta_size ||
	    res_size > (uint64_t)in->meta_size - meta->reserved_offset) {
		munmap(meta, in->meta_size);
		close(dup_meta);
		close(dup_buf);
		return NX2G_ERR_BAD_BUFFER;
	}

	copy = alloc_handle_storage();
	entry = calloc(1, sizeof(*entry));
	if (!copy || !entry) {
		free(copy);
		free(entry);
		munmap(meta, in->meta_size);
		close(dup_meta);
		close(dup_buf);
		return NX2G_ERR_NO_RESOURCES;
	}

	copy->data[0] = dup_buf;
	copy->data[1] = dup_meta;
	memcpy(nx2g_handle_ints_mut(copy), in, sizeof(*in));

	entry->handle = copy;
	entry->meta = meta;
	entry->meta_size = in->meta_size;

	pthread_mutex_lock(&g_lock);
	entry->next = g_imported_head;
	g_imported_head = entry;
	pthread_mutex_unlock(&g_lock);

	*out_imported = copy;
	return NX2G_OK;
}

int nx2g_free(const struct nx2g_native_handle *imported)
{
	struct nx2g_imported_entry *found = NULL;

	if (!imported)
		return NX2G_ERR_BAD_BUFFER;

	pthread_mutex_lock(&g_lock);
	for (struct nx2g_imported_entry **pp = &g_imported_head; *pp; pp = &(*pp)->next) {
		if ((*pp)->handle == imported) {
			found = *pp;
			*pp = found->next;
			break;
		}
	}
	pthread_mutex_unlock(&g_lock);

	if (!found)
		return NX2G_ERR_BAD_BUFFER;

	if (found->lock_count > 0) {
		struct nx2p_gfx_access acc = {
			.begin = 0,
			.mode = found->lock_mode,
			.acquire_fence = -1,
			.release_fence = -1,
			.address = 0,
		};
		(void)ioctl(nx2g_handle_buf_fd(found->handle), NX2P_BUF_ACCESS, &acc);
		if (acc.release_fence >= 0)
			close(acc.release_fence);
	}

	munmap(found->meta, found->meta_size);
	nx2g_raw_handle_free(found->handle);
	free(found);
	return NX2G_OK;
}

int nx2g_get_transport_size(const struct nx2g_native_handle *imported, uint32_t *out_fds, uint32_t *out_ints)
{
	if (!out_fds || !out_ints)
		return NX2G_ERR_BAD_VALUE;

	pthread_mutex_lock(&g_lock);
	bool valid = find_imported_locked(imported) != NULL;
	pthread_mutex_unlock(&g_lock);
	if (!valid)
		return NX2G_ERR_BAD_BUFFER;

	*out_fds = NX2G_HANDLE_NUM_FDS;
	*out_ints = NX2G_HANDLE_NUM_INTS;
	return NX2G_OK;
}

static bool access_region_valid(struct nx2g_rect r, uint32_t width, uint32_t height)
{
	if (r.left == 0 && r.top == 0 && r.right == 0 && r.bottom == 0)
		return true;
	if (r.left < 0 || r.top < 0 || r.right < r.left || r.bottom < r.top)
		return false;
	if ((uint32_t)r.right > width || (uint32_t)r.bottom > height)
		return false;
	return true;
}

static int cpu_usage_to_mode(uint64_t cpu_usage, uint64_t alloc_usage, uint32_t *out_mode)
{
	uint64_t r = cpu_usage & NX2G_USAGE_CPU_READ_MASK;
	uint64_t w = (cpu_usage & NX2G_USAGE_CPU_WRITE_MASK) >> 4;
	uint32_t mode = 0;

	if (cpu_usage == 0)
		return NX2G_ERR_BAD_VALUE;
	if ((cpu_usage & ~(NX2G_USAGE_CPU_READ_MASK | NX2G_USAGE_CPU_WRITE_MASK)) != 0)
		return NX2G_ERR_BAD_VALUE;
	if ((r != 0 && r != 2 && r != 3) || (w != 0 && w != 2 && w != 3))
		return NX2G_ERR_BAD_VALUE;

	if (r != 0) {
		if ((alloc_usage & NX2G_USAGE_CPU_READ_MASK) == 0)
			return NX2G_ERR_BAD_VALUE;
		mode |= NX2P_ACCESS_READ;
	}
	if (w != 0) {
		if ((alloc_usage & NX2G_USAGE_CPU_WRITE_MASK) == 0)
			return NX2G_ERR_BAD_VALUE;
		mode |= NX2P_ACCESS_WRITE;
	}
	if (mode == 0)
		return NX2G_ERR_BAD_VALUE;
	*out_mode = mode;
	return NX2G_OK;
}

int nx2g_lock(const struct nx2g_native_handle *imported, uint64_t cpu_usage, struct nx2g_rect region,
	      int acquire_fence, void **out_data)
{
	struct nx2g_imported_entry *entry;
	const struct nx2g_handle_ints *in;
	uint32_t mode = 0;
	int buf_fd = -1;
	int err;

	if (!out_data) {
		if (acquire_fence >= 0)
			close(acquire_fence);
		return NX2G_ERR_BAD_VALUE;
	}
	*out_data = NULL;

	pthread_mutex_lock(&g_lock);
	entry = find_imported_locked(imported);
	if (!entry) {
		pthread_mutex_unlock(&g_lock);
		if (acquire_fence >= 0)
			close(acquire_fence);
		return NX2G_ERR_BAD_BUFFER;
	}

	in = nx2g_handle_cints(entry->handle);
	err = cpu_usage_to_mode(cpu_usage, nx2g_u64_from_parts(in->usage_lo, in->usage_hi), &mode);
	if (err != NX2G_OK || !access_region_valid(region, in->width, in->height)) {
		pthread_mutex_unlock(&g_lock);
		if (acquire_fence >= 0)
			close(acquire_fence);
		return NX2G_ERR_BAD_VALUE;
	}

	buf_fd = nx2g_handle_buf_fd(entry->handle);
	/* Release g_lock before ioctl so a blocking acquire_fence never stalls
	 * other threads using the mapper in the same process. */
	pthread_mutex_unlock(&g_lock);

	struct nx2p_gfx_access acc = {
		.begin = 1,
		.mode = mode,
		.acquire_fence = acquire_fence,
		.release_fence = -1,
		.address = 0,
	};
	int rc = ioctl(buf_fd, NX2P_BUF_ACCESS, &acc);
	int saved_errno = rc != 0 ? errno : 0;

	/* AIMapper::lock always takes ownership of acquire_fence. */
	if (acquire_fence >= 0)
		close(acquire_fence);

	if (rc != 0) {
		if (saved_errno == EINVAL)
			return NX2G_ERR_BAD_VALUE;
		if (saved_errno == EBADF)
			return NX2G_ERR_BAD_BUFFER;
		return NX2G_ERR_NO_RESOURCES;
	}
	if (acc.address == 0)
		return NX2G_ERR_NO_RESOURCES;

	pthread_mutex_lock(&g_lock);
	entry = find_imported_locked(imported);
	if (!entry) {
		pthread_mutex_unlock(&g_lock);
		return NX2G_ERR_BAD_BUFFER;
	}
	entry->lock_count++;
	entry->lock_mode |= mode;
	entry->locked_addr = (void *)(uintptr_t)acc.address;
	*out_data = entry->locked_addr;
	pthread_mutex_unlock(&g_lock);

	__sync_synchronize();
	return NX2G_OK;
}

int nx2g_unlock(const struct nx2g_native_handle *imported, int *out_release_fence)
{
	struct nx2g_imported_entry *entry;
	int buf_fd = -1;
	uint32_t mode = 0;
	bool do_end = false;

	if (!out_release_fence)
		return NX2G_ERR_BAD_VALUE;
	*out_release_fence = -1;

	pthread_mutex_lock(&g_lock);
	entry = find_imported_locked(imported);
	if (!entry || entry->lock_count == 0) {
		pthread_mutex_unlock(&g_lock);
		return NX2G_ERR_BAD_BUFFER;
	}
	entry->lock_count--;
	if (entry->lock_count == 0) {
		do_end = true;
		buf_fd = nx2g_handle_buf_fd(entry->handle);
		mode = entry->lock_mode;
		entry->lock_mode = 0;
		entry->locked_addr = NULL;
	}
	pthread_mutex_unlock(&g_lock);

	__sync_synchronize();
	if (do_end) {
		struct nx2p_gfx_access acc = {
			.begin = 0,
			.mode = mode,
			.acquire_fence = -1,
			.release_fence = -1,
			.address = 0,
		};
		if (ioctl(buf_fd, NX2P_BUF_ACCESS, &acc) != 0)
			return NX2G_ERR_BAD_BUFFER;
		*out_release_fence = acc.release_fence;
	}
	return NX2G_OK;
}

int nx2g_flush_locked(const struct nx2g_native_handle *imported)
{
	struct nx2g_imported_entry *entry;
	int buf_fd = -1;
	uint32_t mode = 0;

	pthread_mutex_lock(&g_lock);
	entry = find_imported_locked(imported);
	if (!entry || entry->lock_count == 0) {
		pthread_mutex_unlock(&g_lock);
		return NX2G_ERR_BAD_BUFFER;
	}
	buf_fd = nx2g_handle_buf_fd(entry->handle);
	mode = entry->lock_mode;
	pthread_mutex_unlock(&g_lock);

	__sync_synchronize();
	struct nx2p_gfx_access acc = {
		.begin = 0,
		.mode = mode,
		.acquire_fence = -1,
		.release_fence = -1,
		.address = 0,
	};
	if (ioctl(buf_fd, NX2P_BUF_ACCESS, &acc) != 0)
		return NX2G_ERR_BAD_BUFFER;
	if (acc.release_fence >= 0)
		close(acc.release_fence);
	return NX2G_OK;
}

int nx2g_reread_locked(const struct nx2g_native_handle *imported)
{
	struct nx2g_imported_entry *entry;
	int buf_fd = -1;

	pthread_mutex_lock(&g_lock);
	entry = find_imported_locked(imported);
	if (!entry || entry->lock_count == 0) {
		pthread_mutex_unlock(&g_lock);
		return NX2G_ERR_BAD_BUFFER;
	}
	buf_fd = nx2g_handle_buf_fd(entry->handle);
	pthread_mutex_unlock(&g_lock);

	struct nx2p_gfx_access acc = {
		.begin = 1,
		.mode = NX2P_ACCESS_READ,
		.acquire_fence = -1,
		.release_fence = -1,
		.address = 0,
	};
	if (ioctl(buf_fd, NX2P_BUF_ACCESS, &acc) != 0)
		return NX2G_ERR_NO_RESOURCES;
	__sync_synchronize();
	return NX2G_OK;
}

int32_t nx2g_get_standard_metadata(const struct nx2g_native_handle *imported, int64_t std_type,
				   void *dest, size_t dest_size)
{
	struct nx2g_imported_entry *entry;
	int32_t ret;

	pthread_mutex_lock(&g_lock);
	entry = find_imported_locked(imported);
	if (!entry) {
		pthread_mutex_unlock(&g_lock);
		return -NX2G_ERR_BAD_BUFFER;
	}
	ret = nx2g_encode_std_meta(nx2g_handle_cints(entry->handle), entry->meta, std_type, dest, dest_size);
	pthread_mutex_unlock(&g_lock);
	return ret;
}

int32_t nx2g_get_metadata(const struct nx2g_native_handle *imported, struct nx2g_meta_type type,
			  void *dest, size_t dest_size)
{
	if (!type.name)
		return -NX2G_ERR_UNSUPPORTED;
	if (strcmp(type.name, NX2G_STD_META_NAME) != 0) {
		/* Still validate handle first so bad buffer errors take precedence. */
		pthread_mutex_lock(&g_lock);
		bool valid = find_imported_locked(imported) != NULL;
		pthread_mutex_unlock(&g_lock);
		return valid ? -NX2G_ERR_UNSUPPORTED : -NX2G_ERR_BAD_BUFFER;
	}
	return nx2g_get_standard_metadata(imported, type.value, dest, dest_size);
}

int nx2g_set_standard_metadata(const struct nx2g_native_handle *imported, int64_t std_type,
			       const void *data, size_t data_size)
{
	struct nx2g_imported_entry *entry;
	int ret;

	pthread_mutex_lock(&g_lock);
	entry = find_imported_locked(imported);
	if (!entry) {
		pthread_mutex_unlock(&g_lock);
		return NX2G_ERR_BAD_BUFFER;
	}
	ret = nx2g_apply_std_meta(entry->meta, std_type, data, data_size);
	pthread_mutex_unlock(&g_lock);
	return ret;
}

int nx2g_set_metadata(const struct nx2g_native_handle *imported, struct nx2g_meta_type type,
		      const void *data, size_t data_size)
{
	if (!type.name)
		return NX2G_ERR_UNSUPPORTED;
	if (strcmp(type.name, NX2G_STD_META_NAME) != 0) {
		pthread_mutex_lock(&g_lock);
		bool valid = find_imported_locked(imported) != NULL;
		pthread_mutex_unlock(&g_lock);
		return valid ? NX2G_ERR_UNSUPPORTED : NX2G_ERR_BAD_BUFFER;
	}
	return nx2g_set_standard_metadata(imported, type.value, data, data_size);
}

static int dump_one_unlocked(const struct nx2g_handle_ints *ints, const struct nx2g_shared_meta *meta,
			     nx2g_dump_cb cb, void *ctx)
{
	const struct nx2g_meta_desc *list = NULL;
	size_t count = 0;
	uint8_t stack_buf[1024];

	nx2g_list_supported_metadata(&list, &count);
	for (size_t i = 0; i < count; i++) {
		if (!list[i].is_gettable)
			continue;
		int32_t need = nx2g_encode_std_meta(ints, meta, list[i].type.value,
						    stack_buf, sizeof(stack_buf));
		if (need < 0)
			continue;
		if ((size_t)need <= sizeof(stack_buf)) {
			cb(ctx, list[i].type, stack_buf, (size_t)need);
		} else {
			uint8_t *heap_buf = malloc((size_t)need);
			if (!heap_buf)
				return NX2G_ERR_NO_RESOURCES;
			int32_t wrote = nx2g_encode_std_meta(ints, meta, list[i].type.value,
							     heap_buf, (size_t)need);
			if (wrote >= 0)
				cb(ctx, list[i].type, heap_buf, (size_t)wrote);
			free(heap_buf);
		}
	}
	return NX2G_OK;
}

int nx2g_dump_buffer(const struct nx2g_native_handle *imported, nx2g_dump_cb cb, void *ctx)
{
	struct nx2g_imported_entry *entry;
	struct nx2g_handle_ints ints_copy;
	struct nx2g_shared_meta meta_copy;

	if (!cb)
		return NX2G_ERR_BAD_VALUE;

	pthread_mutex_lock(&g_lock);
	entry = find_imported_locked(imported);
	if (!entry) {
		pthread_mutex_unlock(&g_lock);
		return NX2G_ERR_BAD_BUFFER;
	}
	ints_copy = *nx2g_handle_cints(entry->handle);
	meta_copy = *entry->meta;
	pthread_mutex_unlock(&g_lock);

	return dump_one_unlocked(&ints_copy, &meta_copy, cb, ctx);
}

int nx2g_dump_all_buffers(nx2g_begin_dump_cb begin_cb, nx2g_dump_cb cb, void *ctx)
{
	size_t n = 0, i = 0;
	struct nx2g_handle_ints *all_ints = NULL;
	struct nx2g_shared_meta *all_meta = NULL;

	if (!begin_cb || !cb)
		return NX2G_ERR_BAD_VALUE;

	pthread_mutex_lock(&g_lock);
	for (struct nx2g_imported_entry *e = g_imported_head; e; e = e->next)
		n++;
	if (n > 0) {
		all_ints = malloc(n * sizeof(*all_ints));
		all_meta = malloc(n * sizeof(*all_meta));
		if (!all_ints || !all_meta) {
			free(all_ints);
			free(all_meta);
			pthread_mutex_unlock(&g_lock);
			return NX2G_ERR_NO_RESOURCES;
		}
		for (struct nx2g_imported_entry *e = g_imported_head; e; e = e->next) {
			all_ints[i] = *nx2g_handle_cints(e->handle);
			all_meta[i] = *e->meta;
			i++;
		}
	}
	pthread_mutex_unlock(&g_lock);

	int err = NX2G_OK;
	for (size_t k = 0; k < n; k++) {
		begin_cb(ctx);
		err = dump_one_unlocked(&all_ints[k], &all_meta[k], cb, ctx);
		if (err != NX2G_OK)
			break;
	}
	free(all_ints);
	free(all_meta);
	return err;
}

int nx2g_get_reserved_region(const struct nx2g_native_handle *imported, void **out_region, uint64_t *out_size)
{
	struct nx2g_imported_entry *entry;

	if (!out_region || !out_size)
		return NX2G_ERR_BAD_VALUE;

	pthread_mutex_lock(&g_lock);
	entry = find_imported_locked(imported);
	if (!entry) {
		pthread_mutex_unlock(&g_lock);
		return NX2G_ERR_BAD_BUFFER;
	}
	if (entry->meta->reserved_size == 0) {
		*out_region = NULL;
		*out_size = 0;
	} else {
		*out_region = (uint8_t *)entry->meta + entry->meta->reserved_offset;
		*out_size = entry->meta->reserved_size;
	}
	pthread_mutex_unlock(&g_lock);
	return NX2G_OK;
}
