/* SPDX-License-Identifier: GPL-2.0-or-later
 * PC Mesa surfaceless host replacement providing real EGLImage-backed /dev/nx2gfx buffers for tests.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mock_host_gfx.h"

#define MAX_MOCK_BUFS	256
#define MAX_MOCK_FDS	512
#define MOCK_FD_BASE	10000

struct mock_buf {
	int used;
	uint64_t id;
	uint32_t width;
	uint32_t height;
	uint32_t format;
	uint32_t state;
	int fd_refs;
	uint32_t *cpu_pixels;
	EGLImageKHR egl_img;
	struct mock_buf_stats stats;
};

static pthread_mutex_t m_lock = PTHREAD_MUTEX_INITIALIZER;
static EGLDisplay m_dpy = EGL_NO_DISPLAY;
static int m_dpy_maj = 1, m_dpy_min = 5;
static int m_dpy_refs;
static uint64_t m_next_id = 1;
static struct mock_buf m_bufs[MAX_MOCK_BUFS];
static int m_fds[MAX_MOCK_FDS]; /* stores buf slot index + 1, or 0 if closed */

static PFNEGLCREATEIMAGEKHRPROC p_eglCreateImageKHR;
static PFNEGLDESTROYIMAGEKHRPROC p_eglDestroyImageKHR;
static PFNGLEGLIMAGETARGETTEXTURE2DOESPROC p_glEGLImageTargetTexture2DOES;

static struct mock_buf *find_buf_locked(uint64_t id)
{
	for (int i = 0; i < MAX_MOCK_BUFS; i++) {
		if (m_bufs[i].used && m_bufs[i].id == id)
			return &m_bufs[i];
	}
	return NULL;
}

static void free_buf_locked(struct mock_buf *b)
{
	if (!b || !b->used)
		return;
	if (b->egl_img != EGL_NO_IMAGE_KHR && p_eglDestroyImageKHR && m_dpy != EGL_NO_DISPLAY) {
		p_eglDestroyImageKHR(m_dpy, b->egl_img);
		b->egl_img = EGL_NO_IMAGE_KHR;
	}
	free(b->cpu_pixels);
	memset(b, 0, sizeof(*b));
}

