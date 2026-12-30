/* SPDX-License-Identifier: GPL-2.0-or-later
 * The functions of mock_host_gfx.h on top of the buffers the console uses
 * (gfx/buffers.c with gfx/buffers_gl.c), so that the driver is tested with
 * its real partner.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * NX2_TEST_SHARED=1 makes the host as poor as the console is: no EGLImage and
 * no EGL fences (the functions exist and fail), contexts share their textures.
 */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../gfx/buffers.h"
#include "mock_host_gfx.h"

#define FD_BASE 100000
#define FDS 1024

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct { uint64_t id; struct nx2p_gfx_buffer info; } fds[FDS];
static struct { uint64_t id; struct mock_buf_stats s; } counts[4096];
static EGLDisplay dpy = EGL_NO_DISPLAY;
static int shared, dpy_refs;

static struct mock_buf_stats *count_of_locked(uint64_t id)
{
	return &counts[id % 4096].s;
}

static void *acquire(int *maj, int *min)
{
	pthread_mutex_lock(&lock);
	EGLint a = 1, i = 5;
	if (dpy == EGL_NO_DISPLAY) {
		EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
		if (d != EGL_NO_DISPLAY && eglInitialize(d, &a, &i))
			dpy = d;
	}
	dpy_refs += dpy != EGL_NO_DISPLAY;
	if (maj) *maj = a;
	if (min) *min = i;
	void *r = dpy;
	pthread_mutex_unlock(&lock);
	return r;
}

static void release(void)
{
	pthread_mutex_lock(&lock);
	dpy_refs -= dpy_refs > 0;
	pthread_mutex_unlock(&lock);
}

/* the console's list of extensions, as far as it matters here */
static const char *poor_query(EGLDisplay d, EGLint what)
{
	static char list[4096];
	static const char *const without[] = { "_image", "_sync", "EGL_KHR_image" };
	const char *all = eglQueryString(d, what);
	if (what != EGL_EXTENSIONS || !all)
		return all;
	char *copy = strdup(all), *save = NULL;
	assert(copy);
	pthread_mutex_lock(&lock);
	list[0] = 0;
	for (char *w = strtok_r(copy, " ", &save); w; w = strtok_r(NULL, " ", &save)) {
		int skip = 0;
		for (size_t i = 0; i < sizeof(without) / sizeof(*without); i++)
			skip |= strstr(w, without[i]) != NULL;
		if (!skip && strlen(list) + strlen(w) + 2 < sizeof(list)) {
			strcat(list, w);
			strcat(list, " ");
		}
	}
	pthread_mutex_unlock(&lock);
	free(copy);
	return list;
}

static EGLSync no_sync(EGLDisplay d, EGLenum t, const EGLAttrib *a)
{
	(void)d; (void)t; (void)a;
	return EGL_NO_SYNC;
}

static EGLImage no_image(EGLDisplay d, EGLContext c, EGLenum t, EGLClientBuffer b, const EGLint *a)
{
	(void)d; (void)c; (void)t; (void)b; (void)a;
	return EGL_NO_IMAGE;
}

static void *symbol(const char *name)
{
	if (!name || !*name)
		return NULL;
	if (!strcmp(name, "nx2gpu_egl_acquire"))
		return (void *)acquire;
	if (!strcmp(name, "nx2gpu_egl_release"))
		return (void *)release;
	if (shared) {
		if (!strcmp(name, "eglQueryString"))
			return (void *)poor_query;
		if (!strcmp(name, "eglCreateSync") || !strcmp(name, "eglCreateSyncKHR"))
			return (void *)no_sync;
		if (!strcmp(name, "eglCreateImageKHR"))
			return (void *)no_image;
		if (strstr(name, "EGLImageTarget"))
			return NULL;
	}
#define SYM(fn) if (!strcmp(name, #fn)) return (void *)(uintptr_t)fn
	SYM(eglGetError); SYM(eglQueryString); SYM(eglGetConfigs); SYM(eglChooseConfig);
	SYM(eglGetConfigAttrib); SYM(eglBindAPI); SYM(eglQueryAPI); SYM(eglCreateContext);
	SYM(eglDestroyContext); SYM(eglMakeCurrent); SYM(eglCreatePbufferSurface);
	SYM(eglDestroySurface); SYM(eglQueryContext); SYM(eglWaitGL); SYM(eglWaitNative);
	SYM(eglWaitClient); SYM(eglReleaseThread); SYM(eglCreateSync); SYM(eglDestroySync);
	SYM(eglClientWaitSync); SYM(eglWaitSync); SYM(eglGetSyncAttrib);
#undef SYM
	return (void *)(uintptr_t)eglGetProcAddress(name);
}

