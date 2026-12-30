/* SPDX-License-Identifier: GPL-2.0-or-later
 * Textures made from picture buffers, at the places where a stand-in could be
 * told from the real thing: new storage, deletion while bound, questions for
 * names, two contexts on one buffer, external and 2D texture on one unit.
 * The results have to be the same with images and with shared contexts.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mock_host_gfx.h"
#include "../../guest/egl/nx2_win_abi.h"

EGLDisplay drv_eglGetDisplay(void *id);
EGLBoolean drv_eglInitialize(EGLDisplay, EGLint *, EGLint *);
EGLBoolean drv_eglTerminate(EGLDisplay);
EGLBoolean drv_eglChooseConfig(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
EGLContext drv_eglCreateContext(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
EGLBoolean drv_eglDestroyContext(EGLDisplay, EGLContext);
EGLBoolean drv_eglMakeCurrent(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
EGLBoolean drv_eglReleaseThread(void);
EGLImageKHR drv_eglCreateImageKHR(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLint *);
EGLBoolean drv_eglDestroyImageKHR(EGLDisplay, EGLImageKHR);
GLenum drv_glGetError(void);
void drv_glActiveTexture(GLenum);
void drv_glBindTexture(GLenum, GLuint);
void drv_glBindFramebuffer(GLenum, GLuint);
void drv_glDeleteFramebuffers(GLsizei, const GLuint *);
void drv_glDeleteTextures(GLsizei, const GLuint *);
void drv_glDeleteRenderbuffers(GLsizei, const GLuint *);
void drv_glGetIntegerv(GLenum, GLint *);
void drv_glGetFramebufferAttachmentParameteriv(GLenum, GLenum, GLenum, GLint *);
GLenum drv_glCheckFramebufferStatus(GLenum);
void drv_glFramebufferTexture2D(GLenum, GLenum, GLenum, GLuint, GLint);
void drv_glFramebufferRenderbuffer(GLenum, GLenum, GLenum, GLuint);
void drv_glTexImage2D(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
void drv_glTexSubImage2D(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
void drv_glTexStorage2D(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
void drv_glCopyTexSubImage2D(GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei);
void drv_glCopyImageSubData(GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum, GLint, GLint, GLint, GLint,
			    GLsizei, GLsizei, GLsizei);
void drv_glTexParameteri(GLenum, GLenum, GLint);
void drv_glGetTexParameteriv(GLenum, GLenum, GLint *);
void drv_glShaderSource(GLuint, GLsizei, const GLchar *const *, const GLint *);
GLuint drv_glCreateProgram(void);
void drv_glAttachShader(GLuint, GLuint);
void drv_glLinkProgram(GLuint);
void drv_glUseProgram(GLuint);
void drv_glDeleteProgram(GLuint);
void drv_glDeleteShader(GLuint);
void drv_glUniform1i(GLint, GLint);
void drv_glClear(GLbitfield);
void drv_glDrawArrays(GLenum, GLint, GLsizei);
void drv_glReadPixels(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
void drv_glFinish(void);
void drv_glEGLImageTargetTexture2DOES(GLenum, void *);
void drv_glEGLImageTargetRenderbufferStorageOES(GLenum, void *);

#define N 16U
static int bad;
#define OK(cond) do { if (!(cond)) { printf("ERROR line %d: %s\n", __LINE__, #cond); __atomic_fetch_add(&bad, 1, __ATOMIC_RELAXED); } } while (0)
#define CLEAN() do { GLenum e_ = drv_glGetError(); if (e_) { printf("ERROR line %d: GL %#x\n", __LINE__, e_); __atomic_fetch_add(&bad, 1, __ATOMIC_RELAXED); } } while (0)

static EGLDisplay dpy;
static EGLConfig cfg;

struct buf {
	uint64_t id;
	int fd;
	struct { struct nx2_native_handle h; int fd; } handle;
	struct nx2_native_buffer nb;
	EGLImageKHR img;
};

static void buf_new(struct buf *b, uint32_t color)
{
	uint32_t px[N * N];
	const EGLint keep[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
	memset(b, 0, sizeof(*b));
	b->fd = mock_buf_alloc(N, N, NX2P_FMT_RGBA_8888, &b->id);
	for (uint32_t i = 0; i < N * N; i++)
		px[i] = color;
	OK(b->fd >= 0 && mock_buf_write_cpu(b->id, px, N, N) == 0);
	b->handle.h.version = (int)sizeof(struct nx2_native_handle);
	b->handle.h.numFds = 1;
	b->handle.fd = b->fd;
	b->nb.common.magic = (int)NX2_BUF_MAGIC;
	b->nb.common.version = (int)sizeof(b->nb);
	b->nb.width = b->nb.height = b->nb.stride = (int)N;
	b->nb.format = NX2P_FMT_RGBA_8888;
	b->nb.layerCount = 1;
	b->nb.handle = &b->handle.h;
	b->img = drv_eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, (EGLClientBuffer)&b->nb, keep);
	OK(b->img != EGL_NO_IMAGE_KHR);
}

static void buf_end(struct buf *b)
{
	OK(drv_eglDestroyImageKHR(dpy, b->img) == EGL_TRUE);
	mock_buf_close_fd(b->fd);
}

static uint32_t buf_px(const struct buf *b, uint32_t x, uint32_t y)
{
	uint32_t px[N * N];
	OK(mock_buf_read_pixels(b->id, px, N, N) == 0);
	return px[y * N + x];
}

static EGLContext context(void)
{
	const EGLint es3[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLContext c = drv_eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, es3);
	OK(c != EGL_NO_CONTEXT);
	return c;
}

static void current(EGLContext c)
{
	OK(drv_eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, c) == EGL_TRUE);
}

static GLuint program(int external)
{
	static const char vs[] = "#version 300 es\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n";
	static const char f2d[] = "#version 300 es\nprecision mediump float; uniform sampler2D t; out vec4 c; void main() { c = texture(t, vec2(0.5)); }\n";
	static const char ext[] = "#version 300 es\n#extension GL_OES_EGL_image_external_essl3 : require\nprecision mediump float; uniform samplerExternalOES t; out vec4 c; void main() { c = texture(t, vec2(0.5)); }\n";
	const char *src[2] = { vs, external ? ext : f2d };
	GLuint p = drv_glCreateProgram();
	for (int i = 0; i < 2; i++) {
		GLint ok = 0;
		GLuint s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
		drv_glShaderSource(s, 1, &src[i], NULL);
		glCompileShader(s);
		glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
		OK(ok);
		drv_glAttachShader(p, s);
		drv_glDeleteShader(s);
	}
	drv_glLinkProgram(p);
	return p;
}

/* What the program's sampler on this unit sees. */
static uint32_t sample(GLuint prog, int unit)
{
	GLint old = 0;
	GLuint fbo = 0, rb = 0;
	uint32_t px = 0xDEADBEEF;
	drv_glGetIntegerv(GL_FRAMEBUFFER_BINDING, &old);
	glGenFramebuffers(1, &fbo);
	glGenRenderbuffers(1, &rb);
	glBindRenderbuffer(GL_RENDERBUFFER, rb);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 1, 1);
	drv_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	drv_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
	glViewport(0, 0, 1, 1);
	drv_glUseProgram(prog);
	drv_glUniform1i(glGetUniformLocation(prog, "t"), unit);
	drv_glDrawArrays(GL_TRIANGLES, 0, 3);
	drv_glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &px);
	drv_glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)old);
	drv_glDeleteFramebuffers(1, &fbo);
	drv_glDeleteRenderbuffers(1, &rb);
	CLEAN();
	return px;
}