static void *mock_egl_acquire(int *out_maj, int *out_min)
{
	pthread_mutex_lock(&m_lock);
	if (m_dpy == EGL_NO_DISPLAY) {
		EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
		if (d == EGL_NO_DISPLAY || !eglInitialize(d, &m_dpy_maj, &m_dpy_min)) {
			pthread_mutex_unlock(&m_lock);
			return NULL;
		}
		m_dpy = d;
		p_eglCreateImageKHR = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
		p_eglDestroyImageKHR = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
		p_glEGLImageTargetTexture2DOES =
			(PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
	}
	m_dpy_refs++;
	if (out_maj) *out_maj = m_dpy_maj;
	if (out_min) *out_min = m_dpy_min;
	EGLDisplay ret = m_dpy;
	pthread_mutex_unlock(&m_lock);
	return (void *)ret;
}

static void mock_egl_release(void)
{
	pthread_mutex_lock(&m_lock);
	if (m_dpy_refs > 0)
		m_dpy_refs--;
	pthread_mutex_unlock(&m_lock);
}

static void *mock_get_sym(const char *name)
{
	if (!name || !*name)
		return NULL;
	if (!strcmp(name, "nx2gpu_egl_acquire"))
		return (void *)mock_egl_acquire;
	if (!strcmp(name, "nx2gpu_egl_release"))
		return (void *)mock_egl_release;
#define M_SYM(fn) if (!strcmp(name, #fn)) return (void *)(uintptr_t)fn
	M_SYM(eglGetError);
	M_SYM(eglQueryString);
	M_SYM(eglGetConfigs);
	M_SYM(eglChooseConfig);
	M_SYM(eglGetConfigAttrib);
	M_SYM(eglBindAPI);
	M_SYM(eglQueryAPI);
	M_SYM(eglCreateContext);
	M_SYM(eglDestroyContext);
	M_SYM(eglMakeCurrent);
	M_SYM(eglCreatePbufferSurface);
	M_SYM(eglDestroySurface);
	M_SYM(eglQueryContext);
	M_SYM(eglWaitGL);
	M_SYM(eglWaitNative);
	M_SYM(eglWaitClient);
	M_SYM(eglReleaseThread);
	M_SYM(eglCreateSync);
	M_SYM(eglDestroySync);
	M_SYM(eglClientWaitSync);
	M_SYM(eglWaitSync);
	M_SYM(eglGetSyncAttrib);
#undef M_SYM
	return (void *)(uintptr_t)eglGetProcAddress(name);
}

/* Create real Mesa EGLImageKHR backed by a GL_TEXTURE_2D, then delete the temporary GL
 * texture name so the underlying pipe_resource survives across contexts and threads. */
static int ensure_egl_image_locked(struct mock_buf *b)
{
	if (b->egl_img != EGL_NO_IMAGE_KHR)
		return 0;
	EGLContext cur_ctx = eglGetCurrentContext();
	if (cur_ctx == EGL_NO_CONTEXT || m_dpy == EGL_NO_DISPLAY || !p_eglCreateImageKHR)
		return -1;

	GLint prev_tex = 0, prev_unpack_align = 4, prev_unpack_row = 0, prev_unpack_pbo = 0;
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
	glGetIntegerv(GL_UNPACK_ALIGNMENT, &prev_unpack_align);
	glGetIntegerv(GL_UNPACK_ROW_LENGTH, &prev_unpack_row);
	glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &prev_unpack_pbo);

	glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);

	GLuint tex = 0;
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)b->width, (GLsizei)b->height, 0,
		     GL_RGBA, GL_UNSIGNED_BYTE, (b->state & NX2P_BUF_CPU_VALID) ? b->cpu_pixels : NULL);

	EGLImageKHR img = p_eglCreateImageKHR(m_dpy, cur_ctx, EGL_GL_TEXTURE_2D_KHR,
					      (EGLClientBuffer)(uintptr_t)tex, NULL);
	glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
	glDeleteTextures(1, &tex);
	glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)prev_unpack_pbo);
	glPixelStorei(GL_UNPACK_ALIGNMENT, prev_unpack_align);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, prev_unpack_row);
	(void)glGetError();

	if (img == EGL_NO_IMAGE_KHR)
		return -1;
	b->egl_img = img;
	if (b->state & NX2P_BUF_CPU_VALID)
		b->state |= NX2P_BUF_GPU_VALID;
	return 0;
}

static void upload_cpu_to_image_locked(struct mock_buf *b)
{
	if (!p_glEGLImageTargetTexture2DOES || b->egl_img == EGL_NO_IMAGE_KHR || !b->cpu_pixels)
		return;
	if (eglGetCurrentContext() == EGL_NO_CONTEXT)
		return;
	GLint prev_tex = 0, prev_unpack_align = 4, prev_unpack_row = 0, prev_unpack_pbo = 0;
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
	glGetIntegerv(GL_UNPACK_ALIGNMENT, &prev_unpack_align);
	glGetIntegerv(GL_UNPACK_ROW_LENGTH, &prev_unpack_row);
	glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &prev_unpack_pbo);

	glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);

	GLuint tex = 0;
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	p_glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, b->egl_img);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei)b->width, (GLsizei)b->height,
			GL_RGBA, GL_UNSIGNED_BYTE, b->cpu_pixels);
	glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
	glDeleteTextures(1, &tex);
	glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)prev_unpack_pbo);
	glPixelStorei(GL_UNPACK_ALIGNMENT, prev_unpack_align);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, prev_unpack_row);
	(void)glGetError();
}

