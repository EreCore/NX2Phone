/* SPDX-License-Identifier: GPL-2.0-or-later
 * Platform primitives and shared internal structures for gfx/buffers*.c.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_GFX_BUFFERS_OS_H
#define NX2_GFX_BUFFERS_OS_H

#include <stdint.h>
#include <stdlib.h>

#ifdef NX2_SWITCH2
#include <switch.h>
#include "../host/include/nx2host.h"
#include "../host/include/nx2gpu.h"
#else
#include <pthread.h>
#include <time.h>
#endif

#include "buffers.h"

#ifdef NX2_SWITCH2
typedef Mutex nx2b_mutex_t;
typedef CondVar nx2b_cond_t;
typedef nx2h_thread_t nx2b_thread_t;

static inline void nx2b_mutex_init(nx2b_mutex_t *m) { mutexInit(m); }
static inline void nx2b_mutex_destroy(nx2b_mutex_t *m) { (void)m; }
static inline void nx2b_mutex_lock(nx2b_mutex_t *m) { mutexLock(m); }
static inline void nx2b_mutex_unlock(nx2b_mutex_t *m) { mutexUnlock(m); }
static inline void nx2b_cond_init(nx2b_cond_t *c) { condvarInit(c); }
static inline void nx2b_cond_destroy(nx2b_cond_t *c) { (void)c; }
static inline void nx2b_cond_wait(nx2b_cond_t *c, nx2b_mutex_t *m) { condvarWait(c, m); }
static inline int nx2b_cond_timedwait(nx2b_cond_t *c, nx2b_mutex_t *m, uint64_t timeout_ns)
{
	return condvarWaitTimeout(c, m, timeout_ns) == 0 ? 0 : -1;
}
static inline void nx2b_cond_signal(nx2b_cond_t *c) { condvarWakeOne(c); }
static inline void nx2b_cond_broadcast(nx2b_cond_t *c) { condvarWakeAll(c); }
static inline uint64_t nx2b_mono_ns(void) { return nx2h_monotonic_ns(); }
static inline void nx2b_sleep_ns(uint64_t ns) { nx2h_sleep_ns(ns); }
static inline int nx2b_thread_start(nx2b_thread_t *t, void (*fn)(void *), void *arg)
{
	return nx2h_thread_create(t, fn, arg, NULL, 512U * 1024U, -1);
}
static inline void nx2b_thread_join(nx2b_thread_t t) { (void)nx2h_thread_join(t); }
#else
typedef pthread_mutex_t nx2b_mutex_t;
typedef pthread_cond_t nx2b_cond_t;
typedef pthread_t nx2b_thread_t;

struct nx2b_tramp {
	void (*fn)(void *);
	void *arg;
};

static inline void nx2b_mutex_init(nx2b_mutex_t *m) { pthread_mutex_init(m, NULL); }
static inline void nx2b_mutex_destroy(nx2b_mutex_t *m) { pthread_mutex_destroy(m); }
static inline void nx2b_mutex_lock(nx2b_mutex_t *m) { pthread_mutex_lock(m); }
static inline void nx2b_mutex_unlock(nx2b_mutex_t *m) { pthread_mutex_unlock(m); }
static inline void nx2b_cond_init(nx2b_cond_t *c) { pthread_cond_init(c, NULL); }
static inline void nx2b_cond_destroy(nx2b_cond_t *c) { pthread_cond_destroy(c); }
static inline void nx2b_cond_wait(nx2b_cond_t *c, nx2b_mutex_t *m) { pthread_cond_wait(c, m); }
static inline int nx2b_cond_timedwait(nx2b_cond_t *c, nx2b_mutex_t *m, uint64_t timeout_ns)
{
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	uint64_t add_s = timeout_ns / 1000000000ULL;
	uint64_t add_ns = timeout_ns % 1000000000ULL;
	ts.tv_sec += (time_t)add_s;
	ts.tv_nsec += (long)add_ns;
	if (ts.tv_nsec >= 1000000000L) {
		ts.tv_sec += 1;
		ts.tv_nsec -= 1000000000L;
	}
	return pthread_cond_timedwait(c, m, &ts) == 0 ? 0 : -1;
}
static inline void nx2b_cond_signal(nx2b_cond_t *c) { pthread_cond_signal(c); }
static inline void nx2b_cond_broadcast(nx2b_cond_t *c) { pthread_cond_broadcast(c); }
static inline uint64_t nx2b_mono_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}
static inline void nx2b_sleep_ns(uint64_t ns)
{
	struct timespec ts = { (time_t)(ns / 1000000000ULL), (long)(ns % 1000000000ULL) };
	while (nanosleep(&ts, &ts) < 0) {
		/* retry on EINTR */
	}
}
static inline void *nx2b_pthread_entry(void *raw)
{
	struct nx2b_tramp *tr = (struct nx2b_tramp *)raw;
	void (*fn)(void *) = tr->fn;
	void *arg = tr->arg;
	free(tr);
	fn(arg);
	return NULL;
}
static inline int nx2b_thread_start(nx2b_thread_t *t, void (*fn)(void *), void *arg)
{
	struct nx2b_tramp *tr = (struct nx2b_tramp *)malloc(sizeof(*tr));
	if (!tr)
		return -1;
	tr->fn = fn;
	tr->arg = arg;
	if (pthread_create(t, NULL, nx2b_pthread_entry, tr) != 0) {
		free(tr);
		return -1;
	}
	return 0;
}
static inline void nx2b_thread_join(nx2b_thread_t t) { pthread_join(t, NULL); }
#endif