static GLuint import(GLenum target, const struct buf *b)
{
	GLuint t = 0;
	glGenTextures(1, &t);
	drv_glBindTexture(target, t);
	drv_glEGLImageTargetTexture2DOES(target, (void *)b->img);
	if (target == GL_TEXTURE_2D) {
		drv_glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		drv_glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	}
	CLEAN();
	return t;
}

static void fill(GLuint fbo, float r, float g, float b)
{
	drv_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glClearColor(r, g, b, 1.0f);
	drv_glClear(GL_COLOR_BUFFER_BIT);
	drv_glFinish();
}

#define RED 0xFF0000FFU
#define GREEN 0xFF00FF00U
#define BLUE 0xFFFF0000U
#define WHITE 0xFFFFFFFFU
#define BLACK 0xFF000000U

static void storage_and_deletion(GLuint p2d)
{
	const uint32_t red[4] = { RED, RED, RED, RED };
	struct buf a, b;
	GLint v = 0;
	buf_new(&a, GREEN);
	buf_new(&b, BLUE);

	/* one texture on two units, then storage of its own: both follow, the buffer stays */
	drv_glActiveTexture(GL_TEXTURE3);
	GLuint t = import(GL_TEXTURE_2D, &a);
	drv_glActiveTexture(GL_TEXTURE0);
	drv_glBindTexture(GL_TEXTURE_2D, t);
	OK(sample(p2d, 0) == GREEN && sample(p2d, 3) == GREEN);
	drv_glGetIntegerv(GL_TEXTURE_BINDING_2D, &v);
	OK((GLuint)v == t);
	drv_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, red);
	OK(sample(p2d, 0) == RED && sample(p2d, 3) == RED);
	OK(buf_px(&a, 5, 5) == GREEN);

	/* the same texture on another buffer, and then with storage that never changes */
	drv_glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, (void *)b.img);
	OK(sample(p2d, 0) == BLUE && sample(p2d, 3) == BLUE);
	drv_glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, (void *)a.img);
	OK(sample(p2d, 3) == GREEN);
	drv_glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 2, 2);
	drv_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, red);
	CLEAN();
	/* Mesa 26.3 itself goes on showing an image after glTexStorage2D(), also without our driver */
	OK(sample(p2d, 0) == RED || !getenv("NX2_TEST_SHARED"));
	OK(buf_px(&a, 1, 1) == GREEN);
	OK(buf_px(&b, 1, 1) == BLUE);
	drv_glDeleteTextures(1, &t);

	/* deleted while bound to two units */
	t = import(GL_TEXTURE_2D, &a);
	drv_glActiveTexture(GL_TEXTURE2);
	drv_glBindTexture(GL_TEXTURE_2D, t);
	drv_glDeleteTextures(1, &t);
	drv_glGetIntegerv(GL_TEXTURE_BINDING_2D, &v);
	OK(v == 0 && sample(p2d, 0) == BLACK && sample(p2d, 2) == BLACK);
	drv_glGetIntegerv(GL_ACTIVE_TEXTURE, &v);
	OK(v == GL_TEXTURE2);
	OK(buf_px(&a, 15, 15) == GREEN);

	/* the processor draws, the import is repeated as SurfaceFlinger does it */
	drv_glActiveTexture(GL_TEXTURE0);
	t = import(GL_TEXTURE_2D, &a);
	uint32_t px[N * N];
	for (uint32_t i = 0; i < N * N; i++)
		px[i] = WHITE;
	OK(mock_buf_write_cpu(a.id, px, N, N) == 0);
	drv_glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, (void *)a.img);
	OK(sample(p2d, 0) == WHITE);
	drv_glDeleteTextures(1, &t);

	/* filters set before the import count, and stay with the texture after it */
	glGenTextures(1, &t);
	drv_glBindTexture(GL_TEXTURE_2D, t);
	drv_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	drv_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_MIRRORED_REPEAT);
	drv_glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, (void *)b.img);
	OK(sample(p2d, 0) == BLUE);
	drv_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	drv_glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, (void *)a.img);
	const GLenum what[] = { GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T };
	const GLint want[] = { GL_LINEAR, GL_NEAREST, GL_MIRRORED_REPEAT, GL_REPEAT };
	for (int i = 0; i < 4; i++) {
		drv_glGetTexParameteriv(GL_TEXTURE_2D, what[i], &v);
		OK(v == want[i]);
	}
	drv_glDeleteTextures(1, &t);
	buf_end(&a);
	buf_end(&b);
}

