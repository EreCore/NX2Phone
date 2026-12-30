/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host buffer table, CPU/GPU coherency state machine, bounded presenter
 * queue and 60 Hz VSync pacing behind host/include/nx2p_gfx_host.h (WP32).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef NX2_SWITCH2
#include <malloc.h>
#endif

#include "buffers.h"
#include "buffers_os.h"
#include "../host/include/nx2h_pages.h"

/* Not there in the tests that build this file alone. */
extern int nx2h_pages_set(uint64_t addr, uint64_t len, unsigned rights, uint32_t owner) __attribute__((weak));
extern void nx2h_pages_limit(uint64_t addr, uint64_t len, unsigned rights) __attribute__((weak));
#include "../diag/include/nx2diag.h"

#define NX2B_MAX_DIM        16384U
#define NX2B_MAX_BLOB       (64ULL << 20)
#define NX2B_DEFAULT_SLOTS  2048U
#define NX2B_MAX_WAIT_NS    500000000ULL

struct present_slot {
	uint64_t id;
	uint64_t expected_ns;
	uint64_t seq;		/* 0: a picture of the host itself */
};

struct buf_entry {
	int in_use;
	int free_pending;
	uint64_t id;
	struct nx2p_gfx_buffer desc;
	uint8_t *cpu;
	size_t cpu_alloc_bytes;
	uint32_t state;
	int cpu_readers;
	int cpu_writer;
	uint32_t cpu_write_mode;
	int gpu_readers;
	int gpu_writer;
	int present_refs;
	int gl_busy;		/* one thread makes or fills the texture, the others wait */
	void *pending_prod_sync;
	struct nx2_gl_buf_res gl;
};

static struct {
	int initialized;
	int stopping;
	int auto_init;
	nx2b_mutex_t lock;
	nx2b_cond_t present_space_cv;
	nx2b_cond_t present_work_cv;
	nx2b_cond_t buf_idle_cv;
	nx2b_mutex_t vsync_lock;

	struct nx2_buffers_config cfg;
	struct buf_entry *slots;
	uint32_t cap;
	uint64_t next_id;

	struct nx2_gl_backend *gl;
	int has_egl_image;
	int has_khr_fence;
	int using_cpu_fallback;
	int shared_contexts;
	int gl_active;
	int fallback_logged;
	int docked;
	int pace_60hz;

	nx2b_thread_t present_thread;
	int present_thread_up;
	struct present_slot queue[NX2P_PRESENT_MAX_AHEAD];
	uint32_t q_head;
	uint32_t q_tail;
	uint32_t q_count;

	uint8_t *last_frame_rgba;
	size_t last_frame_bytes;
	uint64_t last_frame_seq;
	uint64_t last_captured_seq;
	uint32_t last_captured_crc32;
	uint32_t last_frame_crc32;
	uint64_t last_present_ns;
	uint32_t brightness;	/* 0 to 1000, and what the colours are multiplied with for it */
	float dim;
	uint64_t shown_id;	/* the buffer that the last picture came from */

	uint64_t vsync_anchor_ns;
	uint64_t shown_seq, shown_ns;	/* atomic: read by the kernel's interrupt */
	uint64_t swap_ns;		/* atomic: when the screen last got a picture, whoever's it was */
	int capture_once;

	int curtain;			/* closed (nx2_buffers_curtain) */
	uint64_t behind_id;		/* the phone's latest picture behind it */
	uint64_t opened_ns;		/* since then it gets brighter; 0: it is bright */

	char ppm_dir[512];
	struct nx2_buffers_stats stats;
} g_mgr;

/* ---- helpers ---- */

static uint32_t align_up_u32(uint32_t v, uint32_t a)
{
	return (v + a - 1U) & ~(a - 1U);
}

static size_t align_up_sz(size_t v, size_t a)
{
	return (v + a - 1U) & ~(a - 1U);
}

static void *alloc_zeroed_pages(size_t bytes, size_t *out_alloc)
{
	size_t sz = align_up_sz(bytes == 0 ? 4096U : bytes, 4096U);
	void *p = NULL;
#ifdef NX2_SWITCH2
	p = memalign(4096U, sz);
#else
	if (posix_memalign(&p, 4096U, sz) != 0)
		p = NULL;
#endif
	if (!p)
		return NULL;
	memset(p, 0, sz);
	*out_alloc = sz;
	return p;
}

uint32_t nx2_buffers_crc32(const void *data, size_t len)
{
	static uint32_t tbl[256];
	static int tbl_ready;
	if (!__atomic_load_n(&tbl_ready, __ATOMIC_ACQUIRE)) {
		static nx2b_mutex_t crc_lock;
		static int lock_init;
		if (!lock_init) {
			/* Table values are deterministic constants; idempotent init is race-free. */
			lock_init = 1;
		}
		(void)crc_lock;
		for (uint32_t i = 0; i < 256U; i++) {
			uint32_t c = i;
			for (int k = 0; k < 8; k++)
				c = (c >> 1) ^ (0xEDB88320U & (uint32_t)(-(int32_t)(c & 1U)));
			tbl[i] = c;
		}
		__atomic_store_n(&tbl_ready, 1, __ATOMIC_RELEASE);
	}
	const uint8_t *p = (const uint8_t *)data;
	uint32_t crc = 0xFFFFFFFFU;
	for (size_t i = 0; i < len; i++)
		crc = (crc >> 8) ^ tbl[(crc ^ p[i]) & 0xFFU];
	return ~crc;
}

static void record_invalid(const char *op, uint64_t id, const char *why)
{
	g_mgr.stats.invalid_transitions++;
	NX2_LOGW(GFX, 16410, "buffers: invalid %s on id=%llu (%s)", op,
		 (unsigned long long)id, why);
}

static struct buf_entry *find_active_locked(uint64_t id)
{
	if (!id || !g_mgr.slots)
		return NULL;
	for (uint32_t i = 0; i < g_mgr.cap; i++) {
		struct buf_entry *e = &g_mgr.slots[i];
		if (e->in_use && !e->free_pending && e->id == id)
			return e;
	}
	return NULL;
}

static struct buf_entry *find_any_locked(uint64_t id)
{
	if (!id || !g_mgr.slots)
		return NULL;
	for (uint32_t i = 0; i < g_mgr.cap; i++) {
		struct buf_entry *e = &g_mgr.slots[i];
		if (e->in_use && e->id == id)
			return e;
	}
	return NULL;
}