static void *mock_buf_image_cb(uint64_t id)
{
	pthread_mutex_lock(&m_lock);
	struct mock_buf *b = find_buf_locked(id);
	if (!b || ensure_egl_image_locked(b) != 0) {
		pthread_mutex_unlock(&m_lock);
		return NULL;
	}
	b->stats.image_calls++;
	void *ret = (void *)b->egl_img;
	pthread_mutex_unlock(&m_lock);
	return ret;
}

static int mock_buf_gpu_begin_cb(uint64_t id, int write)
{
	pthread_mutex_lock(&m_lock);
	struct mock_buf *b = find_buf_locked(id);
	if (!b) {
		pthread_mutex_unlock(&m_lock);
		return -1;
	}
	if (ensure_egl_image_locked(b) != 0) {
		pthread_mutex_unlock(&m_lock);
		return -1;
	}
	if ((b->state & NX2P_BUF_CPU_VALID) && !(b->state & NX2P_BUF_GPU_VALID)) {
		upload_cpu_to_image_locked(b);
		b->state |= NX2P_BUF_GPU_VALID;
	}
	if (write)
		b->stats.gpu_begin_writes++;
	else
		b->stats.gpu_begin_reads++;
	b->stats.state = b->state;
	pthread_mutex_unlock(&m_lock);
	return 0;
}

static int mock_buf_gpu_end_cb(uint64_t id, int write)
{
	pthread_mutex_lock(&m_lock);
	struct mock_buf *b = find_buf_locked(id);
	if (!b) {
		pthread_mutex_unlock(&m_lock);
		return -1;
	}
	if (write) {
		b->state = NX2P_BUF_GPU_VALID;
		b->stats.gpu_end_writes++;
	} else {
		b->stats.gpu_end_reads++;
	}
	b->stats.state = b->state;
	pthread_mutex_unlock(&m_lock);
	return 0;
}

static int mock_buf_info_fd_cb(int fd, struct nx2p_gfx_buffer *out)
{
	if (!out || fd < MOCK_FD_BASE || fd >= MOCK_FD_BASE + MAX_MOCK_FDS)
		return -1;
	pthread_mutex_lock(&m_lock);
	int slot = m_fds[fd - MOCK_FD_BASE] - 1;
	if (slot < 0 || slot >= MAX_MOCK_BUFS || !m_bufs[slot].used) {
		pthread_mutex_unlock(&m_lock);
		return -1;
	}
	struct mock_buf *b = &m_bufs[slot];
	memset(out, 0, sizeof(*out));
	out->width = b->width;
	out->height = b->height;
	out->layers = 1;
	out->format = b->format;
	out->stride = b->width;
	out->size = (uint64_t)b->width * b->height * 4;
	out->id = b->id;
	out->state = b->state;
	pthread_mutex_unlock(&m_lock);
	return 0;
}

static int mock_buf_dup_fd_cb(int fd)
{
	if (fd < MOCK_FD_BASE || fd >= MOCK_FD_BASE + MAX_MOCK_FDS)
		return -1;
	pthread_mutex_lock(&m_lock);
	int slot = m_fds[fd - MOCK_FD_BASE] - 1;
	if (slot < 0 || slot >= MAX_MOCK_BUFS || !m_bufs[slot].used) {
		pthread_mutex_unlock(&m_lock);
		return -1;
	}
	for (int i = 0; i < MAX_MOCK_FDS; i++) {
		if (m_fds[i] == 0) {
			m_fds[i] = slot + 1;
			m_bufs[slot].fd_refs++;
			pthread_mutex_unlock(&m_lock);
			return MOCK_FD_BASE + i;
		}
	}
	pthread_mutex_unlock(&m_lock);
	return -1;
}

void mock_buf_close_fd(int fd)
{
	if (fd < MOCK_FD_BASE || fd >= MOCK_FD_BASE + MAX_MOCK_FDS)
		return;
	pthread_mutex_lock(&m_lock);
	int slot = m_fds[fd - MOCK_FD_BASE] - 1;
	if (slot >= 0 && slot < MAX_MOCK_BUFS && m_bufs[slot].used) {
		m_fds[fd - MOCK_FD_BASE] = 0;
		if (--m_bufs[slot].fd_refs <= 0)
			free_buf_locked(&m_bufs[slot]);
	}
	pthread_mutex_unlock(&m_lock);
}