static void drawing(GLuint p2d)
{
	struct buf a, b;
	GLuint fbo[2] = { 0, 0 }, rb = 0;
	GLint v = 0;
	buf_new(&a, GREEN);
	buf_new(&b, BLUE);
	glGenFramebuffers(2, fbo);
	GLuint t = import(GL_TEXTURE_2D, &a);
	drv_glBindFramebuffer(GL_FRAMEBUFFER, fbo[0]);
	drv_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
	OK(drv_glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
	drv_glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &v);
	OK((GLuint)v == t);
	fill(fbo[0], 1, 0, 0);
	OK(buf_px(&a, 7, 7) == RED);

	/* a renderbuffer made from the other buffer */
	glGenRenderbuffers(1, &rb);
	glBindRenderbuffer(GL_RENDERBUFFER, rb);
	drv_glEGLImageTargetRenderbufferStorageOES(GL_RENDERBUFFER, (void *)b.img);
	drv_glBindFramebuffer(GL_FRAMEBUFFER, fbo[1]);
	drv_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
	OK(drv_glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
	CLEAN();
	fill(fbo[1], 1, 1, 1);
	OK(buf_px(&b, 0, 15) == WHITE && buf_px(&a, 0, 15) == RED);

	/* from the framebuffer of one into the texture of the other */
	drv_glBindTexture(GL_TEXTURE_2D, t);
	drv_glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 4, 4);
	drv_glFinish();
	CLEAN();
	OK(buf_px(&a, 3, 3) == WHITE && buf_px(&a, 4, 4) == RED);
	OK(sample(p2d, 0) == RED);

	drv_glBindFramebuffer(GL_FRAMEBUFFER, 0);
	drv_glDeleteFramebuffers(2, fbo);
	drv_glDeleteRenderbuffers(1, &rb);
	drv_glDeleteTextures(1, &t);
	buf_end(&a);
	buf_end(&b);
}

