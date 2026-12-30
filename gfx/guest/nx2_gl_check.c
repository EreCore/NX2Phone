/* SPDX-License-Identifier: GPL-2.0-or-later
 * nx2-gl-check - checks the GL path that KWin and Qt really use, one stage
 * per call, with pixel comparison and times:
 *
 *   nx2-gl-check STAGE [N]      one stage in this process
 *   nx2-gl-check all            every stage, each in its own process
 *
 *   load     libraries and host entry points
 *   context  GBM display, OpenGL ES 3 context, renderer
 *   window   window buffer: empty at first, picture survives a resize that
 *            arrives during the frame (as libEGL's eglSwapBuffers needs it)
 *   import   pixels of a dma-buf arrive in the texture (KWin's outline and
 *            task previews), with padding rows and an offset-free pitch
 *   export   drawing into an imported dma-buf arrives in its memory,
 *            also a partial update (KWin's screen)
 *   frames   N times 1280x720 drawn and written back (KWin -> screen)
 *   upload   N times 1280x720 uploaded (window -> KWin)
 *
 * On NX2Linux a fault inside the driver ends the whole host program, so
 * each stage prints its name first. Exit status: 0 ok, 1 wrong result,
 * 77 not available.
 */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <fcntl.h>
#include <gbm.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "nx2_gpu_bridge.h"

static int drm = -1;
static struct gbm_device *gbm;
static EGLDisplay dpy;
static EGLContext ctx;
static EGLConfig cfg;
static PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_texture;
static PFNEGLCREATEIMAGEKHRPROC create_image;
static PFNEGLDESTROYIMAGEKHRPROC destroy_image;

static double now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

#define FAIL(...) do { printf("  ERROR: " __VA_ARGS__); putchar('\n'); return 1; } while (0)
#define CHECK_GL(what) do { GLenum e_ = glGetError(); if (e_) FAIL("%s: GL %#x", what, e_); } while (0)

static int open_context(void)
{
	drm = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	gbm = drm >= 0 ? gbm_create_device(drm) : NULL;
	PFNEGLGETPLATFORMDISPLAYEXTPROC get = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
	dpy = gbm ? get(EGL_PLATFORM_GBM_KHR, gbm, NULL) : get(EGL_PLATFORM_SURFACELESS_MESA, NULL, NULL);
	if (!dpy || !eglInitialize(dpy, NULL, NULL)) {
		printf("  No EGL display (%#x)\n", eglGetError());
		return 77;
	}
	eglBindAPI(EGL_OPENGL_ES_API);
	static const EGLint want[] = { EGL_SURFACE_TYPE, 0, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE };
	static const EGLint attr[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLint n = 0;
	if (!eglChooseConfig(dpy, want, &cfg, 1, &n) || n < 1)
		FAIL("eglChooseConfig %#x", eglGetError());
	ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, attr);
	if (!ctx || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx))
		FAIL("Context %#x", eglGetError());
	image_texture = (void *)eglGetProcAddress("glEGLImageTargetTexture2DOES");
	create_image = (void *)eglGetProcAddress("eglCreateImageKHR");
	destroy_image = (void *)eglGetProcAddress("eglDestroyImageKHR");
	return 0;
}

static void close_context(void)
{
	eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	eglDestroyContext(dpy, ctx);
	eglTerminate(dpy);
	if (gbm)
		gbm_device_destroy(gbm);
	if (drm >= 0)
		close(drm);
}

/* a colour that depends on the position: any shift, flip or swap shows */
static uint32_t pattern(int x, int y)
{
	return 0xff000000u | (uint32_t)(x * 7 & 255) << 16 | (uint32_t)(y * 5 & 255) << 8 | (uint32_t)((x ^ y) * 3 & 255);
}

static int stage_load(void)
{
	void *clear = (void *)eglGetProcAddress("glClear"), *draw = (void *)eglGetProcAddress("glDrawElementsBaseVertex");
	printf("  glClear=%d glDrawElementsBaseVertex=%d\n", !!clear, !!draw);
	return clear && draw ? 0 : 77;
}