static int compute_buffer_layout(struct nx2p_gfx_buffer *b)
{
	memset(b->plane_offset, 0, sizeof(b->plane_offset));
	memset(b->plane_stride, 0, sizeof(b->plane_stride));

	if (b->layers != 1U || b->width == 0U || b->height == 0U)
		return -EINVAL;

	if (b->format == NX2P_FMT_BLOB) {
		if (b->height != 1U || (uint64_t)b->width > NX2B_MAX_BLOB)
			return -EINVAL;
		b->stride = b->width;
		b->size = b->width;
		return 0;
	}
	if (b->width > NX2B_MAX_DIM || b->height > NX2B_MAX_DIM)
		return -EINVAL;
	if (b->format == NX2P_FMT_IMPLEMENTATION)
		b->format = NX2P_FMT_RGBA_8888;

	uint32_t st = align_up_u32(b->width, 16U);
	switch (b->format) {
	case NX2P_FMT_RGBA_8888:
	case NX2P_FMT_RGBX_8888:
	case NX2P_FMT_BGRA_8888:
	case NX2P_FMT_RGBA_1010102:
		b->stride = st;
		b->size = (uint64_t)st * 4ULL * b->height;
		return 0;
	case NX2P_FMT_RGB_565:
		b->stride = st;
		b->size = (uint64_t)st * 2ULL * b->height;
		return 0;
	case NX2P_FMT_RGBA_FP16:
		b->stride = st;
		b->size = (uint64_t)st * 8ULL * b->height;
		return 0;
	case NX2P_FMT_R_8:
		b->stride = st;
		b->size = (uint64_t)st * b->height;
		return 0;
	case NX2P_FMT_YCBCR_420_888: {
		uint32_t uvs = align_up_u32(((b->width + 1U) / 2U) * 2U, 16U);
		uint32_t ch = (b->height + 1U) / 2U;
		uint64_t y_bytes = (uint64_t)st * b->height;
		uint64_t uv_bytes = (uint64_t)uvs * ch;
		b->stride = st;
		b->plane_offset[0] = 0U;
		b->plane_stride[0] = st;
		b->plane_offset[1] = (uint32_t)y_bytes;
		b->plane_stride[1] = uvs;
		b->size = y_bytes + uv_bytes;
		return 0;
	}
	case NX2P_FMT_YV12: {
		if ((b->width & 1U) || (b->height & 1U))
			return -EINVAL;
		uint32_t cs = align_up_u32(st / 2U, 16U);
		uint64_t y_bytes = (uint64_t)st * b->height;
		uint64_t c_bytes = (uint64_t)cs * (b->height / 2U);
		b->stride = st;
		b->plane_offset[0] = 0U;
		b->plane_stride[0] = st;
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

static uint64_t estimate_tex_bytes(const struct nx2p_gfx_buffer *b)
{
	unsigned bytes = b->format == NX2P_FMT_RGBA_FP16 ? 8U : b->format == NX2P_FMT_RGB_565 ? 2U : b->format == NX2P_FMT_R_8 ? 1U : 4U;
	return (uint64_t)b->width * (uint64_t)b->height * bytes;
}

static int reserve_tex_locked(struct buf_entry *e, uint64_t *out_added)
{
	*out_added = 0;
	if (e->gl.tex_allocated)
		return 0;
	uint64_t need = estimate_tex_bytes(&e->desc);
	if (g_mgr.cfg.max_tex_bytes > 0 && g_mgr.stats.tex_bytes + need > g_mgr.cfg.max_tex_bytes) {
		NX2_LOGE(GFX, 16412, "buffers: tex memory limit reached (%llu + %llu > %llu) for id=%llu",
			 (unsigned long long)g_mgr.stats.tex_bytes,
			 (unsigned long long)need,
			 (unsigned long long)g_mgr.cfg.max_tex_bytes,
			 (unsigned long long)e->id);
		return -ENOMEM;
	}
	g_mgr.stats.tex_bytes += need;
	if (g_mgr.stats.tex_bytes > g_mgr.stats.tex_bytes_peak)
		g_mgr.stats.tex_bytes_peak = g_mgr.stats.tex_bytes;
	*out_added = need;
	return 0;
}

static void unreserve_tex_locked(uint64_t added)
{
	if (added && g_mgr.stats.tex_bytes >= added)
		g_mgr.stats.tex_bytes -= added;
}

static void finalize_free_locked(struct buf_entry *e)
{
	uint8_t *cpu = e->cpu;
	size_t csz = e->cpu_alloc_bytes;
	struct nx2_gl_buf_res gl_res = e->gl;
	void *sync = e->pending_prod_sync;

	if (g_mgr.stats.cpu_bytes >= csz)
		g_mgr.stats.cpu_bytes -= csz;
	else
		g_mgr.stats.cpu_bytes = 0;
	if (gl_res.tex_allocated) {
		if (g_mgr.stats.tex_bytes >= gl_res.tex_bytes)
			g_mgr.stats.tex_bytes -= gl_res.tex_bytes;
		else
			g_mgr.stats.tex_bytes = 0;
	}
	if (g_mgr.stats.live_count > 0)
		g_mgr.stats.live_count--;
	g_mgr.stats.free_count++;

	memset(e, 0, sizeof(*e));
	nx2b_mutex_unlock(&g_mgr.lock);

	if ((gl_res.tex_allocated || sync) && g_mgr.gl)
		nx2_gl_destroy_buf(g_mgr.gl, &gl_res, sync);
	if (cpu) {
		if (nx2h_pages_limit)
			nx2h_pages_limit((uint64_t)(uintptr_t)cpu, csz, 0);
		memset(cpu, 0xDD, csz);
		free(cpu);
	}

	nx2b_mutex_lock(&g_mgr.lock);
}

static int idle_locked(const struct buf_entry *e)
{
	return e->present_refs == 0 && e->cpu_readers == 0 && !e->cpu_writer &&
	       e->gpu_readers == 0 && !e->gpu_writer && !e->gl_busy;
}

/* Somebody let go of the buffer. If it was freed meanwhile, it ends here: e is void then. */
static void settle_locked(struct buf_entry *e)
{
	if (e->free_pending && idle_locked(e))
		finalize_free_locked(e);
}

/* The buffer once nobody works on its texture and, for writers, nobody shows it any more. */
static struct buf_entry *wait_ready_locked(uint64_t id, int write)
{
	for (;;) {
		struct buf_entry *e = find_active_locked(id);
		if (!e || (!e->gl_busy && !(write && e->present_refs > 0 && !g_mgr.stopping)))
			return e;
		nx2b_cond_wait(&g_mgr.buf_idle_cv, &g_mgr.lock);
	}
}

static void pack_topdown_rgba(const struct buf_entry *e, uint32_t *dst_rgba)
{
	const uint32_t w = e->desc.width;
	const uint32_t h = e->desc.height;
	const uint32_t stride = e->desc.stride;
	const uint32_t *src = (const uint32_t *)(const void *)e->cpu;
	int swap_rb = (e->desc.format == NX2P_FMT_BGRA_8888);
	int force_opaque = (e->desc.format == NX2P_FMT_RGBX_8888);

	for (uint32_t y = 0; y < h; y++) {
		const uint32_t *row = src + (size_t)y * stride;
		uint32_t *out = dst_rgba + (size_t)y * w;
		for (uint32_t x = 0; x < w; x++) {
			uint32_t p = row[x];
			if (swap_rb)
				p = (p & 0xFF00FF00U) | ((p & 0x00FF0000U) >> 16) | ((p & 0x000000FFU) << 16);
			if (force_opaque)
				p |= 0xFF000000U;
			out[x] = p;
		}
	}
}

static void write_ppm_if_configured(const char *dir, uint64_t frame_seq,
				    uint32_t w, uint32_t h, const uint32_t *rgba)
{
	if (!dir || !dir[0] || !rgba)
		return;
	char path[640];
	snprintf(path, sizeof(path), "%s/frame-%06llu.ppm", dir, (unsigned long long)frame_seq);
	FILE *fp = fopen(path, "wb");
	if (!fp)
		return;
	fprintf(fp, "P6\n%u %u\n255\n", w, h);
	uint8_t rowbuf[NX2P_SCR_DEFAULT_W * 3U];
	if (w <= NX2P_SCR_DEFAULT_W) {
		for (uint32_t y = 0; y < h; y++) {
			const uint32_t *src = rgba + (size_t)y * w;
			for (uint32_t x = 0; x < w; x++) {
				uint32_t p = src[x];
				rowbuf[x * 3U + 0U] = (uint8_t)(p & 0xFFU);
				rowbuf[x * 3U + 1U] = (uint8_t)((p >> 8) & 0xFFU);
				rowbuf[x * 3U + 2U] = (uint8_t)((p >> 16) & 0xFFU);
			}
			(void)fwrite(rowbuf, 1, (size_t)w * 3U, fp);
		}
	}
	fclose(fp);
}

/* ---- presenter thread ---- */

static uint64_t pace_target_ns(uint64_t expected_ns)
{
	uint64_t now = nx2b_mono_ns();
	uint64_t target = now;
	if (expected_ns > target) {
		uint64_t max_ahead = now + NX2B_MAX_WAIT_NS;
		uint64_t want = expected_ns < max_ahead ? expected_ns : max_ahead;
		/* On a real hardware VSync window (eglSwapInterval=1), waking too close
		 * to expected_ns lets GPU sync + draw + eglSwapBuffers miss that VSync
		 * by ~1 ms (5 ms caused 1606 late frames in run 0044). Wake 12 ms ahead
		 * so hardware VSync paces a steady 60.0 FPS without double-queuing. */
		if (!g_mgr.pace_60hz && g_mgr.gl_active && !g_mgr.cfg.headless_gl)
			want = want > 12000000ULL ? want - 12000000ULL : now;
		if (want > target)
			target = want;
	}
	if (g_mgr.pace_60hz) {
		uint64_t next_tick = g_mgr.last_present_ns ? (g_mgr.last_present_ns + NX2P_SCR_PERIOD_NS) : now;
		if (next_tick > target)
			target = next_tick;
	}
	return target;
}

#define LIGHT_NS 350000000ULL	/* until the phone's picture has come up out of the dark */
static void enqueue_locked(struct buf_entry *e, uint64_t id, uint64_t expected_ns, uint64_t seq);

static float light_locked(uint64_t now)
{
	if (!g_mgr.opened_ns)
		return 1.0f;
	if (now - g_mgr.opened_ns >= LIGHT_NS) {
		g_mgr.opened_ns = 0;
		return 1.0f;
	}
	const float t = (float)(now - g_mgr.opened_ns) / (float)LIGHT_NS;
	return t * (2.0f - t);
}

static void presenter_main(void *arg)
{
	(void)arg;
	const size_t scr_bytes = (size_t)NX2P_SCR_DEFAULT_W * NX2P_SCR_DEFAULT_H * 4U;
	uint32_t *scratch = (uint32_t *)malloc(scr_bytes);

	nx2b_mutex_lock(&g_mgr.lock);
	for (;;) {
		while (!g_mgr.stopping && g_mgr.q_count == 0)
			nx2b_cond_wait(&g_mgr.present_work_cv, &g_mgr.lock);

		if (g_mgr.q_count == 0 && g_mgr.stopping)
			break;

		struct present_slot slot = g_mgr.queue[g_mgr.q_head];
		struct buf_entry *e = find_any_locked(slot.id);
		if (!e) {
			/* Unreachable because present_refs pins freed entries until shown. */
			g_mgr.q_head = (g_mgr.q_head + 1U) % NX2P_PRESENT_MAX_AHEAD;
			g_mgr.q_count--;
			g_mgr.stats.queue_depth = g_mgr.q_count;
			nx2b_cond_signal(&g_mgr.present_space_cv);
			continue;
		}

		struct nx2p_gfx_buffer desc = e->desc;
		struct nx2_gl_buf_res gl_res = e->gl;
		void *prod_sync = e->pending_prod_sync;
		e->pending_prod_sync = NULL;
		int gpu_valid = (e->state & NX2P_BUF_GPU_VALID) != 0U;
		int cpu_valid = (e->state & NX2P_BUF_CPU_VALID) != 0U;
		uint8_t *cpu_ptr = e->cpu;
		uint64_t target_ns = pace_target_ns(slot.expected_ns);
		char ppm_dir_copy[512];
		snprintf(ppm_dir_copy, sizeof(ppm_dir_copy), "%s", g_mgr.ppm_dir);
		int want_log = g_mgr.cfg.enable_present_log || !g_mgr.gl_active;
		int want_capture = want_log || ppm_dir_copy[0] != '\0' || g_mgr.cfg.capture_presented ||
				   __atomic_exchange_n(&g_mgr.capture_once, 0, __ATOMIC_ACQ_REL);
		nx2_buf_present_cb cb = g_mgr.cfg.on_present;
		void *cb_user = g_mgr.cfg.on_present_user;

		if (!g_mgr.gl_active && scratch && cpu_ptr)
			pack_topdown_rgba(e, scratch);

		float dim = slot.seq ? g_mgr.dim : 1.0f;
		/* Release lock across wait + GL present so queue <= 2 stays non-blocking. */
		nx2b_mutex_unlock(&g_mgr.lock);

		uint64_t now = nx2b_mono_ns();
		if (target_ns > now)
			nx2b_sleep_ns(target_ns - now);

		uint64_t shown_ns = nx2b_mono_ns();
		uint32_t crc = 0;
		int shown = 1;

		if (g_mgr.gl_active && g_mgr.gl) {
			uint64_t added = 0;
			nx2b_mutex_lock(&g_mgr.lock);
			e = find_any_locked(slot.id);
			int res_ok = e ? (reserve_tex_locked(e, &added) == 0) : 0;
			if (slot.seq)
				dim *= light_locked(shown_ns);
			nx2b_mutex_unlock(&g_mgr.lock);
			if (res_ok) {
				nx2_gl_set_dim(g_mgr.gl, dim);
				if (nx2_gl_present_buf(g_mgr.gl, &gl_res, desc.width, desc.height,
						       desc.format, desc.stride,
						       cpu_valid ? cpu_ptr : NULL, gpu_valid,
						       prod_sync, &shown_ns) == 0) {
					nx2b_mutex_lock(&g_mgr.lock);
					e = find_any_locked(slot.id);
					if (e) {
						e->gl = gl_res;
						if (added) {
							e->gl.tex_allocated = 1;
							e->gl.tex_bytes = estimate_tex_bytes(&desc);
						}
					}
					nx2b_mutex_unlock(&g_mgr.lock);
				} else {
					shown = 0;
					nx2b_mutex_lock(&g_mgr.lock);
					unreserve_tex_locked(added);
					nx2b_mutex_unlock(&g_mgr.lock);
				}
			} else {
				shown = 0;
			}
			if (want_capture && scratch) {
				if (nx2_gl_read_screen(g_mgr.gl, desc.width, desc.height, scratch) == 0) {
					if (want_log)
						crc = nx2_buffers_crc32(scratch, scr_bytes);
				} else if (cpu_valid && cpu_ptr && want_log) {
					crc = nx2_buffers_crc32(cpu_ptr, (size_t)desc.size);
				}
			}
		} else if (scratch && want_log) {
			crc = nx2_buffers_crc32(scratch, scr_bytes);
		}

		if (ppm_dir_copy[0] && scratch)
			write_ppm_if_configured(ppm_dir_copy, slot.seq, desc.width, desc.height, scratch);
		if (want_log)
			NX2_LOGI(GFX, 16420, "present seq=%llu id=%llu crc32=%#010x",
				 (unsigned long long)slot.seq, (unsigned long long)slot.id, crc);

		__atomic_store_n(&g_mgr.swap_ns, shown_ns, __ATOMIC_RELAXED);
		/* before the refresh thread wakes up: it asks for this at once */
		if (slot.seq) {
			__atomic_store_n(&g_mgr.shown_ns, shown_ns, __ATOMIC_RELAXED);
			__atomic_store_n(&g_mgr.shown_seq, slot.seq, __ATOMIC_RELEASE);
		}
		nx2b_mutex_lock(&g_mgr.lock);
		g_mgr.last_present_ns = shown_ns;
		g_mgr.shown_id = slot.id;
		if (g_mgr.last_frame_rgba && scratch && want_capture) {
			memcpy(g_mgr.last_frame_rgba, scratch, scr_bytes);
			/* any number that was not there before does for a picture of our own */
			g_mgr.last_captured_seq = slot.seq ? slot.seq : (g_mgr.last_captured_seq | 1ULL << 63) + 1;
			g_mgr.last_captured_crc32 = crc;
		}
		if (slot.seq) {
			g_mgr.last_frame_seq = slot.seq;
			g_mgr.last_frame_crc32 = crc;
			g_mgr.stats.last_frame_seq = slot.seq;
			g_mgr.stats.last_frame_crc32 = crc;
		}
		if (shown)
			g_mgr.stats.presents_shown++;
		else
			g_mgr.stats.presents_dropped++;

		g_mgr.q_head = (g_mgr.q_head + 1U) % NX2P_PRESENT_MAX_AHEAD;
		g_mgr.q_count--;
		g_mgr.stats.queue_depth = g_mgr.q_count;
		nx2b_cond_signal(&g_mgr.present_space_cv);

		e = find_any_locked(slot.id);
		if (e && e->present_refs > 0) {
			e->present_refs--;
			nx2b_cond_broadcast(&g_mgr.buf_idle_cv);
			settle_locked(e);
		}
		/* the phone may be content with its picture, and still it has to get brighter */
		if (slot.seq && g_mgr.opened_ns && !g_mgr.q_count && !g_mgr.stopping && (e = find_active_locked(slot.id)))
			enqueue_locked(e, slot.id, 0, slot.seq);
		nx2b_mutex_unlock(&g_mgr.lock);

		if (cb && shown && slot.seq)
			cb(slot.seq, slot.id, crc, shown_ns, cb_user);
		nx2b_mutex_lock(&g_mgr.lock);
	}
	nx2b_mutex_unlock(&g_mgr.lock);
	free(scratch);
}

/* ---- lifecycle ---- */

static int auto_init_if_needed(void)
{
	if (__atomic_load_n(&g_mgr.initialized, __ATOMIC_ACQUIRE))
		return 0;
	struct nx2_buffers_config def;
	memset(&def, 0, sizeof(def));
	def.pace_60hz = -1;
	def.backend = NX2_BUF_BACKEND_AUTO;
	int rc = nx2_buffers_init(&def);
	if (rc == 0)
		g_mgr.auto_init = 1;
	return rc;
}

int nx2_buffers_init(const struct nx2_buffers_config *cfg)
{
	if (g_mgr.initialized)
		nx2_buffers_fini();

	memset(&g_mgr, 0, sizeof(g_mgr));
	if (cfg)
		g_mgr.cfg = *cfg;
	else
		g_mgr.cfg.pace_60hz = -1;

	g_mgr.cap = g_mgr.cfg.max_buffers ? g_mgr.cfg.max_buffers : NX2B_DEFAULT_SLOTS;
	g_mgr.slots = (struct buf_entry *)calloc(g_mgr.cap, sizeof(*g_mgr.slots));
	if (!g_mgr.slots)
		return -ENOMEM;
	g_mgr.last_frame_bytes = (size_t)NX2P_SCR_DEFAULT_W * NX2P_SCR_DEFAULT_H * 4U;
	g_mgr.last_frame_rgba = (uint8_t *)calloc(1, g_mgr.last_frame_bytes);
	if (!g_mgr.last_frame_rgba) {
		free(g_mgr.slots);
		g_mgr.slots = NULL;
		return -ENOMEM;
	}

	nx2b_mutex_init(&g_mgr.lock);
	nx2b_cond_init(&g_mgr.present_space_cv);
	nx2b_cond_init(&g_mgr.present_work_cv);
	g_mgr.brightness = 1000U;
	g_mgr.dim = 1.0f;
	nx2b_cond_init(&g_mgr.buf_idle_cv);
	nx2b_mutex_init(&g_mgr.vsync_lock);

	g_mgr.next_id = 1ULL;
	if (g_mgr.cfg.ppm_dir && g_mgr.cfg.ppm_dir[0])
		snprintf(g_mgr.ppm_dir, sizeof(g_mgr.ppm_dir), "%s", g_mgr.cfg.ppm_dir);

	if (g_mgr.cfg.pace_60hz >= 0)
		g_mgr.pace_60hz = g_mgr.cfg.pace_60hz;
	else {
#if defined(NX2_SWITCH2) || defined(NX2_SIM)
		g_mgr.pace_60hz = 1;
#else
		g_mgr.pace_60hz = 0;
#endif
	}

	int want_gl = 1;
	if (g_mgr.cfg.backend == NX2_BUF_BACKEND_SIM)
		want_gl = 0;
	else if (g_mgr.cfg.backend == NX2_BUF_BACKEND_GL_CPU_FALLBACK)
		g_mgr.cfg.force_cpu_fallback = 1;

	if (want_gl) {
		g_mgr.gl = nx2_gl_backend_start(&g_mgr.cfg, &g_mgr.has_egl_image,
						&g_mgr.has_khr_fence,
						&g_mgr.using_cpu_fallback);
		if (g_mgr.gl) {
			g_mgr.gl_active = 1;
			g_mgr.shared_contexts = nx2_gl_share_context(g_mgr.gl) != NULL;
			if (g_mgr.shared_contexts) {
				NX2_LOGI(GFX, 16404, "buffers: GL active, no EGLImage, all contexts share their textures");
			} else if (g_mgr.using_cpu_fallback) {
				NX2_LOGI(GFX, 16401, "buffers: GL active with CPU-copy fallback (image_share_ok=0)");
				g_mgr.fallback_logged = 1;
			} else {
				NX2_LOGI(GFX, 16400, "buffers: GL active with EGLImage sharing (khr_fence=%d)",
					 g_mgr.has_khr_fence);
			}
		} else {
			g_mgr.using_cpu_fallback = 1;
			NX2_LOGI(GFX, 16402, "buffers: pure CPU/simulator backend active");
		}
	} else {
		g_mgr.using_cpu_fallback = 1;
		NX2_LOGI(GFX, 16402, "buffers: pure CPU/simulator backend active (requested)");
	}

	/* A window of the console waits for the refresh in eglSwapBuffers().
	 * Waiting here as well would start every picture a moment too late for
	 * the next refresh, and every second one would be lost. */
	if (g_mgr.gl_active && !g_mgr.cfg.headless_gl && g_mgr.cfg.pace_60hz < 0)
		g_mgr.pace_60hz = 0;

	if (nx2b_thread_start(&g_mgr.present_thread, presenter_main, NULL) != 0) {
		if (g_mgr.gl)
			nx2_gl_backend_stop(g_mgr.gl);
		free(g_mgr.last_frame_rgba);
		free(g_mgr.slots);
		nx2b_mutex_destroy(&g_mgr.vsync_lock);
		nx2b_cond_destroy(&g_mgr.buf_idle_cv);
		nx2b_cond_destroy(&g_mgr.present_work_cv);
		nx2b_cond_destroy(&g_mgr.present_space_cv);
		nx2b_mutex_destroy(&g_mgr.lock);
		memset(&g_mgr, 0, sizeof(g_mgr));
		return -ENOMEM;
	}
	g_mgr.present_thread_up = 1;
	__atomic_store_n(&g_mgr.initialized, 1, __ATOMIC_RELEASE);
	return 0;
}

void nx2_buffers_fini(void)
{
	if (!__atomic_load_n(&g_mgr.initialized, __ATOMIC_ACQUIRE))
		return;

	nx2b_mutex_lock(&g_mgr.lock);
	g_mgr.stopping = 1;
	nx2b_cond_broadcast(&g_mgr.present_work_cv);
	nx2b_cond_broadcast(&g_mgr.buf_idle_cv);
	nx2b_cond_broadcast(&g_mgr.present_space_cv);
	nx2b_mutex_unlock(&g_mgr.lock);

	if (g_mgr.present_thread_up) {
		nx2b_thread_join(g_mgr.present_thread);
		g_mgr.present_thread_up = 0;
	}

	nx2b_mutex_lock(&g_mgr.lock);
	if (g_mgr.slots) {
		for (uint32_t i = 0; i < g_mgr.cap; i++) {
			if (g_mgr.slots[i].in_use) {
				NX2_LOGW(GFX, 16415, "buffers: leaking buffer id=%llu at fini",
					 (unsigned long long)g_mgr.slots[i].id);
				finalize_free_locked(&g_mgr.slots[i]);
			}
		}
	}
	struct nx2_buffers_stats st = g_mgr.stats;
	nx2b_mutex_unlock(&g_mgr.lock);

	if (g_mgr.gl) {
		nx2_gl_backend_stop(g_mgr.gl);
		g_mgr.gl = NULL;
	}

	NX2_LOGI(GFX, 16403,
		 "buffers fini: allocs=%llu frees=%llu cpu_peak=%llu B tex_peak=%llu B "
		 "presents=%llu/%llu dropped=%llu uploads=%llu(skip=%llu) downloads=%llu(skip=%llu)",
		 (unsigned long long)st.alloc_count, (unsigned long long)st.free_count,
		 (unsigned long long)st.cpu_bytes_peak, (unsigned long long)st.tex_bytes_peak,
		 (unsigned long long)st.presents_shown, (unsigned long long)st.presents_acked,
		 (unsigned long long)st.presents_dropped,
		 (unsigned long long)st.uploads, (unsigned long long)st.skipped_uploads,
		 (unsigned long long)st.downloads, (unsigned long long)st.skipped_downloads);

	free(g_mgr.last_frame_rgba);
	free(g_mgr.slots);
	nx2b_mutex_destroy(&g_mgr.vsync_lock);
	nx2b_cond_destroy(&g_mgr.buf_idle_cv);
	nx2b_cond_destroy(&g_mgr.present_work_cv);
	nx2b_cond_destroy(&g_mgr.present_space_cv);
	nx2b_mutex_destroy(&g_mgr.lock);
	memset(&g_mgr, 0, sizeof(g_mgr));
}

void nx2_buffers_set_docked(int docked)
{
	if (auto_init_if_needed() != 0)
		return;
	nx2b_mutex_lock(&g_mgr.lock);
	g_mgr.docked = docked ? 1 : 0;
	nx2b_mutex_unlock(&g_mgr.lock);
}

void nx2_buffers_stats(struct nx2_buffers_stats *st)
{
	if (!st)
		return;
	memset(st, 0, sizeof(*st));
	if (!__atomic_load_n(&g_mgr.initialized, __ATOMIC_ACQUIRE))
		return;
	nx2b_mutex_lock(&g_mgr.lock);
	*st = g_mgr.stats;
	st->has_egl_image = g_mgr.has_egl_image;
	st->has_khr_fence = g_mgr.has_khr_fence;
	st->using_shared_contexts = g_mgr.shared_contexts;
	st->using_cpu_fallback = g_mgr.using_cpu_fallback;
	st->gl_active = g_mgr.gl_active;
	st->docked = g_mgr.docked;
	nx2b_mutex_unlock(&g_mgr.lock);
}

int nx2_buffers_read_presented(uint32_t *out_rgba, size_t out_bytes,
			       uint64_t *out_frame, uint32_t *out_crc32)
{
	if (!out_rgba || out_bytes < (size_t)NX2P_SCR_DEFAULT_W * NX2P_SCR_DEFAULT_H * 4U)
		return -EINVAL;
	if (!__atomic_load_n(&g_mgr.initialized, __ATOMIC_ACQUIRE))
		return -ENODEV;
	nx2b_mutex_lock(&g_mgr.lock);
	if (g_mgr.last_captured_seq == 0) {
		nx2b_mutex_unlock(&g_mgr.lock);
		return -EAGAIN;
	}
	memcpy(out_rgba, g_mgr.last_frame_rgba, (size_t)NX2P_SCR_DEFAULT_W * NX2P_SCR_DEFAULT_H * 4U);
	if (out_frame)
		*out_frame = g_mgr.last_captured_seq;
	if (out_crc32)
		*out_crc32 = g_mgr.last_captured_crc32;
	nx2b_mutex_unlock(&g_mgr.lock);
	return 0;
}

void nx2_buffers_capture_next(void)
{
	__atomic_store_n(&g_mgr.capture_once, 1, __ATOMIC_RELEASE);
}

void nx2_buffers_capture_now(void)
{
	nx2_buffers_capture_next();
	if (!__atomic_load_n(&g_mgr.initialized, __ATOMIC_ACQUIRE))
		return;
	nx2b_mutex_lock(&g_mgr.lock);
	g_mgr.last_captured_seq = 0;      /* what was copied before does not count */
	struct buf_entry *e = !g_mgr.q_count && !g_mgr.stopping && g_mgr.last_frame_seq ? find_active_locked(g_mgr.shown_id) : NULL;
	if (e)
		enqueue_locked(e, g_mgr.shown_id, 0, g_mgr.last_frame_seq);
	nx2b_mutex_unlock(&g_mgr.lock);
}

/* ---- public nx2p_gfx_host.h API ---- */

int nx2h_buf_alloc(struct nx2p_gfx_buffer *b)
{
	if (!b)
		return -EINVAL;
	int rc = auto_init_if_needed();
	if (rc < 0)
		return rc;
	rc = compute_buffer_layout(b);
	if (rc < 0) {
		NX2_LOGW(GFX, 16411, "buffers: alloc invalid args %ux%ux%u fmt=%#x",
			 b->width, b->height, b->layers, b->format);
		return rc;
	}

	nx2b_mutex_lock(&g_mgr.lock);
	size_t alloc_sz = align_up_sz((size_t)b->size == 0 ? 4096U : (size_t)b->size, 4096U);
	if (g_mgr.cfg.max_cpu_bytes > 0 &&
	    g_mgr.stats.cpu_bytes + alloc_sz > g_mgr.cfg.max_cpu_bytes) {
		nx2b_mutex_unlock(&g_mgr.lock);
		NX2_LOGE(GFX, 16413, "buffers: cpu memory budget reached (%llu + %zu > %llu)",
			 (unsigned long long)g_mgr.stats.cpu_bytes, alloc_sz,
			 (unsigned long long)g_mgr.cfg.max_cpu_bytes);
		return -ENOMEM;
	}
	uint32_t free_idx = g_mgr.cap;
	for (uint32_t i = 0; i < g_mgr.cap; i++) {
		if (!g_mgr.slots[i].in_use) {
			free_idx = i;
			break;
		}
	}
	if (free_idx == g_mgr.cap) {
		nx2b_mutex_unlock(&g_mgr.lock);
		return -ENOMEM;
	}
	/* Reserve slot immediately before unlocking for allocation so slots stay safe. */
	g_mgr.slots[free_idx].in_use = 1;
	g_mgr.slots[free_idx].free_pending = 1;
	g_mgr.slots[free_idx].id = 0;
	nx2b_mutex_unlock(&g_mgr.lock);

	size_t actual_alloc = 0;
	uint8_t *cpu = (uint8_t *)alloc_zeroed_pages((size_t)b->size, &actual_alloc);
	/* Programs get its address and hand it to system calls, too (a screen
	 * shot is written to a file from there). Whoever has the descriptor may. */
	if (cpu && nx2h_pages_set && nx2h_pages_set((uint64_t)(uintptr_t)cpu, actual_alloc, NX2H_PAGES_R | NX2H_PAGES_W, NX2H_PAGES_ALL)) {
		free(cpu);
		cpu = NULL;
	}

	nx2b_mutex_lock(&g_mgr.lock);
	if (!cpu || (g_mgr.cfg.max_cpu_bytes > 0 &&
		     g_mgr.stats.cpu_bytes + actual_alloc > g_mgr.cfg.max_cpu_bytes)) {
		memset(&g_mgr.slots[free_idx], 0, sizeof(g_mgr.slots[free_idx]));
		nx2b_mutex_unlock(&g_mgr.lock);
		if (cpu && nx2h_pages_limit)
			nx2h_pages_limit((uint64_t)(uintptr_t)cpu, actual_alloc, 0);
		free(cpu);
		NX2_LOGE(GFX, 16413, "buffers: cpu allocation failed/over budget (%zu B)", actual_alloc);
		return -ENOMEM;
	}

	uint64_t id = g_mgr.next_id++;
	struct buf_entry *e = &g_mgr.slots[free_idx];
	memset(e, 0, sizeof(*e));
	e->in_use = 1;
	e->id = id;
	b->id = id;
	b->state = NX2P_BUF_CPU_VALID;
	e->desc = *b;
	e->cpu = cpu;
	e->cpu_alloc_bytes = actual_alloc;
	e->state = NX2P_BUF_CPU_VALID;

	g_mgr.stats.alloc_count++;
	g_mgr.stats.live_count++;
	if (g_mgr.stats.live_count > g_mgr.stats.live_peak)
		g_mgr.stats.live_peak = g_mgr.stats.live_count;
	g_mgr.stats.cpu_bytes += actual_alloc;
	if (g_mgr.stats.cpu_bytes > g_mgr.stats.cpu_bytes_peak)
		g_mgr.stats.cpu_bytes_peak = g_mgr.stats.cpu_bytes;
	nx2b_mutex_unlock(&g_mgr.lock);
	return 0;
}

void nx2h_buf_free(uint64_t id)
{
	if (!__atomic_load_n(&g_mgr.initialized, __ATOMIC_ACQUIRE) || !id)
		return;
	nx2b_mutex_lock(&g_mgr.lock);
	struct buf_entry *e = find_active_locked(id);
	if (!e) {
		record_invalid("free", id, "unknown or already freed buffer");
		nx2b_mutex_unlock(&g_mgr.lock);
		return;
	}
	e->free_pending = 1;
	settle_locked(e);
	nx2b_mutex_unlock(&g_mgr.lock);
}

int nx2h_buf_access(uint64_t id, int begin, uint32_t mode, uint64_t *address)
{
	if (!__atomic_load_n(&g_mgr.initialized, __ATOMIC_ACQUIRE))
		return -ENODEV;
	if ((begin != 0 && begin != 1) ||
	    mode == 0 || (mode & ~(NX2P_ACCESS_READ | NX2P_ACCESS_WRITE)) != 0 ||
	    (begin == 1 && !address)) {
		nx2b_mutex_lock(&g_mgr.lock);
		record_invalid("access", id, "invalid begin/mode/address argument");
		nx2b_mutex_unlock(&g_mgr.lock);
		return -EINVAL;
	}

	int is_write = (mode & NX2P_ACCESS_WRITE) != 0;
	int is_read = (mode & NX2P_ACCESS_READ) != 0;

	nx2b_mutex_lock(&g_mgr.lock);
	/* what was begun is ended, also when the last descriptor is closed meanwhile */
	struct buf_entry *e = begin ? wait_ready_locked(id, is_write) : find_any_locked(id);
	if (!e) {
		nx2b_mutex_unlock(&g_mgr.lock);
		return -ENOENT;
	}

	if (begin == 1) {
		/* Several accesses of the CPU at once are allowed, also for writing:
		 * programs lock a buffer again without unlocking it, and what they see
		 * then is their own business (AHardwareBuffer_lock). */
		if (e->gpu_writer || (is_write && e->gpu_readers > 0)) {
			record_invalid("access(begin)", id, "conflicting CPU/GPU lock active");
			nx2b_mutex_unlock(&g_mgr.lock);
			return -EBUSY;
		}
		if (is_read && !(e->state & NX2P_BUF_CPU_VALID)) {
			if (!(e->state & NX2P_BUF_GPU_VALID)) {
				record_invalid("access(begin,READ)", id, "neither CPU nor GPU valid");
				nx2b_mutex_unlock(&g_mgr.lock);
				return -EINVAL;
			}
			struct nx2p_gfx_buffer desc = e->desc;
			struct nx2_gl_buf_res gl_res = e->gl;
			void *sync = e->pending_prod_sync;
			uint8_t *cpu = e->cpu;
			e->pending_prod_sync = NULL;
			/* Pin against concurrent begin/free while downloading. */
			e->gl_busy = 1;
			if (is_write)
				e->cpu_writer++;
			else
				e->cpu_readers++;

			int rc = 0;
			if (g_mgr.gl_active && g_mgr.gl && gl_res.tex_allocated) {
				nx2b_mutex_unlock(&g_mgr.lock);
				rc = nx2_gl_download_buf(g_mgr.gl, &gl_res, desc.width, desc.height,
							 desc.format, desc.stride, cpu, sync);
				nx2b_mutex_lock(&g_mgr.lock);
			}
			e = find_any_locked(id);
			if (e) {
				e->gl_busy = 0;
				nx2b_cond_broadcast(&g_mgr.buf_idle_cv);
			}
			if (!e || rc != 0) {
				if (e) {
					if (is_write)
						e->cpu_writer--;
					else
						e->cpu_readers--;
					settle_locked(e);
				}
				nx2b_mutex_unlock(&g_mgr.lock);
				return rc != 0 ? rc : -ENOENT;
			}
			e->state |= NX2P_BUF_CPU_VALID;
			g_mgr.stats.downloads++;
		} else {
			if (is_read)
				g_mgr.stats.skipped_downloads++;
			if (is_write) {
				e->cpu_writer++;
				e->cpu_write_mode = mode;
			} else {
				e->cpu_readers++;
			}
		}
		if (is_write)
			e->cpu_write_mode = mode;
		*address = (uint64_t)(uintptr_t)e->cpu;
		nx2b_mutex_unlock(&g_mgr.lock);
		return 0;
	}

	/* begin == 0 */
	if (is_write) {
		if (!e->cpu_writer) {
			record_invalid("access(end,WRITE)", id, "no active CPU write lock");
			nx2b_mutex_unlock(&g_mgr.lock);
			return -EINVAL;
		}
		if (!--e->cpu_writer)
			e->cpu_write_mode = 0;
		e->state = NX2P_BUF_CPU_VALID;
		settle_locked(e);
	} else {
		if (e->cpu_readers <= 0) {
			record_invalid("access(end,READ)", id,
				       e->cpu_writer ? "mode mismatch (locked WRITE)" : "no active CPU read lock");
			nx2b_mutex_unlock(&g_mgr.lock);
			return -EINVAL;
		}
		e->cpu_readers--;
		settle_locked(e);
	}
	nx2b_mutex_unlock(&g_mgr.lock);
	return 0;
}

uint32_t nx2h_buf_state(uint64_t id)
{
	if (!__atomic_load_n(&g_mgr.initialized, __ATOMIC_ACQUIRE) || !id)
		return 0U;
	nx2b_mutex_lock(&g_mgr.lock);
	struct buf_entry *e = find_active_locked(id);
	uint32_t st = e ? e->state : 0U;
	nx2b_mutex_unlock(&g_mgr.lock);
	return st;
}

/* The buffer's texture, and on top of it the image where the host has images. */
static int on_gpu(uint64_t id, int want_image, struct nx2_gl_buf_res *out)
{
	nx2b_mutex_lock(&g_mgr.lock);
	struct buf_entry *e = wait_ready_locked(id, 0);
	if (!e) {
		nx2b_mutex_unlock(&g_mgr.lock);
		return -ENOENT;
	}
	if (e->desc.format == NX2P_FMT_BLOB) {
		record_invalid("buf_image", id, "BLOB format cannot back EGLImage");
		nx2b_mutex_unlock(&g_mgr.lock);
		return -EINVAL;
	}
	if (want_image ? e->gl.egl_image != NULL : e->gl.tex != 0) {
		*out = e->gl;
		nx2b_mutex_unlock(&g_mgr.lock);
		return 0;
	}
	uint64_t added = 0;
	int rc = reserve_tex_locked(e, &added);
	if (rc != 0) {
		nx2b_mutex_unlock(&g_mgr.lock);
		return rc;
	}
	struct nx2p_gfx_buffer desc = e->desc;
	struct nx2_gl_buf_res gl_res = e->gl;
	const uint8_t *cpu = e->cpu;
	int filled = !gl_res.tex && (e->state & NX2P_BUF_CPU_VALID) != 0U;
	e->gl_busy = 1;
	nx2b_mutex_unlock(&g_mgr.lock);

	rc = nx2_gl_ensure_image(g_mgr.gl, &gl_res, desc.width, desc.height,
				 desc.format, desc.stride, cpu, filled,
				 g_mgr.cfg.max_tex_bytes, NULL, want_image, NULL);

	nx2b_mutex_lock(&g_mgr.lock);
	e = find_any_locked(id);	/* gl_busy keeps it */
	e->gl_busy = 0;
	nx2b_cond_broadcast(&g_mgr.buf_idle_cv);
	e->gl = gl_res;		/* also after an error: the texture may exist without its image */
	if (added && gl_res.tex) {
		e->gl.tex_allocated = 1;
		e->gl.tex_bytes = added;
	} else {
		unreserve_tex_locked(added);
	}
	if (filled && gl_res.tex)
		e->state |= NX2P_BUF_GPU_VALID;
	*out = e->gl;
	settle_locked(e);
	nx2b_mutex_unlock(&g_mgr.lock);
	return rc;
}

void *nx2h_buf_image(uint64_t id)
{
	if (!__atomic_load_n(&g_mgr.initialized, __ATOMIC_ACQUIRE) || !id)
		return NULL;
	if (!g_mgr.gl_active || !g_mgr.has_egl_image || g_mgr.using_cpu_fallback) {
		if (!__atomic_exchange_n(&g_mgr.fallback_logged, 1, __ATOMIC_RELAXED))
			NX2_LOGI(GFX, 16414, "buffers: nx2h_buf_image returning NULL (cpu fallback)");
		return NULL;
	}
	struct nx2_gl_buf_res r;
	return on_gpu(id, 1, &r) == 0 ? r.egl_image : NULL;
}

void *nx2h_buf_share_context(void)
{
	return __atomic_load_n(&g_mgr.initialized, __ATOMIC_ACQUIRE) ? nx2_gl_share_context(g_mgr.gl) : NULL;
}

uint32_t nx2h_buf_texture(uint64_t id)
{
	struct nx2_gl_buf_res r;
	if (!id || !nx2h_buf_share_context())
		return 0;
	return on_gpu(id, 0, &r) == 0 ? r.tex : 0;
}

int nx2h_buf_gpu_begin(uint64_t id, int write)
{
	if (!__atomic_load_n(&g_mgr.initialized, __ATOMIC_ACQUIRE))
		return -ENODEV;
	int wr = write ? 1 : 0;

	nx2b_mutex_lock(&g_mgr.lock);
	struct buf_entry *e = wait_ready_locked(id, wr);
	if (!e) {
		nx2b_mutex_unlock(&g_mgr.lock);
		return -ENOENT;
	}
	if (e->desc.format == NX2P_FMT_BLOB) {
		record_invalid("gpu_begin", id, "BLOB format cannot enter GPU access");
		nx2b_mutex_unlock(&g_mgr.lock);
		return -EINVAL;
	}
	if (e->cpu_writer || e->gpu_writer || (wr && (e->cpu_readers > 0 || e->gpu_readers > 0))) {
		record_invalid("gpu_begin", id, "conflicting CPU/GPU lock active");
		nx2b_mutex_unlock(&g_mgr.lock);
		return -EBUSY;
	}

	int need_upload = !(e->state & NX2P_BUF_GPU_VALID);
	if (g_mgr.gl_active && g_mgr.gl) {
		uint64_t added = 0;
		if (reserve_tex_locked(e, &added) != 0) {
			nx2b_mutex_unlock(&g_mgr.lock);
			return -ENOMEM;
		}
		if (need_upload || !e->gl.tex_allocated) {
			struct nx2p_gfx_buffer desc = e->desc;
			struct nx2_gl_buf_res gl_res = e->gl;
			const uint8_t *cpu = e->cpu;
			void *sync = e->pending_prod_sync;
			e->pending_prod_sync = NULL;
			/* Pin GPU lock while uploading so competing callers get -EBUSY. */
			e->gl_busy = 1;
			if (wr)
				e->gpu_writer = 1;
			else
				e->gpu_readers++;
			nx2b_mutex_unlock(&g_mgr.lock);

			int rc = nx2_gl_upload_buf(g_mgr.gl, &gl_res, desc.width, desc.height,
						   desc.format, desc.stride, cpu,
						   g_mgr.cfg.max_tex_bytes, NULL, sync);

			nx2b_mutex_lock(&g_mgr.lock);
			e = find_any_locked(id);
			if (e) {
				e->gl_busy = 0;
				nx2b_cond_broadcast(&g_mgr.buf_idle_cv);
			}
			if (!e || rc != 0) {
				unreserve_tex_locked(added);
				if (e) {
					if (wr)
						e->gpu_writer = 0;
					else
						e->gpu_readers--;
					settle_locked(e);
				}
				nx2b_mutex_unlock(&g_mgr.lock);
				return rc != 0 ? rc : -ENOENT;
			}
			e->gl = gl_res;
			if (added) {
				e->gl.tex_allocated = 1;
				e->gl.tex_bytes = estimate_tex_bytes(&desc);
			}
			if (need_upload)
				g_mgr.stats.uploads++;
			else
				g_mgr.stats.skipped_uploads++;
			e->state |= NX2P_BUF_GPU_VALID;
			nx2b_mutex_unlock(&g_mgr.lock);
			return 0;
		}
		unreserve_tex_locked(added);
	}

	if (need_upload)
		g_mgr.stats.uploads++;
	else
		g_mgr.stats.skipped_uploads++;
	e->state |= NX2P_BUF_GPU_VALID;
	void *wait_sync = NULL;
	if (!wr && g_mgr.gl_active && g_mgr.gl && e->pending_prod_sync) {
		wait_sync = e->pending_prod_sync;
		e->pending_prod_sync = NULL;
	}
	if (wr)
		e->gpu_writer = 1;
	else
		e->gpu_readers++;
	nx2b_mutex_unlock(&g_mgr.lock);
	if (wait_sync && nx2_gl_wait_caller_fence(g_mgr.gl, wait_sync) != 0) {
		/* Caller has no current GL context; restore the fence if still newest. */
		nx2b_mutex_lock(&g_mgr.lock);
		e = find_any_locked(id);
		if (e && !e->pending_prod_sync) {
			e->pending_prod_sync = wait_sync;
			wait_sync = NULL;
		}
		nx2b_mutex_unlock(&g_mgr.lock);
		nx2_gl_drop_fence(g_mgr.gl, wait_sync);
	}
	return 0;
}

int nx2h_buf_gpu_end(uint64_t id, int write)
{
	if (!__atomic_load_n(&g_mgr.initialized, __ATOMIC_ACQUIRE))
		return -ENODEV;
	int wr = write ? 1 : 0;

	void *prod_sync = NULL;
	if (wr && g_mgr.gl_active && g_mgr.gl)
		prod_sync = nx2_gl_capture_caller_fence(g_mgr.gl);

	nx2b_mutex_lock(&g_mgr.lock);
	struct buf_entry *e = find_any_locked(id);
	if (!e || e->desc.format == NX2P_FMT_BLOB) {
		if (e)
			record_invalid("gpu_end", id, "BLOB format cannot enter GPU access");
		nx2b_mutex_unlock(&g_mgr.lock);
		nx2_gl_drop_fence(g_mgr.gl, prod_sync);
		return e ? -EINVAL : -ENOENT;
	}
	if (wr) {
		if (!e->gpu_writer) {
			record_invalid("gpu_end(WRITE)", id, "no active GPU write lock");
			nx2b_mutex_unlock(&g_mgr.lock);
			nx2_gl_drop_fence(g_mgr.gl, prod_sync);
			return -EINVAL;
		}
		e->gpu_writer = 0;
		e->state = NX2P_BUF_GPU_VALID;
		if (prod_sync) {	/* drawn twice before anybody looked: the later fence covers both */
			void *old = e->pending_prod_sync;
			e->pending_prod_sync = prod_sync;
			prod_sync = old;
		}
	} else {
		if (e->gpu_readers <= 0) {
			record_invalid("gpu_end(READ)", id,
				       e->gpu_writer ? "mode mismatch (locked WRITE)" : "no active GPU read lock");
			nx2b_mutex_unlock(&g_mgr.lock);
			return -EINVAL;
		}
		e->gpu_readers--;
	}
	settle_locked(e);
	nx2b_mutex_unlock(&g_mgr.lock);
	nx2_gl_drop_fence(g_mgr.gl, prod_sync);
	return 0;
}

int nx2h_scr_info(struct nx2p_gfx_display *d)
{
	if (!d)
		return -EINVAL;
	int rc = auto_init_if_needed();
	if (rc < 0)
		return rc;
	memset(d, 0, sizeof(*d));
	nx2b_mutex_lock(&g_mgr.lock);
	d->width = NX2P_SCR_DEFAULT_W;
	d->height = NX2P_SCR_DEFAULT_H;
	d->refresh_mhz = NX2P_SCR_REFRESH_MHZ;
	d->dpi = NX2P_SCR_DPI;
	d->docked = (uint32_t)g_mgr.docked;
	nx2b_mutex_unlock(&g_mgr.lock);
#ifdef NX2_SWITCH2
	if (appletGetOperationMode() == AppletOperationMode_Console)
		d->docked = 1U;
#endif
	return 0;
}

static void enqueue_locked(struct buf_entry *e, uint64_t id, uint64_t expected_ns, uint64_t seq)
{
	e->present_refs++;
	g_mgr.queue[g_mgr.q_tail] = (struct present_slot){
		.id = id,
		.expected_ns = expected_ns,
		.seq = seq,
	};
	g_mgr.q_tail = (g_mgr.q_tail + 1U) % NX2P_PRESENT_MAX_AHEAD;
	g_mgr.q_count++;
	g_mgr.stats.queue_depth = g_mgr.q_count;
	if (g_mgr.q_count > g_mgr.stats.queue_depth_max)
		g_mgr.stats.queue_depth_max = g_mgr.q_count;
	nx2b_cond_signal(&g_mgr.present_work_cv);
}

/* The picture is dimmed when it is drawn: that also works on a television, and
 * it leaves the console's own setting alone. The phone sends no new picture
 * for it, so what is on the screen is drawn once more. */
int nx2h_scr_brightness(uint32_t permille)
{
	if (permille > 1000U)
		return -EINVAL;
	int rc = auto_init_if_needed();
	if (rc < 0)
		return rc;

	nx2b_mutex_lock(&g_mgr.lock);
	if (permille != g_mgr.brightness) {
		g_mgr.brightness = permille;
		g_mgr.dim = powf((float)permille / 1000.0f, 1.0f / 2.2f);   /* light to colour value */
		struct buf_entry *e = g_mgr.q_count == 0 && !g_mgr.stopping && g_mgr.shown_id ? find_active_locked(g_mgr.shown_id) : NULL;
		if (e && !g_mgr.curtain)
			enqueue_locked(e, g_mgr.shown_id, 0, g_mgr.stats.presents_acked);
	}
	nx2b_mutex_unlock(&g_mgr.lock);
	return 0;
}

static int present(uint64_t id, uint64_t expected_ns, uint64_t *frame, int own)
{
	int rc = auto_init_if_needed();
	if (rc < 0)
		return rc;

	nx2b_mutex_lock(&g_mgr.lock);
	struct buf_entry *e = find_active_locked(id);
	if (!e) {
		nx2b_mutex_unlock(&g_mgr.lock);
		return -ENOENT;
	}
	if (e->desc.format == NX2P_FMT_BLOB) {
		record_invalid("gpu_begin", id, "BLOB format cannot enter GPU access");
		nx2b_mutex_unlock(&g_mgr.lock);
		return -EINVAL;
	}
	if (e->desc.width != NX2P_SCR_DEFAULT_W || e->desc.height != NX2P_SCR_DEFAULT_H ||
	    (e->desc.format != NX2P_FMT_RGBA_8888 && e->desc.format != NX2P_FMT_RGBX_8888 &&
	     e->desc.format != NX2P_FMT_BGRA_8888)) {
		record_invalid("scr_present", id, "invalid present dimensions or format");
		nx2b_mutex_unlock(&g_mgr.lock);
		return -EINVAL;
	}

	if (g_mgr.curtain && !own) {
		const uint64_t seq = ++g_mgr.stats.presents_acked;
		g_mgr.stats.presents_hidden++;
		g_mgr.behind_id = id;
		__atomic_store_n(&g_mgr.shown_ns, nx2b_mono_ns(), __ATOMIC_RELAXED);
		__atomic_store_n(&g_mgr.shown_seq, seq, __ATOMIC_RELEASE);
		if (frame)
			*frame = seq;
		nx2b_mutex_unlock(&g_mgr.lock);
		return 0;
	}

	while (g_mgr.q_count >= NX2P_PRESENT_MAX_AHEAD && !g_mgr.stopping)
		nx2b_cond_wait(&g_mgr.present_space_cv, &g_mgr.lock);

	if (g_mgr.stopping) {
		nx2b_mutex_unlock(&g_mgr.lock);
		return -ENODEV;
	}
	e = find_active_locked(id);
	if (!e) {
		nx2b_mutex_unlock(&g_mgr.lock);
		return -ENOENT;
	}

	uint64_t seq = own ? 0 : ++g_mgr.stats.presents_acked;
	enqueue_locked(e, id, expected_ns, seq);
	if (frame)
		*frame = seq;
	nx2b_mutex_unlock(&g_mgr.lock);
	return 0;
}

int nx2h_scr_present(uint64_t id, uint64_t expected_ns, uint64_t *frame) { return present(id, expected_ns, frame, 0); }
int nx2_buffers_show_own(uint64_t id, uint64_t expected_ns) { return present(id, expected_ns, NULL, 1); }

void nx2_buffers_curtain(int closed)
{
	if (auto_init_if_needed() < 0)
		return;
	nx2b_mutex_lock(&g_mgr.lock);
	if (g_mgr.curtain && !closed) {
		struct buf_entry *e = g_mgr.behind_id ? find_active_locked(g_mgr.behind_id) : NULL;
		g_mgr.opened_ns = nx2b_mono_ns();
		while (e && g_mgr.q_count >= NX2P_PRESENT_MAX_AHEAD && !g_mgr.stopping) {
			nx2b_cond_wait(&g_mgr.present_space_cv, &g_mgr.lock);
			e = find_active_locked(g_mgr.behind_id);
		}
		if (e && !g_mgr.stopping)
			enqueue_locked(e, g_mgr.behind_id, 0, g_mgr.stats.presents_acked);
		g_mgr.behind_id = 0;
	}
	g_mgr.curtain = closed;
	nx2b_mutex_unlock(&g_mgr.lock);
}

int nx2h_scr_vsync(uint64_t *ns, uint64_t *count)
{
	int rc = auto_init_if_needed();
	if (rc < 0)
		return rc;

	/* A grid that nothing moves. It once began anew with every picture: the
	 * phone system then got 89 refreshes a second at changing distances and
	 * showed 47 pictures instead of 60 (WP46). Whoever comes late gets the
	 * next refresh, and the number says how many there were in between. */
	nx2b_mutex_lock(&g_mgr.vsync_lock);
	uint64_t now = nx2b_mono_ns();
	if (g_mgr.vsync_anchor_ns == 0)
		g_mgr.vsync_anchor_ns = now;
	uint64_t tick_count = (now - g_mgr.vsync_anchor_ns) / NX2P_SCR_PERIOD_NS + 1;
	uint64_t tick_ns = g_mgr.vsync_anchor_ns + tick_count * NX2P_SCR_PERIOD_NS;
	/* Gently phase-lock SurfaceFlinger's VSync grid to actual eglSwapBuffers
	 * completions on hardware VSync windows so 59.94/60 Hz clocks never beat. */
	if (!g_mgr.pace_60hz && g_mgr.gl_active && !g_mgr.cfg.headless_gl) {
		const uint64_t hw = __atomic_load_n(&g_mgr.swap_ns, __ATOMIC_RELAXED);
		if (hw && now >= hw && now - hw < 4 * NX2P_SCR_PERIOD_NS) {
			const int64_t rem = (int64_t)((hw - g_mgr.vsync_anchor_ns) % NX2P_SCR_PERIOD_NS);
			const int64_t err = rem > (int64_t)(NX2P_SCR_PERIOD_NS / 2)
					  ? rem - (int64_t)NX2P_SCR_PERIOD_NS : rem;
			if (err > 200000 || err < -200000) {
				int64_t step = err / 4;
				if (step > 500000) step = 500000;
				if (step < -500000) step = -500000;
				g_mgr.vsync_anchor_ns = (uint64_t)((int64_t)g_mgr.vsync_anchor_ns + step);
				tick_ns = g_mgr.vsync_anchor_ns + tick_count * NX2P_SCR_PERIOD_NS;
				if (tick_ns <= now) {
					tick_count = (now - g_mgr.vsync_anchor_ns) / NX2P_SCR_PERIOD_NS + 1;
					tick_ns = g_mgr.vsync_anchor_ns + tick_count * NX2P_SCR_PERIOD_NS;
				}
			}
		}
	}
	nx2b_mutex_unlock(&g_mgr.vsync_lock);
	for (; now < tick_ns; now = nx2b_mono_ns())
		nx2b_sleep_ns(tick_ns - now);

	nx2b_mutex_lock(&g_mgr.lock);
	g_mgr.stats.vsync_ticks++;
	nx2b_mutex_unlock(&g_mgr.lock);

	if (ns)
		*ns = tick_ns;
	if (count)
		*count = tick_count;
	return 0;
}