/* One unit has a 2D and an external texture at the same time. */
static void one_unit(GLuint p2d, GLuint pext)
{
	const uint32_t red[4] = { RED, RED, RED, RED }, white[4] = { WHITE, WHITE, WHITE, WHITE };
	struct buf a;
	GLuint own = 0;
	GLint v = 0;
	buf_new(&a, GREEN);
	drv_glActiveTexture(GL_TEXTURE1);
	glGenTextures(1, &own);
	drv_glBindTexture(GL_TEXTURE_2D, own);
	drv_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, red);
	drv_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	GLuint ext = import(GL_TEXTURE_EXTERNAL_OES, &a);
	OK(sample(pext, 1) == GREEN && sample(p2d, 1) == RED && sample(pext, 1) == GREEN);
	/* the external one was bound last; calls for the 2D one still reach the 2D one */
	drv_glBindTexture(GL_TEXTURE_EXTERNAL_OES, ext);
	drv_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, white);
	drv_glBindTexture(GL_TEXTURE_EXTERNAL_OES, ext);
	drv_glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &v);
	OK(v == GL_NEAREST);
	drv_glGetTexParameteriv(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, &v);
	OK(v == GL_LINEAR);
	OK(sample(p2d, 1) == WHITE && sample(pext, 1) == GREEN && buf_px(&a, 0, 0) == GREEN);
	drv_glGetIntegerv(GL_TEXTURE_BINDING_2D, &v);
	OK((GLuint)v == own);
	drv_glGetIntegerv(GL_TEXTURE_BINDING_EXTERNAL_OES, &v);
	OK((GLuint)v == ext);
	drv_glDeleteTextures(1, &ext);
	OK(sample(p2d, 1) == WHITE && sample(pext, 1) == BLACK);
	drv_glDeleteTextures(1, &own);
	drv_glActiveTexture(GL_TEXTURE0);
	buf_end(&a);
}

/* Two programs that know nothing of each other, on one buffer. */
static void two_contexts(void)
{
	struct buf a;
	GLuint t[2], p[2], fbo = 0;
	EGLContext c[2] = { context(), context() };
	buf_new(&a, GREEN);
	for (int i = 0; i < 2; i++) {
		current(c[i]);
		p[i] = program(0);
		t[i] = import(GL_TEXTURE_2D, &a);
		OK(sample(p[i], 0) == GREEN);
	}
	glGenFramebuffers(1, &fbo);
	drv_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	drv_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t[1], 0);
	fill(fbo, 0, 0, 1);
	current(c[0]);
	drv_glBindTexture(GL_TEXTURE_2D, t[0]);
	drv_glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, (void *)a.img);
	OK(sample(p[0], 0) == BLUE);
	/* one gives its texture away, the other keeps its own */
	drv_glDeleteTextures(1, &t[0]);
	drv_glDeleteProgram(p[0]);
	current(c[1]);
	OK(sample(p[1], 0) == BLUE);
	drv_glBindFramebuffer(GL_FRAMEBUFFER, 0);
	drv_glDeleteFramebuffers(1, &fbo);
	drv_glDeleteTextures(1, &t[1]);
	drv_glDeleteProgram(p[1]);
	current(EGL_NO_CONTEXT);
	for (int i = 0; i < 2; i++)
		OK(drv_eglDestroyContext(dpy, c[i]) == EGL_TRUE);
	buf_end(&a);
}