static int stage_context(void)
{
	printf("  %s\n  %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
	const char *e = (const char *)glGetString(GL_EXTENSIONS);
	static const char *const use[] = { "GL_EXT_read_format_bgra", "GL_EXT_texture_format_BGRA8888",
					   "GL_MESA_pack_invert", "GL_ANGLE_pack_reverse_row_order",
					   "GL_EXT_disjoint_timer_query" };
	for (unsigned i = 0; i < sizeof(use) / sizeof(*use); i++)
		printf("  %s=%d\n", use[i], e && strstr(e, use[i]) != NULL);
	CHECK_GL("GetString");
	return 0;
}

static int window_is(struct nx2_gl_frame *f, uint32_t fbo, int w, int h, uint32_t want, const char *when)
{
	(void)f;
	int pitch = w * 4 + 64;
	uint32_t *px = malloc((size_t)pitch * h);
	memset(px, 0x5a, (size_t)pitch * h);
	if (nx2_gl_readback_fbo(fbo, w, h, px, pitch, 1, 1)) {
		free(px);
		FAIL("%s: read back", when);
	}
	for (int y = 0; y < h; y++)
		for (int x = 0; x < pitch / 4; x++) {
			uint32_t v = px[y * pitch / 4 + x], w_ = x < w ? want : 0x5a5a5a5au;
			if (v != w_) {
				free(px);
				FAIL("%s: %d,%d is %08x instead of %08x", when, x, y, v, w_);
			}
		}
	free(px);
	return 0;
}

static struct { struct nx2_gl_frame frame; uint32_t fbo, tex, rb; int w, h, want_w, want_h; } win;

static void begin(struct nx2_gl_frame *f)
{
	(void)f;
	if (win.w != win.want_w || win.h != win.want_h)
		nx2_gl_resize_backing_fbo(win.fbo, win.tex, win.rb, win.want_w, win.want_h);
	win.w = win.want_w;
	win.h = win.want_h;
}

static int stage_window(void)
{
	win.frame.begin = begin;
	win.w = win.want_w = 296;   /* a task preview */
	win.h = win.want_h = 202;
	win.fbo = nx2_gl_create_backing_fbo(win.w, win.h, &win.tex, &win.rb);
	if (!win.fbo)
		FAIL("Window buffer %#x", glGetError());
	if (window_is(NULL, win.fbo, win.w, win.h, 0, "new"))
		return 1;
	nx2_gl_set_default_fbo(win.fbo, win.w, win.h);
	nx2_gl_set_frame(&win.frame);
	for (int i = 0; i < 12; i++) {
		glClearColor(1, 0, 0, 1);
		glClear(GL_COLOR_BUFFER_BIT);
		win.want_w = 296 + 37 * (i % 5);
		win.want_h = 202 - 11 * (i % 7);
		glClearColor(0, 0, 1, 1);
		glClear(GL_COLOR_BUFFER_BIT);
		if (window_is(NULL, win.fbo, win.w, win.h, 0xff0000ff, "Resized mid-frame"))
			return 1;
		win.frame.started = 0;   /* eglSwapBuffers */
	}
	nx2_gl_set_frame(NULL);
	nx2_gl_set_default_fbo(0, 0, 0);
	nx2_gl_destroy_backing_fbo(win.fbo, win.tex, win.rb);
	CHECK_GL("Window");
	return 0;
}

struct target { struct gbm_bo *bo; EGLImageKHR image; GLuint tex, fbo; uint32_t *px; int w, h, stride; void *map; };

static int make_target(struct target *t, int w, int h, uint32_t format, int modifiers)
{
	uint32_t stride = 0;
	*t = (struct target){ .w = w, .h = h };
	t->bo = gbm ? gbm_bo_create(gbm, w, h, format, GBM_BO_USE_RENDERING) : NULL;
	if (!t->bo) {
		puts("  No GBM buffer");
		return 77;
	}
	t->px = gbm_bo_map(t->bo, 0, 0, w, h, GBM_BO_TRANSFER_READ_WRITE, &stride, &t->map);
	t->stride = stride / 4;
	int fd = gbm_bo_get_fd(t->bo);
	EGLint a[] = { EGL_WIDTH, w, EGL_HEIGHT, h, EGL_LINUX_DRM_FOURCC_EXT, (EGLint)format,
		       EGL_DMA_BUF_PLANE0_FD_EXT, fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
		       EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLint)stride,
		       modifiers ? EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT : EGL_NONE, 0,
		       EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, 0, EGL_NONE };
	t->image = create_image(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, a);
	close(fd);
	if (!t->image)
		FAIL("eglCreateImage (Modifier %s): %#x", modifiers ? "linear" : "implicit", eglGetError());
	return 0;
}

