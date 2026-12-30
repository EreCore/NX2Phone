/* SPDX-License-Identifier: GPL-2.0-or-later
 * Simulator host replacement for /dev/nx2gfx (tests/gralloc only).
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Provides real zeroed host memory per buffer, real format plane layouts,
 * a 60 Hz monotonic VSync clock, and strict leak/double-free checking at
 * process exit. Strongly overrides the weak -ENODEV hooks in lkl.o.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../common/nx2p_gfx.h"
#include "../../host/include/nx2p_gfx_host.h"
#include "../../host/include/nx2host.h"
#include "../../kernel/nx2kernel.h"
#include "../../rt/sync/sync.h"

#define SIM_DISP_W 1280U
#define SIM_DISP_H 720U
#define SIM_DISP_REFRESH_MHZ 60000U
#define SIM_DISP_DPI 240U
#define SIM_MAX_BUFFERS 1024

struct sim_buf {
	uint64_t id;
	void *mem;
	uint64_t size;
	uint32_t width, height, format, stride, state;
	int in_use;
};

static struct nx2_mutex g_lock;
static int g_init;
static struct sim_buf g_bufs[SIM_MAX_BUFFERS];
static uint64_t g_next_id = 1;
static uint64_t g_allocs, g_frees, g_live, g_peak_live, g_live_bytes;
static uint64_t g_double_frees, g_unknown_frees, g_presents, g_vsyncs;
static uint64_t g_frame_seq;
static uint64_t g_vsync_t0_ns;
static uint64_t g_vsync_count;

static void sim_gfx_atexit_check(void)
{
	fprintf(stderr,
		"SIM_GFX allocs=%llu frees=%llu peak=%llu live=%llu live_bytes=%llu "
		"double_frees=%llu unknown_frees=%llu presents=%llu vsyncs=%llu\n",
		(unsigned long long)g_allocs, (unsigned long long)g_frees,
		(unsigned long long)g_peak_live, (unsigned long long)g_live,
		(unsigned long long)g_live_bytes, (unsigned long long)g_double_frees,
		(unsigned long long)g_unknown_frees, (unsigned long long)g_presents,
		(unsigned long long)g_vsyncs);
	fflush(stderr);

	if (g_live != 0 || g_live_bytes != 0 || g_double_frees != 0 || g_unknown_frees != 0) {
		fprintf(stderr, "FATAL SIM_GFX leak/corruption detected (live=%llu double=%llu unknown=%llu)\n",
			(unsigned long long)g_live, (unsigned long long)g_double_frees,
			(unsigned long long)g_unknown_frees);
		fflush(stderr);
		_exit(97);
	}
}

static void sim_ensure_init(void)
{
	if (!__atomic_load_n(&g_init, __ATOMIC_ACQUIRE)) {
		nx2_mutex_init(&g_lock, 0);
		atexit(sim_gfx_atexit_check);
		__atomic_store_n(&g_init, 1, __ATOMIC_RELEASE);
	}
}

static uint32_t align_up(uint32_t v, uint32_t a)
{
	return (v + a - 1U) & ~(a - 1U);
}

static int compute_layout(struct nx2p_gfx_buffer *b)
{
	memset(b->plane_offset, 0, sizeof(b->plane_offset));
	memset(b->plane_stride, 0, sizeof(b->plane_stride));

	switch (b->format) {
	case NX2P_FMT_RGBA_8888:
	case NX2P_FMT_RGBX_8888:
	case NX2P_FMT_BGRA_8888:
	case NX2P_FMT_RGBA_1010102:
	case NX2P_FMT_IMPLEMENTATION: {
		uint32_t st = align_up(b->width, 16U);
		b->stride = st;
		b->size = (uint64_t)st * 4ULL * (uint64_t)b->height;
		return 0;
	}
	case NX2P_FMT_RGB_565: {
		uint32_t st = align_up(b->width, 16U);
		b->stride = st;
		b->size = (uint64_t)st * 2ULL * (uint64_t)b->height;
		return 0;
	}
	case NX2P_FMT_RGBA_FP16: {
		uint32_t st = align_up(b->width, 16U);
		b->stride = st;
		b->size = (uint64_t)st * 8ULL * (uint64_t)b->height;
		return 0;
	}
	case NX2P_FMT_R_8: {
		uint32_t st = align_up(b->width, 16U);
		b->stride = st;
		b->size = (uint64_t)st * (uint64_t)b->height;
		return 0;
	}
	case NX2P_FMT_BLOB:
		if (b->height != 1U)
			return -EINVAL;
		b->stride = b->width;
		b->size = b->width;
		return 0;
	case NX2P_FMT_YCBCR_420_888: {
		uint32_t ys = align_up(b->width, 16U);
		uint32_t uvs = align_up(((b->width + 1U) / 2U) * 2U, 16U);
		uint32_t ch = (b->height + 1U) / 2U;
		uint64_t y_bytes = (uint64_t)ys * b->height;
		uint64_t uv_bytes = (uint64_t)uvs * ch;
		b->stride = ys;
		b->plane_offset[0] = 0;
		b->plane_stride[0] = ys;
		b->plane_offset[1] = (uint32_t)y_bytes;
		b->plane_stride[1] = uvs;
		b->size = y_bytes + uv_bytes;
		return 0;
	}
	case NX2P_FMT_YV12: {
		if ((b->width & 1U) || (b->height & 1U))
			return -EINVAL;
		uint32_t ys = align_up(b->width, 16U);
		uint32_t cs = align_up(ys / 2U, 16U);
		uint64_t y_bytes = (uint64_t)ys * b->height;
		uint64_t c_bytes = (uint64_t)cs * (b->height / 2U);
		b->stride = ys;
		b->plane_offset[0] = 0;
		b->plane_stride[0] = ys;
		b->plane_offset[1] = (uint32_t)y_bytes;
		b->plane_stride[1] = cs;
		b->plane_offset[2] = (uint32_t)(y_bytes + c_bytes);
		b->plane_stride[2] = cs;
		b->size = y_bytes + 2ULL * c_bytes;
		return 0;
	}
	default:
		return -EINVAL;
	}
}

static struct sim_buf *find_buf_locked(uint64_t id)
{
	if (id == 0)
		return NULL;
	for (int i = 0; i < SIM_MAX_BUFFERS; i++) {
		if (g_bufs[i].in_use && g_bufs[i].id == id)
			return &g_bufs[i];
	}
	return NULL;
}

int nx2h_buf_alloc(struct nx2p_gfx_buffer *b)
{
	sim_ensure_init();
	if (!b || b->width == 0 || b->height == 0 || b->layers != 1)
		return -EINVAL;

	int rc = compute_layout(b);
	if (rc < 0)
		return rc;

	void *mem = NULL;
	size_t alloc_bytes = (size_t)((b->size + 4095ULL) & ~4095ULL);
	if (alloc_bytes == 0)
		alloc_bytes = 4096U;
	if (posix_memalign(&mem, 4096U, alloc_bytes) != 0 || !mem)
		return -ENOMEM;
	memset(mem, 0, alloc_bytes);

	nx2_mutex_lock(&g_lock);
	int slot = -1;
	for (int i = 0; i < SIM_MAX_BUFFERS; i++) {
		if (!g_bufs[i].in_use) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		nx2_mutex_unlock(&g_lock);
		free(mem);
		return -ENOMEM;
	}

	uint64_t id = g_next_id++;
	g_bufs[slot] = (struct sim_buf){
		.id = id,
		.mem = mem,
		.size = b->size,
		.width = b->width,
		.height = b->height,
		.format = b->format,
		.stride = b->stride,
		.state = NX2P_BUF_CPU_VALID,
		.in_use = 1,
	};
	g_allocs++;
	g_live++;
	g_live_bytes += b->size;
	if (g_live > g_peak_live)
		g_peak_live = g_live;
	nx2_mutex_unlock(&g_lock);

	b->id = id;
	b->state = NX2P_BUF_CPU_VALID;
	return 0;
}

void nx2h_buf_free(uint64_t id)
{
	sim_ensure_init();
	nx2_mutex_lock(&g_lock);
	struct sim_buf *sb = find_buf_locked(id);
	if (!sb) {
		if (id > 0 && id < g_next_id)
			g_double_frees++;
		else
			g_unknown_frees++;
		nx2_mutex_unlock(&g_lock);
		return;
	}
	void *mem = sb->mem;
	uint64_t sz = sb->size;
	sb->in_use = 0;
	sb->id = 0;
	sb->mem = NULL;
	g_frees++;
	g_live--;
	g_live_bytes -= sz;
	nx2_mutex_unlock(&g_lock);

	/* Poison before free so any premature release is caught immediately. */
	memset(mem, 0xdd, (size_t)sz);
	free(mem);
}