static void *image(uint64_t id)
{
	pthread_mutex_lock(&lock);
	count_of_locked(id)->image_calls++;
	pthread_mutex_unlock(&lock);
	return nx2h_buf_image(id);
}

static unsigned texture(uint64_t id)
{
	pthread_mutex_lock(&lock);
	count_of_locked(id)->image_calls++;
	pthread_mutex_unlock(&lock);
	return nx2h_buf_texture(id);
}

static int gpu(uint64_t id, int write, int begin)
{
	int r = begin ? nx2h_buf_gpu_begin(id, write) : nx2h_buf_gpu_end(id, write);
	if (r)
		fprintf(stderr, "gpu_%s(%llu, %d) = %d\n", begin ? "begin" : "end", (unsigned long long)id, write, r);
	assert(!r);	/* the driver never begins twice and never ends what it did not begin */
	pthread_mutex_lock(&lock);
	struct mock_buf_stats *s = count_of_locked(id);
	(*(begin ? write ? &s->gpu_begin_writes : &s->gpu_begin_reads : write ? &s->gpu_end_writes : &s->gpu_end_reads))++;
	pthread_mutex_unlock(&lock);
	return r;
}
static int gpu_begin(uint64_t id, int write) { return gpu(id, write, 1); }
static int gpu_end(uint64_t id, int write) { return gpu(id, write, 0); }

static int fd_new_locked(const struct nx2p_gfx_buffer *b)
{
	for (int i = 0; i < FDS; i++)
		if (!fds[i].id) {
			fds[i].id = b->id;
			fds[i].info = *b;
			return FD_BASE + i;
		}
	return -1;
}

static int info_fd(int fd, struct nx2p_gfx_buffer *out)
{
	int r = -1;
	pthread_mutex_lock(&lock);
	if (out && fd >= FD_BASE && fd < FD_BASE + FDS && fds[fd - FD_BASE].id) {
		*out = fds[fd - FD_BASE].info;
		out->state = nx2h_buf_state(out->id);
		r = 0;
	}
	pthread_mutex_unlock(&lock);
	return r;
}

static int dup_fd(int fd)
{
	int r = -1;
	pthread_mutex_lock(&lock);
	if (fd >= FD_BASE && fd < FD_BASE + FDS && fds[fd - FD_BASE].id)
		r = fd_new_locked(&fds[fd - FD_BASE].info);
	pthread_mutex_unlock(&lock);
	return r;
}

void mock_buf_close_fd(int fd)
{
	uint64_t id = 0;
	if (fd < FD_BASE || fd >= FD_BASE + FDS)
		return;
	pthread_mutex_lock(&lock);
	id = fds[fd - FD_BASE].id;
	fds[fd - FD_BASE].id = 0;
	for (int i = 0; i < FDS; i++)
		if (fds[i].id == id)
			id = 0;
	pthread_mutex_unlock(&lock);
	if (id)
		nx2h_buf_free(id);
}

static const struct nx2_host_ops ops = {
	.get_sym = symbol,
	.buf_image = image,
	.buf_share_context = nx2h_buf_share_context,
	.buf_texture = texture,
	.buf_gpu_begin = gpu_begin,
	.buf_gpu_end = gpu_end,
	.buf_info_fd = info_fd,
	.buf_dup_fd = dup_fd,
	.buf_close_fd = mock_buf_close_fd,
};

const struct nx2_host_ops *mock_host_ops(void) { return &ops; }