static int attach_target(struct target *t)
{
	glGenTextures(1, &t->tex);
	glBindTexture(GL_TEXTURE_2D, t->tex);
	image_texture(GL_TEXTURE_2D, t->image);
	CHECK_GL("glEGLImageTargetTexture2DOES");
	glGenFramebuffers(1, &t->fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex, 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
		FAIL("Incomplete framebuffer %#x", glCheckFramebufferStatus(GL_FRAMEBUFFER));
	return 0;
}

static void free_target(struct target *t)
{
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDeleteFramebuffers(1, &t->fbo);
	glDeleteTextures(1, &t->tex);
	destroy_image(dpy, t->image);
	gbm_bo_unmap(t->bo, t->map);
	gbm_bo_destroy(t->bo);
}

static int stage_import(void)
{
	static const struct { int w, h; uint32_t format; int modifiers; } sizes[] = {
		{ 64, 64, GBM_FORMAT_ARGB8888, 1 }, { 296, 202, GBM_FORMAT_ARGB8888, 0 },
		{ 1280, 720, GBM_FORMAT_XRGB8888, 1 },
	};
	for (unsigned i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
		struct target t;
		int w = sizes[i].w, h = sizes[i].h;
		int rc = make_target(&t, w, h, sizes[i].format, sizes[i].modifiers);
		if (rc)
			return rc;
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++)
				t.px[y * t.stride + x] = pattern(x, y);
		if (attach_target(&t))
			return 1;
		GLubyte *got = malloc((size_t)w * h * 4);
		glPixelStorei(GL_PACK_ALIGNMENT, 4);
		glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, got);
		CHECK_GL("glReadPixels");
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++) {
				const GLubyte *g = got + ((size_t)y * w + x) * 4;
				uint32_t v = 0xff000000u | (uint32_t)g[0] << 16 | (uint32_t)g[1] << 8 | g[2];
				if (v != pattern(x, y))
					FAIL("%dx%d: Texel %d,%d is %08x instead of %08x", w, h, x, y, v, pattern(x, y));
			}
		free(got);
		free_target(&t);
		printf("  %dx%d Modifier %s: pixels match\n", w, h, sizes[i].modifiers ? "linear" : "implicit");
	}
	return 0;
}