int nx2h_buf_access(uint64_t id, int begin, uint32_t mode, uint64_t *address)
{
	sim_ensure_init();
	nx2_mutex_lock(&g_lock);
	struct sim_buf *sb = find_buf_locked(id);
	if (!sb) {
		nx2_mutex_unlock(&g_lock);
		return -ENOENT;
	}
	if (begin) {
		sb->state |= NX2P_BUF_CPU_VALID;
		if (address)
			*address = (uint64_t)(uintptr_t)sb->mem;
	} else {
		if (mode & NX2P_ACCESS_WRITE) {
			sb->state |= NX2P_BUF_CPU_VALID;
			sb->state &= ~NX2P_BUF_GPU_VALID;
		}
	}
	nx2_mutex_unlock(&g_lock);
	return 0;
}

uint32_t nx2h_buf_state(uint64_t id)
{
	sim_ensure_init();
	nx2_mutex_lock(&g_lock);
	struct sim_buf *sb = find_buf_locked(id);
	uint32_t st = sb ? sb->state : 0;
	nx2_mutex_unlock(&g_lock);
	return st;
}

void *nx2h_buf_image(uint64_t id)
{
	(void)id;
	return NULL;
}

int nx2h_buf_gpu_begin(uint64_t id, int write)
{
	(void)id;
	(void)write;
	return -ENODEV;
}