static const struct nx2_host_ops g_ops = {
	.get_sym = mock_get_sym,
	.buf_image = mock_buf_image_cb,
	.buf_gpu_begin = mock_buf_gpu_begin_cb,
	.buf_gpu_end = mock_buf_gpu_end_cb,
	.buf_info_fd = mock_buf_info_fd_cb,
	.buf_dup_fd = mock_buf_dup_fd_cb,
	.buf_close_fd = mock_buf_close_fd,
};

const struct nx2_host_ops *mock_host_ops(void)
{
	return &g_ops;
}

int mock_host_init(void)
{
	if (!mock_egl_acquire(NULL, NULL))
		return -1;
	nx2_gles_set_host_ops(&g_ops);
	return 0;
}

void mock_host_fini(void)
{
	nx2_egl_test_reset();
	nx2_gles_test_reset();
	pthread_mutex_lock(&m_lock);
	for (int i = 0; i < MAX_MOCK_BUFS; i++)
		free_buf_locked(&m_bufs[i]);
	memset(m_fds, 0, sizeof(m_fds));
	if (m_dpy != EGL_NO_DISPLAY) {
		eglMakeCurrent(m_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		eglTerminate(m_dpy);
		eglReleaseThread();
		m_dpy = EGL_NO_DISPLAY;
		m_dpy_refs = 0;
	}
	pthread_mutex_unlock(&m_lock);
}

int mock_buf_alloc(uint32_t w, uint32_t h, uint32_t format, uint64_t *out_id)
{
	if (!w || !h)
		return -1;
	pthread_mutex_lock(&m_lock);
	int slot = -1;
	for (int i = 0; i < MAX_MOCK_BUFS; i++) {
		if (!m_bufs[i].used) {
			slot = i;
			break;
		}
	}
	int fd_idx = -1;
	for (int i = 0; i < MAX_MOCK_FDS; i++) {
		if (m_fds[i] == 0) {
			fd_idx = i;
			break;
		}
	}
	if (slot < 0 || fd_idx < 0) {
		pthread_mutex_unlock(&m_lock);
		return -1;
	}
	uint32_t *px = calloc((size_t)w * h, sizeof(uint32_t));
	if (!px) {
		pthread_mutex_unlock(&m_lock);
		return -1;
	}
	struct mock_buf *b = &m_bufs[slot];
	memset(b, 0, sizeof(*b));
	b->used = 1;
	b->id = m_next_id++;
	b->width = w;
	b->height = h;
	b->format = format ? format : NX2P_FMT_RGBA_8888;
	b->state = NX2P_BUF_CPU_VALID;
	b->fd_refs = 1;
	b->cpu_pixels = px;
	b->egl_img = EGL_NO_IMAGE_KHR;
	m_fds[fd_idx] = slot + 1;
	if (out_id)
		*out_id = b->id;
	pthread_mutex_unlock(&m_lock);
	return MOCK_FD_BASE + fd_idx;
}

int mock_buf_live_fds(void)
{
	int n = 0;
	pthread_mutex_lock(&m_lock);
	for (int i = 0; i < MAX_MOCK_FDS; i++)
		if (m_fds[i] != 0)
			n++;
	pthread_mutex_unlock(&m_lock);
	return n;
}

int mock_buf_live_count(void)
{
	int n = 0;
	pthread_mutex_lock(&m_lock);
	for (int i = 0; i < MAX_MOCK_BUFS; i++)
		if (m_bufs[i].used)
			n++;
	pthread_mutex_unlock(&m_lock);
	return n;
}

int mock_buf_write_cpu(uint64_t id, const uint32_t *rgba_top_down, uint32_t w, uint32_t h)
{
	pthread_mutex_lock(&m_lock);
	struct mock_buf *b = find_buf_locked(id);
	if (!b || b->width != w || b->height != h || !b->cpu_pixels) {
		pthread_mutex_unlock(&m_lock);
		return -1;
	}
	memcpy(b->cpu_pixels, rgba_top_down, (size_t)w * h * 4);
	b->state = NX2P_BUF_CPU_VALID;
	pthread_mutex_unlock(&m_lock);
	return 0;
}

int mock_buf_read_pixels(uint64_t id, uint32_t *out_rgba_top_down, uint32_t w, uint32_t h)
{
	pthread_mutex_lock(&m_lock);
	struct mock_buf *b = find_buf_locked(id);
	if (!b || b->width != w || b->height != h) {
		pthread_mutex_unlock(&m_lock);
		return -1;
	}
	if ((b->state & NX2P_BUF_CPU_VALID) && !(b->state & NX2P_BUF_GPU_VALID)) {
		memcpy(out_rgba_top_down, b->cpu_pixels, (size_t)w * h * 4);
		pthread_mutex_unlock(&m_lock);
		return 0;
	}
	EGLImageKHR img = b->egl_img;
	EGLDisplay dpy = m_dpy;
	pthread_mutex_unlock(&m_lock);

	if (img == EGL_NO_IMAGE_KHR || !p_glEGLImageTargetTexture2DOES)
		return -1;

	/* If no host GL context is current on this thread, spin up a tiny temporary one. */
	EGLContext prev_ctx = eglGetCurrentContext();
	EGLSurface prev_draw = eglGetCurrentSurface(EGL_DRAW);
	EGLSurface prev_read = eglGetCurrentSurface(EGL_READ);
	EGLContext tmp_ctx = EGL_NO_CONTEXT;
	if (prev_ctx == EGL_NO_CONTEXT) {
		static const EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
		eglBindAPI(EGL_OPENGL_ES_API);
		tmp_ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ca);
		if (tmp_ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, tmp_ctx)) {
			if (tmp_ctx != EGL_NO_CONTEXT)
				eglDestroyContext(dpy, tmp_ctx);
			return -1;
		}
	}

	GLint prev_rfb = 0, prev_dfb = 0, prev_tex = 0, prev_pbo = 0, prev_align = 4, prev_row = 0;
	glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev_rfb);
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prev_dfb);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
	glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &prev_pbo);
	glGetIntegerv(GL_PACK_ALIGNMENT, &prev_align);
	glGetIntegerv(GL_PACK_ROW_LENGTH, &prev_row);

	GLuint tex = 0, fbo = 0;
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	p_glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, img);
	glGenFramebuffers(1, &fbo);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
	glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
	glReadBuffer(GL_COLOR_ATTACHMENT0);
	glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	glPixelStorei(GL_PACK_ROW_LENGTH, 0);
	/* Texel row 0 of a /dev/nx2gfx texture IS the top row of the image. */
	glReadPixels(0, 0, (GLsizei)w, (GLsizei)h, GL_RGBA, GL_UNSIGNED_BYTE, out_rgba_top_down);
	GLenum err = glGetError();

	glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prev_rfb);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)prev_dfb);
	glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
	glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)prev_pbo);
	glPixelStorei(GL_PACK_ALIGNMENT, prev_align);
	glPixelStorei(GL_PACK_ROW_LENGTH, prev_row);
	glDeleteFramebuffers(1, &fbo);
	glDeleteTextures(1, &tex);

	if (tmp_ctx != EGL_NO_CONTEXT) {
		eglMakeCurrent(dpy, prev_draw, prev_read, prev_ctx);
		eglDestroyContext(dpy, tmp_ctx);
	}
	return err == GL_NO_ERROR ? 0 : -1;
}

int mock_buf_get_stats(uint64_t id, struct mock_buf_stats *out)
{
	pthread_mutex_lock(&m_lock);
	struct mock_buf *b = find_buf_locked(id);
	if (!b || !out) {
		pthread_mutex_unlock(&m_lock);
		return -1;
	}
	*out = b->stats;
	pthread_mutex_unlock(&m_lock);
	return 0;
}