static int stage_export(void)
{
	struct target t;
	int rc = make_target(&t, 1280, 720, GBM_FORMAT_XRGB8888, 1);
	if (rc)
		return rc;
	if (attach_target(&t))
		return 1;
	glDisable(GL_SCISSOR_TEST);
	glClearColor(0, 1, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glFlush();
	glEnable(GL_SCISSOR_TEST);
	glScissor(100, 50, 300, 20);
	glClearColor(1, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glFlush();
	glDisable(GL_SCISSOR_TEST);
	for (int y = 0; y < t.h; y++)
		for (int x = 0; x < t.w; x++) {
			uint32_t want = x >= 100 && x < 400 && y >= 50 && y < 70 ? 0xff0000 : 0x00ff00;
			if ((t.px[y * t.stride + x] & 0xffffff) != want)
				FAIL("%d,%d is %08x instead of %06x", x, y, t.px[y * t.stride + x], want);
		}
	free_target(&t);
	CHECK_GL("Export");
	return 0;
}

static int stage_frames(int n)
{
	struct target t;
	int rc = make_target(&t, 1280, 720, GBM_FORMAT_XRGB8888, 1);
	if (rc)
		return rc;
	if (attach_target(&t))
		return 1;
	double t0 = now_ms(), worst = 0;
	for (int i = 0; i < n; i++) {
		double a = now_ms();
		glClearColor((i & 63) / 63.0f, 0.5f, 0.25f, 1);
		glClear(GL_COLOR_BUFFER_BIT);
		glFlush();
		double ms = now_ms() - a;
		if (ms > worst)
			worst = ms;
	}
	printf("  %d 1280x720 frames drawn and written back: %.2f ms per frame, longest %.2f ms\n",
	       n, (now_ms() - t0) / n, worst);
	free_target(&t);
	CHECK_GL("Frames");
	return 0;
}

static int stage_upload(int n)
{
	GLuint tex;
	uint32_t *px = malloc(1280 * 720 * 4);
	for (int y = 0; y < 720; y++)
		for (int x = 0; x < 1280; x++)
			px[y * 1280 + x] = pattern(x, y);
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_BGRA_EXT, 1280, 720, 0, GL_BGRA_EXT, GL_UNSIGNED_BYTE, px);
	glFinish();
	double t0 = now_ms();
	for (int i = 0; i < n; i++)
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1280, 720, GL_BGRA_EXT, GL_UNSIGNED_BYTE, px);
	double cpu = now_ms() - t0;
	glFinish();
	printf("  %d Uploads 1280x720 BGRA: %.2f ms per upload (CPU %.2f ms)\n", n, (now_ms() - t0) / n, cpu / n);
	glDeleteTextures(1, &tex);
	free(px);
	CHECK_GL("Upload");
	return 0;
}

static const char *const stages[] = { "load", "context", "window", "import", "export", "frames", "upload" };
#define STAGES (sizeof(stages) / sizeof(*stages))

static int run(const char *name, int n)
{
	if (!strcmp(name, "load"))
		return stage_load();
	int rc = open_context();
	if (rc)
		return rc;
	if (!strcmp(name, "context")) rc = stage_context();
	else if (!strcmp(name, "window")) rc = stage_window();
	else if (!strcmp(name, "import")) rc = stage_import();
	else if (!strcmp(name, "export")) rc = stage_export();
	else if (!strcmp(name, "frames")) rc = stage_frames(n);
	else if (!strcmp(name, "upload")) rc = stage_upload(n);
	else return 2;
	close_context();
	return rc;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc < 2) {
		fputs("nx2-gl-check load|context|window|import|export|frames [N]|upload [N]|all\n", stderr);
		return 2;
	}
	int n = argc > 2 ? atoi(argv[2]) : 60, bad = 0;
	if (strcmp(argv[1], "all")) {
		printf("%s\n", argv[1]);
		int rc = run(argv[1], n > 0 ? n : 60);
		printf("%s: %s\n", argv[1], rc == 0 ? "OK" : rc == 77 ? "unavailable" : "ERROR");
		return rc;
	}
	for (unsigned i = 0; i < STAGES; i++) {
		pid_t pid = fork();
		if (!pid) {
			execl("/proc/self/exe", argv[0], stages[i], argc > 2 ? argv[2] : NULL, NULL);
			execlp(argv[0], argv[0], stages[i], argc > 2 ? argv[2] : NULL, NULL);
			_exit(2);
		}
		int st = -1;
		if (pid < 0 || waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || (WEXITSTATUS(st) && WEXITSTATUS(st) != 77))
			bad = 1;
	}
	return bad;
}