int nx2h_buf_gpu_end(uint64_t id, int write)
{
	(void)id;
	(void)write;
	return -ENODEV;
}

int nx2h_scr_info(struct nx2p_gfx_display *d)
{
	sim_ensure_init();
	if (!d)
		return -EINVAL;
	memset(d, 0, sizeof(*d));
	d->width = SIM_DISP_W;
	d->height = SIM_DISP_H;
	d->refresh_mhz = SIM_DISP_REFRESH_MHZ;
	d->dpi = SIM_DISP_DPI;
	d->docked = 0;
	return 0;
}

int nx2h_scr_present(uint64_t id, uint64_t expected_ns, uint64_t *frame)
{
	sim_ensure_init();
	nx2_mutex_lock(&g_lock);
	struct sim_buf *sb = find_buf_locked(id);
	if (!sb) {
		nx2_mutex_unlock(&g_lock);
		return -ENOENT;
	}
	nx2_mutex_unlock(&g_lock);

	if (expected_ns > 0) {
		uint64_t now = nx2k_mono_ns();
		if (expected_ns > now) {
			uint64_t dt = expected_ns - now;
			if (dt > 100000000ULL)
				dt = 100000000ULL;
			nx2h_sleep_ns(dt);
		}
	}

	nx2_mutex_lock(&g_lock);
	g_frame_seq++;
	g_presents++;
	if (frame)
		*frame = g_frame_seq;
	nx2_mutex_unlock(&g_lock);
	return 0;
}

/* Real phase-locked 60 Hz clock; returns kernel-aligned CLOCK_MONOTONIC timestamps. */
int nx2h_scr_vsync(uint64_t *ns, uint64_t *count)
{
	sim_ensure_init();
	const uint64_t period_ns = 1000000000ULL / 60ULL;
	uint64_t now = nx2h_monotonic_ns();

	if (g_vsync_t0_ns == 0) {
		g_vsync_t0_ns = now;
		g_vsync_count = 0;
	}

	uint64_t next_idx = g_vsync_count + 1ULL;
	uint64_t target = g_vsync_t0_ns + (next_idx * 1000000000ULL) / 60ULL;
	if (target <= now) {
		/* Re-sync count if VSync was idle for a while, preserving accurate missed count. */
		uint64_t elapsed = now - g_vsync_t0_ns;
		next_idx = elapsed / period_ns + 1ULL;
		target = g_vsync_t0_ns + (next_idx * 1000000000ULL) / 60ULL;
	}

	if (target > now)
		nx2h_sleep_ns(target - now);

	g_vsync_count = next_idx;
	__atomic_fetch_add(&g_vsyncs, 1, __ATOMIC_RELAXED);

	if (ns)
		*ns = nx2k_mono_ns();
	if (count)
		*count = g_vsync_count;
	return 0;
}