int mock_host_init(void)
{
	struct nx2_buffers_config cfg = { .headless_gl = 1 };
	struct nx2_buffers_stats st;
	shared = getenv("NX2_TEST_SHARED") != NULL;
	cfg.backend = shared ? NX2_BUF_BACKEND_GL_SHARED : NX2_BUF_BACKEND_GL_EGLIMAGE;
	if (nx2_buffers_init(&cfg) || !acquire(NULL, NULL))
		return -1;
	nx2_buffers_stats(&st);
	printf("real buffers: images %d, shared contexts %d\n", st.has_egl_image, st.using_shared_contexts);
	assert(st.gl_active && !st.using_cpu_fallback && st.using_shared_contexts == shared);
	nx2_gles_set_host_ops(&ops);
	return 0;
}

void mock_host_fini(void)
{
	struct nx2_buffers_stats st;
	nx2_egl_test_reset();
	nx2_gles_test_reset();
	nx2_buffers_stats(&st);
	assert(st.live_count == 0 && st.tex_bytes == 0 && st.cpu_bytes == 0 && st.invalid_transitions == 0);
	eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	nx2_buffers_fini();
	eglTerminate(dpy);
	eglReleaseThread();
	dpy = EGL_NO_DISPLAY;
}

int mock_buf_alloc(uint32_t w, uint32_t h, uint32_t format, uint64_t *out_id)
{
	struct nx2p_gfx_buffer b = { .width = w, .height = h, .layers = 1, .format = format ? format : NX2P_FMT_RGBA_8888 };
	if (!w || !h || nx2h_buf_alloc(&b))
		return -1;
	pthread_mutex_lock(&lock);
	memset(count_of_locked(b.id), 0, sizeof(struct mock_buf_stats));
	int fd = fd_new_locked(&b);
	pthread_mutex_unlock(&lock);
	if (out_id)
		*out_id = b.id;
	return fd;
}

int mock_buf_live_fds(void)
{
	int n = 0;
	pthread_mutex_lock(&lock);
	for (int i = 0; i < FDS; i++)
		n += fds[i].id != 0;
	pthread_mutex_unlock(&lock);
	return n;
}

int mock_buf_live_count(void)
{
	struct nx2_buffers_stats st;
	nx2_buffers_stats(&st);
	return (int)st.live_count;
}

static int find_info(uint64_t id, struct nx2p_gfx_buffer *b)
{
	int r = -1;
	pthread_mutex_lock(&lock);
	for (int i = 0; i < FDS && r; i++)
		if (fds[i].id == id) {
			*b = fds[i].info;
			r = 0;
		}
	pthread_mutex_unlock(&lock);
	return r;
}

/* rows with the buffer's own distance, the first one on top */
static int copy(uint64_t id, uint32_t *px, uint32_t w, uint32_t h, int write)
{
	struct nx2p_gfx_buffer b;
	uint64_t at = 0;
	uint32_t mode = write ? NX2P_ACCESS_WRITE : NX2P_ACCESS_READ;
	if (find_info(id, &b) || b.width != w || b.height != h || nx2h_buf_access(id, 1, mode, &at))
		return -1;
	for (uint32_t y = 0; y < h; y++) {
		uint32_t *row = (uint32_t *)(uintptr_t)at + (size_t)y * b.stride;
		memcpy(write ? row : px + (size_t)y * w, write ? px + (size_t)y * w : row, (size_t)w * 4);
	}
	return nx2h_buf_access(id, 0, mode, NULL);
}

int mock_buf_write_cpu(uint64_t id, const uint32_t *px, uint32_t w, uint32_t h)
{
	return copy(id, (uint32_t *)(uintptr_t)px, w, h, 1);
}

int mock_buf_read_pixels(uint64_t id, uint32_t *px, uint32_t w, uint32_t h)
{
	return copy(id, px, w, h, 0);
}

int mock_buf_get_stats(uint64_t id, struct mock_buf_stats *out)
{
	pthread_mutex_lock(&lock);
	*out = *count_of_locked(id);
	pthread_mutex_unlock(&lock);
	out->state = nx2h_buf_state(id);
	return 0;
}