/* GL service backend hooks (implemented cleanly in gfx/buffers_gl.c). */
enum nx2_gl_op_kind {
	NX2_GL_OP_NONE = 0,
	NX2_GL_OP_ENSURE_IMAGE,
	NX2_GL_OP_UPLOAD,
	NX2_GL_OP_DOWNLOAD,
	NX2_GL_OP_PRESENT,
	NX2_GL_OP_READ_SCREEN,
	NX2_GL_OP_DESTROY_BUF,
	NX2_GL_OP_QUIT,
};

struct nx2_gl_buf_res {
	uint32_t tex;
	uint32_t fbo;
	void *egl_image;
	uint64_t tex_bytes;
	int tex_allocated;
};

struct nx2_gl_backend;

struct nx2_gl_backend *nx2_gl_backend_start(const struct nx2_buffers_config *cfg,
					    int *out_has_egl_image,
					    int *out_has_khr_fence,
					    int *out_using_fallback);
void nx2_gl_backend_stop(struct nx2_gl_backend *gl);

int nx2_gl_ensure_image(struct nx2_gl_backend *gl, struct nx2_gl_buf_res *res,
			uint32_t w, uint32_t h, uint32_t fmt, uint32_t stride,
			const void *cpu_pixels, int cpu_valid,
			uint64_t max_tex_bytes, uint64_t *cur_tex_bytes,
			int create_egl_image, void **out_image);

int nx2_gl_upload_buf(struct nx2_gl_backend *gl, struct nx2_gl_buf_res *res,
		      uint32_t w, uint32_t h, uint32_t fmt, uint32_t stride,
		      const void *cpu_pixels, uint64_t max_tex_bytes,
		      uint64_t *cur_tex_bytes, void *wait_sync);

int nx2_gl_download_buf(struct nx2_gl_backend *gl, struct nx2_gl_buf_res *res,
			uint32_t w, uint32_t h, uint32_t fmt, uint32_t stride,
			void *cpu_pixels, void *wait_sync);

/* the next pictures are drawn with their colours times dim */
void nx2_gl_set_dim(struct nx2_gl_backend *gl, float dim);
int nx2_gl_present_buf(struct nx2_gl_backend *gl, struct nx2_gl_buf_res *res,
		       uint32_t w, uint32_t h, uint32_t fmt, uint32_t stride,
		       const void *cpu_pixels, int gpu_valid, void *wait_sync,
		       uint64_t *out_present_ns);

int nx2_gl_read_screen(struct nx2_gl_backend *gl, uint32_t w, uint32_t h, void *out_rgba);

void nx2_gl_destroy_buf(struct nx2_gl_backend *gl, struct nx2_gl_buf_res *res,
			void *sync);

/* A fence behind everything the calling thread's context has drawn; wait waits
 * on it in the caller's current context and deletes it; drop deletes one that
 * nobody will wait for any more. */
void *nx2_gl_capture_caller_fence(struct nx2_gl_backend *gl);
int nx2_gl_wait_caller_fence(struct nx2_gl_backend *gl, void *sync);
void nx2_gl_drop_fence(struct nx2_gl_backend *gl, void *sync);
/* The context to share with, NULL if images or copies are used. */
void *nx2_gl_share_context(struct nx2_gl_backend *gl);

#endif