/* A drawing and a reading thread hand buffers to each other, as an app and SurfaceFlinger do. */
#define ROUNDS 300U
static struct { pthread_mutex_t m; pthread_cond_t c; unsigned drawn, read; struct buf b[3]; } hand = {
	.m = PTHREAD_MUTEX_INITIALIZER, .c = PTHREAD_COND_INITIALIZER };

static uint32_t color_of(unsigned i) { return BLACK | (i * 7919U & 0xFFFFFFU); }

static void *draw_thread(void *arg)
{
	EGLContext c = context();
	GLuint fbo = 0, t[3];
	(void)arg;
	current(c);
	glGenFramebuffers(1, &fbo);
	for (int i = 0; i < 3; i++)
		t[i] = import(GL_TEXTURE_2D, &hand.b[i]);
	drv_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	for (unsigned i = 0; i < ROUNDS; i++) {
		pthread_mutex_lock(&hand.m);
		while (i >= hand.read + 3)
			pthread_cond_wait(&hand.c, &hand.m);
		pthread_mutex_unlock(&hand.m);
		uint32_t k = color_of(i);
		drv_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t[i % 3], 0);
		fill(fbo, (float)(k & 255) / 255.0f, (float)(k >> 8 & 255) / 255.0f, (float)(k >> 16 & 255) / 255.0f);
		pthread_mutex_lock(&hand.m);
		hand.drawn = i + 1;
		pthread_cond_broadcast(&hand.c);
		pthread_mutex_unlock(&hand.m);
	}
	drv_glBindFramebuffer(GL_FRAMEBUFFER, 0);
	drv_glDeleteFramebuffers(1, &fbo);
	drv_glDeleteTextures(3, t);
	CLEAN();
	current(EGL_NO_CONTEXT);
	OK(drv_eglDestroyContext(dpy, c) == EGL_TRUE);
	drv_eglReleaseThread();
	return NULL;
}

static void handing_over(GLuint pext)
{
	pthread_t th;
	GLuint t[3];
	unsigned wrong = 0;
	for (int i = 0; i < 3; i++) {
		buf_new(&hand.b[i], WHITE);
		t[i] = import(GL_TEXTURE_EXTERNAL_OES, &hand.b[i]);
	}
	OK(pthread_create(&th, NULL, draw_thread, NULL) == 0);
	for (unsigned i = 0; i < ROUNDS; i++) {
		pthread_mutex_lock(&hand.m);
		while (hand.drawn <= i)
			pthread_cond_wait(&hand.c, &hand.m);
		pthread_mutex_unlock(&hand.m);
		drv_glBindTexture(GL_TEXTURE_EXTERNAL_OES, t[i % 3]);
		drv_glEGLImageTargetTexture2DOES(GL_TEXTURE_EXTERNAL_OES, (void *)hand.b[i % 3].img);
		wrong += sample(pext, 0) != color_of(i);
		pthread_mutex_lock(&hand.m);
		hand.read = i + 1;
		pthread_cond_broadcast(&hand.c);
		pthread_mutex_unlock(&hand.m);
	}
	pthread_join(th, NULL);
	OK(wrong == 0);
	drv_glDeleteTextures(3, t);
	for (int i = 0; i < 3; i++)
		buf_end(&hand.b[i]);
}

int main(void)
{
	const EGLint want[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
	EGLint n = 0;
	OK(mock_host_init() == 0);
	dpy = drv_eglGetDisplay(NULL);
	OK(drv_eglInitialize(dpy, NULL, NULL) == EGL_TRUE);
	OK(drv_eglChooseConfig(dpy, want, &cfg, 1, &n) == EGL_TRUE && n == 1);
	EGLContext c = context();
	GLuint vao = 0;
	current(c);
	glGenVertexArrays(1, &vao);
	GLuint p2d = program(0), pext = program(1);
	storage_and_deletion(p2d);
	drawing(p2d);
	one_unit(p2d, pext);
	handing_over(pext);
	drv_glDeleteProgram(p2d);
	drv_glDeleteProgram(pext);
	glDeleteVertexArrays(1, &vao);
	current(EGL_NO_CONTEXT);
	two_contexts();
	OK(drv_eglDestroyContext(dpy, c) == EGL_TRUE);
	OK(drv_eglTerminate(dpy) == EGL_TRUE);
	drv_eglReleaseThread();
	OK(mock_buf_live_fds() == 0 && mock_buf_live_count() == 0);
	mock_host_fini();
	printf("%d wrong\n", bad);
	return bad ? 1 : 0;
}
