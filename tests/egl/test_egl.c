/* SPDX-License-Identifier: GPL-2.0-or-later
 * Real-Mesa pixel & conformance test suite for WP30 EGL and GLES guest drivers.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <linux/sync_file.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>

#include "../../guest/egl/nx2_egl_abi.h"
#include "mock_host_gfx.h"
#include "mock_native_window.h"

/* Driver entrypoints built with NX2_EGL_HOST_TEST (drv_* prefix avoids colliding with host Mesa). */
extern EGLint drv_eglGetError(void);
extern EGLDisplay drv_eglGetDisplay(void *display_id);
extern EGLDisplay drv_eglGetPlatformDisplay(EGLenum platform, void *native_display, const EGLAttrib *attrib_list);
extern EGLBoolean drv_eglInitialize(EGLDisplay dpy, EGLint *major, EGLint *minor);
extern EGLBoolean drv_eglTerminate(EGLDisplay dpy);
extern const char *drv_eglQueryString(EGLDisplay dpy, EGLint name);
extern EGLBoolean drv_eglGetConfigs(EGLDisplay dpy, EGLConfig *configs, EGLint config_size, EGLint *num_config);
extern EGLBoolean drv_eglChooseConfig(EGLDisplay dpy, const EGLint *attrib_list, EGLConfig *configs,
				      EGLint config_size, EGLint *num_config);
extern EGLBoolean drv_eglGetConfigAttrib(EGLDisplay dpy, EGLConfig config, EGLint attribute, EGLint *value);
extern EGLBoolean drv_eglBindAPI(EGLenum api);
extern EGLenum drv_eglQueryAPI(void);
extern EGLContext drv_eglCreateContext(EGLDisplay dpy, EGLConfig config, EGLContext share_context,
				       const EGLint *attrib_list);
extern EGLBoolean drv_eglDestroyContext(EGLDisplay dpy, EGLContext ctx);
extern EGLBoolean drv_eglQueryContext(EGLDisplay dpy, EGLContext ctx, EGLint attribute, EGLint *value);
extern EGLSurface drv_eglCreateWindowSurface(EGLDisplay dpy, EGLConfig config, void *win, const EGLint *attrib_list);
extern EGLSurface drv_eglCreatePbufferSurface(EGLDisplay dpy, EGLConfig config, const EGLint *attrib_list);
extern EGLBoolean drv_eglDestroySurface(EGLDisplay dpy, EGLSurface surface);
extern EGLBoolean drv_eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx);
extern EGLContext drv_eglGetCurrentContext(void);
extern EGLDisplay drv_eglGetCurrentDisplay(void);
extern EGLSurface drv_eglGetCurrentSurface(EGLint readdraw);
extern EGLBoolean drv_eglSwapBuffers(EGLDisplay dpy, EGLSurface surface);
extern EGLBoolean drv_eglSwapBuffersWithDamageKHR(EGLDisplay dpy, EGLSurface surface, const EGLint *rects,
						  EGLint n_rects);
extern EGLBoolean drv_eglSwapInterval(EGLDisplay dpy, EGLint interval);
extern EGLBoolean drv_eglSurfaceAttrib(EGLDisplay dpy, EGLSurface surface, EGLint attribute, EGLint value);
extern EGLBoolean drv_eglQuerySurface(EGLDisplay dpy, EGLSurface surface, EGLint attribute, EGLint *value);
extern EGLBoolean drv_eglWaitGL(void);
extern EGLBoolean drv_eglWaitClient(void);
extern EGLBoolean drv_eglReleaseThread(void);
extern EGLImageKHR drv_eglCreateImageKHR(EGLDisplay dpy, EGLContext ctx, EGLenum target,
					 EGLClientBuffer buffer, const EGLint *attrib_list);
extern EGLBoolean drv_eglDestroyImageKHR(EGLDisplay dpy, EGLImageKHR image);
extern EGLSyncKHR drv_eglCreateSyncKHR(EGLDisplay dpy, EGLenum type, const EGLint *attrib_list);
extern EGLBoolean drv_eglDestroySyncKHR(EGLDisplay dpy, EGLSyncKHR sync);
extern EGLint drv_eglClientWaitSyncKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLint flags, EGLTime timeout);
extern EGLint drv_eglWaitSyncKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLint flags);
extern EGLBoolean drv_eglGetSyncAttribKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLint attribute, EGLint *value);
extern EGLint drv_eglDupNativeFenceFDANDROID(EGLDisplay dpy, EGLSyncKHR sync);
extern __eglMustCastToProperFunctionPointerType drv_eglGetProcAddress(const char *procname);

/* Intercepted GLES entrypoints (all other GLES functions resolved via drv_eglGetProcAddress). */
extern GLenum drv_glGetError(void);
extern void drv_glBindFramebuffer(GLenum target, GLuint framebuffer);
extern void drv_glDeleteFramebuffers(GLsizei n, const GLuint *framebuffers);
extern void drv_glGetIntegerv(GLenum pname, GLint *data);
extern void drv_glDrawBuffers(GLsizei n, const GLenum *bufs);
extern void drv_glReadBuffer(GLenum src);
extern void drv_glInvalidateFramebuffer(GLenum target, GLsizei n, const GLenum *attachments);
extern void drv_glInvalidateSubFramebuffer(GLenum target, GLsizei n, const GLenum *attachments,
					   GLint x, GLint y, GLsizei w, GLsizei h);
extern void drv_glGetFramebufferAttachmentParameteriv(GLenum target, GLenum att, GLenum pname, GLint *params);
extern GLenum drv_glCheckFramebufferStatus(GLenum target);
extern void drv_glFramebufferTexture2D(GLenum target, GLenum att, GLenum textarget, GLuint tex, GLint lvl);
extern void drv_glActiveTexture(GLenum texture);
extern void drv_glBindTexture(GLenum target, GLuint texture);
extern void drv_glTexParameteri(GLenum target, GLenum pname, GLint param);
extern void drv_glDeleteTextures(GLsizei n, const GLuint *textures);
extern void drv_glTexImage2D(GLenum target, GLint lvl, GLint internalfmt, GLsizei w, GLsizei h, GLint border,
			     GLenum fmt, GLenum type, const void *pixels);
extern void drv_glTexSubImage2D(GLenum target, GLint lvl, GLint xo, GLint yo, GLsizei w, GLsizei h,
				GLenum fmt, GLenum type, const void *pixels);
extern void drv_glEGLImageTargetTexture2DOES(GLenum target, void *image);
extern void drv_glShaderSource(GLuint shader, GLsizei count, const GLchar *const *string, const GLint *length);
extern void drv_glGetShaderSource(GLuint shader, GLsizei bufSize, GLsizei *length, GLchar *source);
extern void drv_glGetShaderiv(GLuint shader, GLenum pname, GLint *params);
extern void drv_glDeleteShader(GLuint shader);
extern GLuint drv_glCreateProgram(void);
extern void drv_glAttachShader(GLuint prog, GLuint shader);
extern void drv_glLinkProgram(GLuint prog);
extern void drv_glUseProgram(GLuint prog);
extern void drv_glDeleteProgram(GLuint prog);
extern void drv_glUniform1i(GLint loc, GLint v0);
extern void drv_glGetActiveUniform(GLuint prog, GLuint idx, GLsizei bufSize, GLsizei *len,
				   GLint *size, GLenum *type, GLchar *name);
extern void drv_glClear(GLbitfield mask);
extern void drv_glDrawArrays(GLenum mode, GLint first, GLsizei count);
extern void drv_glBlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1,
				  GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask, GLenum filter);
extern void drv_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, void *pixels);
extern void drv_glFlush(void);
extern void drv_glFinish(void);
extern const GLubyte *drv_glGetString(GLenum name);
extern const GLubyte *drv_glGetStringi(GLenum name, GLuint idx);
extern void drv_glDebugMessageCallback(const void *cb, const void *user);

/* Minimal GL constants used by tests */
#define GL_NO_ERROR				0
#define GL_TRIANGLES				0x0004
#define GL_TRIANGLE_STRIP			0x0005
#define GL_LESS					0x0201
#define GL_EQUAL				0x0202
#define GL_ALWAYS				0x0207
#define GL_BACK					0x0405
#define GL_CW					0x0900
#define GL_CCW					0x0901
#define GL_CULL_FACE				0x0B44
#define GL_DEPTH_TEST				0x0B71
#define GL_STENCIL_TEST				0x0B90
#define GL_SCISSOR_TEST				0x0C11
#define GL_TEXTURE_2D				0x0DE1
#define GL_UNSIGNED_BYTE			0x1401
#define GL_FLOAT				0x1406
#define GL_COLOR				0x1800
#define GL_DEPTH				0x1801
#define GL_STENCIL				0x1802
#define GL_RGBA					0x1908
#define GL_KEEP					0x1E00
#define GL_REPLACE				0x1E01
#define GL_EXTENSIONS				0x1F03
#define GL_NEAREST				0x2600
#define GL_TEXTURE_MAG_FILTER			0x2800
#define GL_TEXTURE_MIN_FILTER			0x2801
#define GL_TEXTURE_WRAP_S			0x2802
#define GL_TEXTURE_WRAP_T			0x2803
#define GL_CLAMP_TO_EDGE			0x812F
#define GL_RGBA8				0x8058
#define GL_SAMPLE_BUFFERS			0x80A8
#define GL_SAMPLES				0x80A9
#define GL_TEXTURE0				0x84C0
#define GL_ARRAY_BUFFER				0x8892
#define GL_STATIC_DRAW				0x88E4
#define GL_FRAGMENT_SHADER			0x8B30
#define GL_VERTEX_SHADER			0x8B31
#define GL_COMPILE_STATUS			0x8B81
#define GL_LINK_STATUS				0x8B82
#define GL_ACTIVE_UNIFORMS			0x8B86
#define GL_SHADER_SOURCE_LENGTH			0x8B88
#define GL_TEXTURE_EXTERNAL_OES			0x8D65
#define GL_SAMPLER_EXTERNAL_OES			0x8D66
#define GL_TEXTURE_BINDING_EXTERNAL_OES		0x8D67
#define GL_TEXTURE_BINDING_2D			0x8069
#define GL_FRAMEBUFFER				0x8D40
#define GL_READ_FRAMEBUFFER			0x8CA8
#define GL_DRAW_FRAMEBUFFER			0x8CA9
#define GL_FRAMEBUFFER_BINDING			0x8CA6
#define GL_READ_FRAMEBUFFER_BINDING		0x8CAA
#define GL_COLOR_ATTACHMENT0			0x8CE0
#define GL_FRAMEBUFFER_COMPLETE			0x8CD5
#define GL_FRAMEBUFFER_DEFAULT			0x8218
#define GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE	0x8CD0
#define GL_DRAW_BUFFER0				0x8825
#define GL_READ_BUFFER				0x0C02
#define GL_NUM_EXTENSIONS			0x821D
#define GL_COLOR_BUFFER_BIT			0x4000
#define GL_DEPTH_BUFFER_BIT			0x0100
#define GL_STENCIL_BUFFER_BIT			0x0400

/* Resolved passthrough GL helpers (obtained from drv_eglGetProcAddress). */
static GLuint (*g_CreateShader)(GLenum);
static void (*g_CompileShader)(GLuint);
static void (*g_GetShaderInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *);
static void (*g_GetProgramiv)(GLuint, GLenum, GLint *);
static void (*g_GetProgramInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *);
static GLint (*g_GetAttribLocation)(GLuint, const GLchar *);
static GLint (*g_GetUniformLocation)(GLuint, const GLchar *);
static void (*g_Uniform4f)(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
static void (*g_Uniform2f)(GLint, GLfloat, GLfloat);
static void (*g_EnableVertexAttribArray)(GLuint);
static void (*g_DisableVertexAttribArray)(GLuint);
static void (*g_VertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
static void (*g_GenBuffers)(GLsizei, GLuint *);
static void (*g_DeleteBuffers)(GLsizei, const GLuint *);
static void (*g_BindBuffer)(GLenum, GLuint);
static void (*g_BufferData)(GLenum, GLsizeiptr, const void *, GLenum);
static void (*g_GenTextures)(GLsizei, GLuint *);
static void (*g_GenFramebuffers)(GLsizei, GLuint *);
static void (*g_ClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
static void (*g_ClearDepthf)(GLfloat);
static void (*g_ClearStencil)(GLint);
static void (*g_Viewport)(GLint, GLint, GLsizei, GLsizei);
static void (*g_Scissor)(GLint, GLint, GLsizei, GLsizei);
static void (*g_Enable)(GLenum);
static void (*g_Disable)(GLenum);
static void (*g_DepthFunc)(GLenum);
static void (*g_StencilFunc)(GLenum, GLint, GLuint);
static void (*g_StencilOp)(GLenum, GLenum, GLenum);
static void (*g_StencilMask)(GLuint);
static void (*g_FrontFace)(GLenum);
static void (*g_CullFace)(GLenum);

static void load_gl_procs(void)
{
#define P(var, name) do { var = (void *)drv_eglGetProcAddress(name); assert(var != NULL); } while (0)
	P(g_CreateShader, "glCreateShader");
	P(g_CompileShader, "glCompileShader");
	P(g_GetShaderInfoLog, "glGetShaderInfoLog");
	P(g_GetProgramiv, "glGetProgramiv");
	P(g_GetProgramInfoLog, "glGetProgramInfoLog");
	P(g_GetAttribLocation, "glGetAttribLocation");
	P(g_GetUniformLocation, "glGetUniformLocation");
	P(g_Uniform4f, "glUniform4f");
	P(g_Uniform2f, "glUniform2f");
	P(g_EnableVertexAttribArray, "glEnableVertexAttribArray");
	P(g_DisableVertexAttribArray, "glDisableVertexAttribArray");
	P(g_VertexAttribPointer, "glVertexAttribPointer");
	P(g_GenBuffers, "glGenBuffers");
	P(g_DeleteBuffers, "glDeleteBuffers");
	P(g_BindBuffer, "glBindBuffer");
	P(g_BufferData, "glBufferData");
	P(g_GenTextures, "glGenTextures");
	P(g_GenFramebuffers, "glGenFramebuffers");
	P(g_ClearColor, "glClearColor");
	P(g_ClearDepthf, "glClearDepthf");
	P(g_ClearStencil, "glClearStencil");
	P(g_Viewport, "glViewport");
	P(g_Scissor, "glScissor");
	P(g_Enable, "glEnable");
	P(g_Disable, "glDisable");
	P(g_DepthFunc, "glDepthFunc");
	P(g_StencilFunc, "glStencilFunc");
	P(g_StencilOp, "glStencilOp");
	P(g_StencilMask, "glStencilMask");
	P(g_FrontFace, "glFrontFace");
	P(g_CullFace, "glCullFace");
#undef P
}

static uint32_t rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
	return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24);
}

static int px_near(uint32_t got, uint32_t want, int tol)
{
	for (int s = 0; s < 32; s += 8) {
		int a = (int)((got >> s) & 0xffu);
		int b = (int)((want >> s) & 0xffu);
		if (abs(a - b) > tol)
			return 0;
	}
	return 1;
}

static GLuint compile_shader(GLenum type, int count, const char *const *parts, const int *lens)
{
	GLuint s = g_CreateShader(type);
	assert(s != 0);
	drv_glShaderSource(s, count, parts, lens);
	g_CompileShader(s);
	GLint ok = 0;
	drv_glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[512] = "";
		g_GetShaderInfoLog(s, (GLsizei)sizeof(log), NULL, log);
		fprintf(stderr, "shader compile failed: %s\n", log);
		assert(ok);
	}
	return s;
}

static GLuint link_program_multi(const char *vs_src, int fs_cnt, const char *const *fs_parts, const int *fs_lens,
				 GLuint *out_fs)
{
	GLuint vs = compile_shader(GL_VERTEX_SHADER, 1, &vs_src, NULL);
	GLuint fs = compile_shader(GL_FRAGMENT_SHADER, fs_cnt, fs_parts, fs_lens);
	GLuint p = drv_glCreateProgram();
	assert(p != 0);
	drv_glAttachShader(p, vs);
	drv_glAttachShader(p, fs);
	drv_glLinkProgram(p);
	GLint ok = 0;
	g_GetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok) {
		char log[512] = "";
		g_GetProgramInfoLog(p, (GLsizei)sizeof(log), NULL, log);
		fprintf(stderr, "program link failed: %s\n", log);
		assert(ok);
	}
	drv_glDeleteShader(vs);
	if (out_fs)
		*out_fs = fs;
	else
		drv_glDeleteShader(fs);
	return p;
}

static GLuint link_program(const char *vs_src, const char *fs_src)
{
	return link_program_multi(vs_src, 1, &fs_src, NULL, NULL);
}

static void draw_quad_ndc(GLuint prog, float x0, float y0, float x1, float y1, float z)
{
	float verts[12] = {
		x0, y0, z,
		x1, y0, z,
		x0, y1, z,
		x1, y1, z,
	};
	GLint loc = g_GetAttribLocation(prog, "aPos");
	assert(loc >= 0);
	g_BindBuffer(GL_ARRAY_BUFFER, 0);
	g_EnableVertexAttribArray((GLuint)loc);
	g_VertexAttribPointer((GLuint)loc, 3, GL_FLOAT, 0, 0, verts);
	drv_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	g_DisableVertexAttribArray((GLuint)loc);
}

static EGLConfig choose_rgba8_ds_config(EGLDisplay dpy, int samples)
{
	EGLint attrs[] = {
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
		EGL_RECORDABLE_ANDROID, EGL_TRUE,
		EGL_FRAMEBUFFER_TARGET_ANDROID, EGL_TRUE,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
		EGL_DEPTH_SIZE, 24,
		EGL_STENCIL_SIZE, 8,
		EGL_SAMPLE_BUFFERS, samples > 1 ? 1 : 0,
		EGL_SAMPLES, samples > 1 ? samples : 0,
		EGL_NONE
	};
	EGLConfig cfg = NULL;
	EGLint n = 0;
	assert(drv_eglChooseConfig(dpy, attrs, &cfg, 1, &n) == EGL_TRUE);
	assert(n == 1 && cfg != NULL);
	return cfg;
}

/* 1. Config queries, HWUI preserved-bit honesty, extension list consistency */
static void test_configs_and_extensions(EGLDisplay dpy)
{
	/* HWUI first probes EGL_SWAP_BEHAVIOR_PRESERVED_BIT; must honestly return 0 configs. */
	EGLint preserved_attrs[] = {
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_SWAP_BEHAVIOR_PRESERVED_BIT,
		EGL_NONE
	};
	EGLConfig cfg = NULL;
	EGLint n = -1;
	assert(drv_eglChooseConfig(dpy, preserved_attrs, &cfg, 1, &n) == EGL_TRUE);
	assert(n == 0);

	/* SurfaceFlinger RenderEngine config query with RECORDABLE + FRAMEBUFFER_TARGET */
	cfg = choose_rgba8_ds_config(dpy, 0);
	EGLint v = 0;
	assert(drv_eglGetConfigAttrib(dpy, cfg, EGL_RECORDABLE_ANDROID, &v) == EGL_TRUE && v == EGL_TRUE);
	assert(drv_eglGetConfigAttrib(dpy, cfg, EGL_FRAMEBUFFER_TARGET_ANDROID, &v) == EGL_TRUE && v == EGL_TRUE);
	assert(drv_eglGetConfigAttrib(dpy, cfg, EGL_NATIVE_VISUAL_ID, &v) == EGL_TRUE && v == NX2P_FMT_RGBA_8888);
	assert(drv_eglGetConfigAttrib(dpy, cfg, EGL_SURFACE_TYPE, &v) == EGL_TRUE);
	assert((v & EGL_WINDOW_BIT) && !(v & EGL_SWAP_BEHAVIOR_PRESERVED_BIT));

	const char *client_ver = drv_eglQueryString(EGL_NO_DISPLAY, EGL_VERSION);
	assert(client_ver != NULL && strncmp(client_ver, "1.5", 3) == 0);
	assert(drv_eglQueryString(EGL_NO_DISPLAY, EGL_VENDOR) == NULL && drv_eglGetError() == EGL_BAD_DISPLAY);

	const char *egl_exts = drv_eglQueryString(dpy, EGL_EXTENSIONS);
	assert(egl_exts != NULL);
	assert(strstr(egl_exts, "EGL_ANDROID_image_native_buffer") != NULL);
	assert(strstr(egl_exts, "EGL_ANDROID_native_fence_sync") != NULL);
	assert(strstr(egl_exts, "EGL_KHR_fence_sync") != NULL);
	assert(strstr(egl_exts, "EGL_KHR_wait_sync") != NULL);
	assert(strstr(egl_exts, "EGL_KHR_swap_buffers_with_damage") != NULL);
	assert(strstr(egl_exts, "EGL_KHR_no_config_context") != NULL);
	assert(strstr(egl_exts, "EGL_KHR_surfaceless_context") != NULL);
	/* Must not advertise unsupported extensions. */
	assert(strstr(egl_exts, "EGL_EXT_protected_content") == NULL);
	assert(strstr(egl_exts, "EGL_KHR_partial_update") == NULL);

	/* Verify GL extension list consistency between glGetString, GL_NUM_EXTENSIONS, glGetStringi. */
	const EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLContext ctx = drv_eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ca);
	assert(ctx != EGL_NO_CONTEXT);
	assert(drv_eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx) == EGL_TRUE);

	const char *gl_exts = (const char *)drv_glGetString(GL_EXTENSIONS);
	assert(gl_exts != NULL);
	assert(strstr(gl_exts, "GL_OES_EGL_image") != NULL);
	assert(strstr(gl_exts, "GL_OES_EGL_image_external") != NULL);
	assert(strstr(gl_exts, "GL_OES_EGL_image_external_essl3") != NULL);
	assert(strstr(gl_exts, "GL_EXT_protected_textures") == NULL);

	GLint num_exts = 0;
	drv_glGetIntegerv(GL_NUM_EXTENSIONS, &num_exts);
	assert(num_exts > 0);
	int seen_img = 0, seen_ext = 0, seen_ext3 = 0;
	for (GLint i = 0; i < num_exts; i++) {
		const char *e = (const char *)drv_glGetStringi(GL_EXTENSIONS, (GLuint)i);
		assert(e != NULL && *e != '\0');
		if (!strcmp(e, "GL_OES_EGL_image")) seen_img++;
		if (!strcmp(e, "GL_OES_EGL_image_external")) seen_ext++;
		if (!strcmp(e, "GL_OES_EGL_image_external_essl3")) seen_ext3++;
	}
	assert(seen_img == 1 && seen_ext == 1 && seen_ext3 == 1);

	/* Debug callback must be a safe no-op. */
	drv_glDebugMessageCallback((const void *)(uintptr_t)0xdeadbeefULL, NULL);
	assert(drv_glGetError() == GL_NO_ERROR);

	assert(drv_eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) == EGL_TRUE);
	assert(drv_eglDestroyContext(dpy, ctx) == EGL_TRUE);
	puts("  [OK] configs, HWUI swap behavior & extension consistency");
}

/* 2. Orientation, 3-buffer ring, gl_FragCoord, dFdy, winding, scissor, viewport, readPixels */
static void test_orientation_and_fbo0_semantics(EGLDisplay dpy)
{
	const uint32_t W = 64, H = 48;
	EGLConfig cfg = choose_rgba8_ds_config(dpy, 0);
	const EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLContext ctx = drv_eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ca);
	assert(ctx != EGL_NO_CONTEXT);

	struct mock_native_window *mw = mock_win_create(W, H);
	EGLSurface surf = drv_eglCreateWindowSurface(dpy, cfg, &mw->base, NULL);
	assert(surf != EGL_NO_SURFACE);

	/* HWUI calls eglSurfaceAttrib(EGL_SWAP_BEHAVIOR, EGL_BUFFER_DESTROYED). */
	assert(drv_eglSurfaceAttrib(dpy, surf, EGL_SWAP_BEHAVIOR, EGL_BUFFER_DESTROYED) == EGL_TRUE);
	assert(drv_eglSurfaceAttrib(dpy, surf, EGL_SWAP_BEHAVIOR, EGL_BUFFER_PRESERVED) == EGL_FALSE);
	assert(drv_eglGetError() == EGL_BAD_MATCH);

	assert(drv_eglMakeCurrent(dpy, surf, surf, ctx) == EGL_TRUE);

	/* Verify default FBO queries report 0 and GL_BACK / GL_FRAMEBUFFER_DEFAULT. */
	GLint v = -1;
	drv_glGetIntegerv(GL_FRAMEBUFFER_BINDING, &v); assert(v == 0);
	drv_glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &v); assert(v == 0);
	const GLenum back = GL_BACK;
	drv_glDrawBuffers(1, &back);
	drv_glReadBuffer(GL_BACK);
	drv_glGetIntegerv(GL_DRAW_BUFFER0, &v); assert(v == GL_BACK);
	drv_glGetIntegerv(GL_READ_BUFFER, &v); assert(v == GL_BACK);
	drv_glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_BACK,
						  GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &v);
	assert(v == GL_FRAMEBUFFER_DEFAULT);
	drv_glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_DEPTH,
						  GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &v);
	assert(v == GL_FRAMEBUFFER_DEFAULT);
	drv_glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_STENCIL,
						  GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &v);
	assert(v == GL_FRAMEBUFFER_DEFAULT);
	assert(drv_glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
	assert(drv_glGetError() == GL_NO_ERROR);

	/* 2a. Four-quadrant orientation across 6 frames (rotating 3-buffer ring twice). */
	static const char *vs_basic =
		"#version 300 es\n"
		"in vec3 aPos;\n"
		"void main() { gl_Position = vec4(aPos, 1.0); }\n";
	static const char *fs_solid =
		"#version 300 es\n"
		"precision mediump float;\n"
		"uniform vec4 uColor;\n"
		"out vec4 oCol;\n"
		"void main() { oCol = uColor; }\n";
	GLuint prog_solid = link_program(vs_basic, fs_solid);
	GLint u_col = g_GetUniformLocation(prog_solid, "uColor");

	uint32_t *px = calloc((size_t)W * H, 4);
	uint32_t *gl_px = calloc((size_t)W * H, 4);
	uint64_t seen_ids[6] = { 0 };

	for (int f = 0; f < 6; f++) {
		drv_glUseProgram(prog_solid);
		g_ClearColor(0, 0, 0, 1);
		drv_glClear(GL_COLOR_BUFFER_BIT);
		/* Top-left (NDC x<0, y>0) = RED */
		g_Uniform4f(u_col, 1, 0, 0, 1);
		draw_quad_ndc(prog_solid, -1, 0, 0, 1, 0);
		/* Top-right (NDC x>0, y>0) = GREEN */
		g_Uniform4f(u_col, 0, 1, 0, 1);
		draw_quad_ndc(prog_solid, 0, 0, 1, 1, 0);
		/* Bottom-left (NDC x<0, y<0) = BLUE */
		g_Uniform4f(u_col, 0, 0, 1, 1);
		draw_quad_ndc(prog_solid, -1, -1, 0, 0, 0);
		/* Bottom-right (NDC x>0, y<0) = YELLOW */
		g_Uniform4f(u_col, 1, 1, 0, 1);
		draw_quad_ndc(prog_solid, 0, -1, 1, 0, 0);

		/* Verify glReadPixels is standard OpenGL bottom-up (row 0 = bottom). */
		drv_glReadPixels(0, 0, (GLsizei)W, (GLsizei)H, GL_RGBA, GL_UNSIGNED_BYTE, gl_px);
		assert(gl_px[4 * W + 4] == rgba(0, 0, 255, 255));		/* bottom-left BLUE */
		assert(gl_px[4 * W + (W - 5)] == rgba(255, 255, 0, 255));	/* bottom-right YELLOW */
		assert(gl_px[(H - 5) * W + 4] == rgba(255, 0, 0, 255));		/* top-left RED */
		assert(gl_px[(H - 5) * W + (W - 5)] == rgba(0, 255, 0, 255));	/* top-right GREEN */

		EGLint dmg[4] = { 0, 0, (EGLint)W, (EGLint)H };
		assert(drv_eglSwapBuffersWithDamageKHR(dpy, surf, dmg, 1) == EGL_TRUE);

		uint32_t qw = 0, qh = 0;
		uint64_t qid = mock_win_last_queued_id(mw, &qw, &qh);
		assert(qid != 0 && qw == W && qh == H);
		seen_ids[f] = qid;
		assert(mock_buf_read_pixels(qid, px, W, H) == 0);
		/* Queued Gralloc buffer is top-down (row 0 = top)! */
		assert(px[4 * W + 4] == rgba(255, 0, 0, 255));			/* top-left RED */
		assert(px[4 * W + (W - 5)] == rgba(0, 255, 0, 255));		/* top-right GREEN */
		assert(px[(H - 5) * W + 4] == rgba(0, 0, 255, 255));		/* bottom-left BLUE */
		assert(px[(H - 5) * W + (W - 5)] == rgba(255, 255, 0, 255));	/* bottom-right YELLOW */
	}
	/* Confirm triple-buffer ring actually rotated through 3 distinct buffers and wrapped. */
	assert(seen_ids[0] != seen_ids[1] && seen_ids[1] != seen_ids[2] && seen_ids[0] != seen_ids[2]);
	assert(seen_ids[3] == seen_ids[0] && seen_ids[4] == seen_ids[1] && seen_ids[5] == seen_ids[2]);

	/* 2b. gl_FragCoord.y and dFdy verification! */
	static const char *vs_vary =
		"#version 300 es\n"
		"in vec3 aPos;\n"
		"out float vUp;\n"
		"void main() { vUp = aPos.y * 0.5 + 0.5; gl_Position = vec4(aPos, 1.0); }\n";
	static const char *fs_fragcoord_dfdy =
		"#version 300 es\n"
		"precision highp float;\n"
		"uniform vec2 uSize;\n"
		"in float vUp;\n"
		"out vec4 oCol;\n"
		"void main() {\n"
		"    float fy = gl_FragCoord.y / uSize.y;\n"
		"    float dy = dFdy(gl_FragCoord.y);\n"
		"    float dv = dFdy(vUp);\n"
		"    float ok_dy = (dy > 0.5 && dv > 0.0) ? 1.0 : 0.0;\n"
		"    oCol = vec4(gl_FragCoord.x / uSize.x, fy, ok_dy, 1.0);\n"
		"}\n";
	GLuint prog_fc = link_program(vs_vary, fs_fragcoord_dfdy);
	drv_glUseProgram(prog_fc);
	g_Uniform2f(g_GetUniformLocation(prog_fc, "uSize"), (float)W, (float)H);
	draw_quad_ndc(prog_fc, -1, -1, 1, 1, 0);
	assert(drv_eglSwapBuffers(dpy, surf) == EGL_TRUE);
	uint64_t qid = mock_win_last_queued_id(mw, NULL, NULL);
	assert(mock_buf_read_pixels(qid, px, W, H) == 0);
	/* Row 0 (top) must have gl_FragCoord.y ≈ H (G ≈ 255) and dFdy > 0 (B = 255). */
	assert(px_near(px[0 * W + (W / 2)], rgba(128, 252, 255, 255), 8));
	/* Row H-1 (bottom) must have gl_FragCoord.y ≈ 0.5 (G ≈ 3) and dFdy > 0 (B = 255). */
	assert(px_near(px[(H - 1) * W + (W / 2)], rgba(128, 3, 255, 255), 8));

	/* 2c. Triangle winding order (GL_CCW + GL_CULL_FACE + gl_FrontFacing). */
	static const char *fs_facing =
		"#version 300 es\n"
		"precision mediump float;\n"
		"out vec4 oCol;\n"
		"void main() { oCol = gl_FrontFacing ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0); }\n";
	GLuint prog_face = link_program(vs_basic, fs_facing);
	drv_glUseProgram(prog_face);
	g_ClearColor(0, 0, 0, 1);
	drv_glClear(GL_COLOR_BUFFER_BIT);
	g_Enable(GL_CULL_FACE);
	g_CullFace(GL_BACK);
	g_FrontFace(GL_CCW);
	/* Left half: CCW triangle (front-facing -> GREEN). Right half: CW triangle (culled -> BLACK). */
	float tri_ccw[9] = { -0.9f, -0.8f, 0.0f, -0.1f, -0.8f, 0.0f, -0.5f, 0.8f, 0.0f };
	float tri_cw[9]  = {  0.1f, -0.8f, 0.0f,  0.5f,  0.8f, 0.0f,  0.9f, -0.8f, 0.0f };
	GLint floc = g_GetAttribLocation(prog_face, "aPos");
	g_EnableVertexAttribArray((GLuint)floc);
	g_VertexAttribPointer((GLuint)floc, 3, GL_FLOAT, 0, 0, tri_ccw);
	drv_glDrawArrays(GL_TRIANGLES, 0, 3);
	g_VertexAttribPointer((GLuint)floc, 3, GL_FLOAT, 0, 0, tri_cw);
	drv_glDrawArrays(GL_TRIANGLES, 0, 3);
	g_DisableVertexAttribArray((GLuint)floc);
	g_Disable(GL_CULL_FACE);
	assert(drv_eglSwapBuffers(dpy, surf) == EGL_TRUE);
	qid = mock_win_last_queued_id(mw, NULL, NULL);
	assert(mock_buf_read_pixels(qid, px, W, H) == 0);
	assert(px[(H / 2) * W + (W / 4)] == rgba(0, 255, 0, 255));		/* CCW visible + frontFacing */
	assert(px[(H / 2) * W + (3 * W / 4)] == rgba(0, 0, 0, 255));		/* CW culled */

	/* 2d. glViewport & glScissor lower-left OpenGL coordinates. */
	g_ClearColor(0, 0, 0, 1);
	drv_glClear(GL_COLOR_BUFFER_BIT);
	g_Enable(GL_SCISSOR_TEST);
	/* Lower-left 20x12 scissor box -> in top-down buffer this MUST land at rows [H-12..H-1], x [0..19]. */
	g_Scissor(0, 0, 20, 12);
	g_ClearColor(0, 1, 1, 1);
	drv_glClear(GL_COLOR_BUFFER_BIT);
	g_Disable(GL_SCISSOR_TEST);
	/* Viewport in upper-right quadrant: x=W/2, y=H/2, w=W/2, h=H/2 -> top-down rows [0..H/2-1], x [W/2..W-1]. */
	g_Viewport((GLint)(W / 2), (GLint)(H / 2), (GLsizei)(W / 2), (GLsizei)(H / 2));
	drv_glUseProgram(prog_solid);
	g_Uniform4f(u_col, 1, 0, 1, 1);
	draw_quad_ndc(prog_solid, -1, -1, 1, 1, 0);
	g_Viewport(0, 0, (GLsizei)W, (GLsizei)H);
	assert(drv_eglSwapBuffers(dpy, surf) == EGL_TRUE);
	qid = mock_win_last_queued_id(mw, NULL, NULL);
	assert(mock_buf_read_pixels(qid, px, W, H) == 0);
	assert(px[(H - 2) * W + 2] == rgba(0, 255, 255, 255));		/* lower-left scissor = CYAN */
	assert(px[2 * W + 2] == rgba(0, 0, 0, 255));			/* top-left untouched = BLACK */
	assert(px[2 * W + (W - 2)] == rgba(255, 0, 255, 255));		/* upper-right viewport = MAGENTA */
	assert(px[(H - 2) * W + (W - 2)] == rgba(0, 0, 0, 255));	/* lower-right untouched = BLACK */

	/* 2e. Depth & Stencil test on FBO 0, plus glInvalidateFramebuffer & glBlitFramebuffer. */
	g_ClearColor(0, 0, 0, 1);
	g_ClearDepthf(1.0f);
	g_ClearStencil(0);
	drv_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	g_Enable(GL_DEPTH_TEST);
	g_DepthFunc(GL_LESS);
	drv_glUseProgram(prog_solid);
	g_Uniform4f(u_col, 1, 0, 0, 1);
	draw_quad_ndc(prog_solid, -1, -1, 1, 1, 0.5f);  /* far RED */
	g_Uniform4f(u_col, 0, 1, 0, 1);
	draw_quad_ndc(prog_solid, -1, -1, 1, 1, -0.5f); /* near GREEN wins */
	g_Uniform4f(u_col, 0, 0, 1, 1);
	draw_quad_ndc(prog_solid, -1, -1, 1, 1, 0.8f);  /* farther BLUE loses */
	g_Disable(GL_DEPTH_TEST);

	g_Enable(GL_STENCIL_TEST);
	g_StencilMask(0xFF);
	g_StencilFunc(GL_ALWAYS, 1, 0xFF);
	g_StencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
	/* Write stencil=1 on left half */
	g_Uniform4f(u_col, 0, 1, 0, 1);
	draw_quad_ndc(prog_solid, -1, -1, 0, 1, 0.0f);
	/* Draw YELLOW only where stencil == 1 */
	g_StencilFunc(GL_EQUAL, 1, 0xFF);
	g_StencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
	g_Uniform4f(u_col, 1, 1, 0, 1);
	draw_quad_ndc(prog_solid, -1, -1, 1, 1, 0.0f);
	g_Disable(GL_STENCIL_TEST);

	/* Test glInvalidateFramebuffer / SubFramebuffer with default attachment enums. */
	const GLenum inv_att[2] = { GL_DEPTH, GL_STENCIL };
	drv_glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, inv_att);
	const GLenum inv_col = GL_COLOR;
	drv_glInvalidateSubFramebuffer(GL_FRAMEBUFFER, 1, &inv_col, 0, 0, 1, 1);
	assert(drv_glGetError() == GL_NO_ERROR);

	/* Test glBlitFramebuffer: FBO 0 -> user FBO, delete bound user FBO (reverts to FBO 0), then verify. */
	GLuint ufbo = 0, utex = 0;
	g_GenFramebuffers(1, &ufbo);
	g_GenTextures(1, &utex);
	drv_glBindTexture(GL_TEXTURE_2D, utex);
	drv_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)W, (GLsizei)H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	drv_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, ufbo);
	drv_glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, utex, 0);
	drv_glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
	drv_glBlitFramebuffer(0, 0, (GLint)W, (GLint)H, 0, 0, (GLint)W, (GLint)H, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	drv_glBindFramebuffer(GL_READ_FRAMEBUFFER, ufbo);
	drv_glReadPixels(0, 0, (GLsizei)W, (GLsizei)H, GL_RGBA, GL_UNSIGNED_BYTE, gl_px);
	assert(gl_px[(H / 2) * W + 4] == rgba(255, 255, 0, 255));		/* left = YELLOW (stencil passed) */
	assert(gl_px[(H / 2) * W + (W - 5)] == rgba(0, 255, 0, 255));		/* right = GREEN (depth passed) */
	/* Deleting currently bound user FBO MUST revert binding to virtual FBO 0 (not host 0). */
	drv_glDeleteFramebuffers(1, &ufbo);
	drv_glGetIntegerv(GL_FRAMEBUFFER_BINDING, &v); assert(v == 0);
	drv_glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &v); assert(v == 0);
	drv_glDeleteTextures(1, &utex);
	assert(drv_glGetError() == GL_NO_ERROR);

	assert(drv_eglSwapBuffers(dpy, surf) == EGL_TRUE);
	qid = mock_win_last_queued_id(mw, NULL, NULL);
	assert(mock_buf_read_pixels(qid, px, W, H) == 0);
	assert(px[(H / 2) * W + 4] == rgba(255, 255, 0, 255));
	assert(px[(H / 2) * W + (W - 5)] == rgba(0, 255, 0, 255));

	/* 2f. Dynamic window resize: 64x48 -> 96x32. */
	const uint32_t W2 = 96, H2 = 32;
	mock_win_resize(mw, W2, H2);
	EGLint qw_q = 0, qh_q = 0;
	assert(drv_eglQuerySurface(dpy, surf, EGL_WIDTH, &qw_q) == EGL_TRUE);
	assert(drv_eglQuerySurface(dpy, surf, EGL_HEIGHT, &qh_q) == EGL_TRUE);
	assert(qw_q == (EGLint)W2 && qh_q == (EGLint)H2);
	g_Viewport(0, 0, (GLsizei)W2, (GLsizei)H2);
	drv_glUseProgram(prog_solid);
	g_ClearColor(0, 0, 0, 1);
	drv_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	g_Uniform4f(u_col, 1, 0, 0, 1);
	draw_quad_ndc(prog_solid, -1, 0, 1, 1, 0);  /* top half RED */
	g_Uniform4f(u_col, 0, 0, 1, 1);
	draw_quad_ndc(prog_solid, -1, -1, 1, 0, 0); /* bottom half BLUE */
	assert(drv_eglSwapBuffers(dpy, surf) == EGL_TRUE);

	uint32_t rw = 0, rh = 0;
	qid = mock_win_last_queued_id(mw, &rw, &rh);
	assert(rw == W2 && rh == H2);
	uint32_t *px2 = calloc((size_t)W2 * H2, 4);
	assert(mock_buf_read_pixels(qid, px2, W2, H2) == 0);
	assert(px2[2 * W2 + (W2 - 3)] == rgba(255, 0, 0, 255));		/* top-right RED */
	assert(px2[(H2 - 3) * W2 + (W2 - 3)] == rgba(0, 0, 255, 255));	/* bottom-right BLUE */
	free(px2);

	drv_glDeleteProgram(prog_solid);
	drv_glDeleteProgram(prog_fc);
	drv_glDeleteProgram(prog_face);
	free(px);
	free(gl_px);
	assert(drv_eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) == EGL_TRUE);
	assert(drv_eglDestroySurface(dpy, surf) == EGL_TRUE);
	assert(drv_eglDestroyContext(dpy, ctx) == EGL_TRUE);
	mock_win_release(mw);
	puts("  [OK] orientation, 3-buffer ring, gl_FragCoord, dFdy, winding, scissor, depth/stencil, blit, resize");
}

/* 3. Multisampled default FBO 0 (4x MSAA resolve + Y-flip) */
static void test_msaa_window(EGLDisplay dpy)
{
	const uint32_t W = 32, H = 32;
	EGLConfig cfg = choose_rgba8_ds_config(dpy, 4);
	const EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLContext ctx = drv_eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ca);
	assert(ctx != EGL_NO_CONTEXT);

	struct mock_native_window *mw = mock_win_create(W, H);
	EGLSurface surf = drv_eglCreateWindowSurface(dpy, cfg, &mw->base, NULL);
	assert(surf != EGL_NO_SURFACE);
	assert(drv_eglMakeCurrent(dpy, surf, surf, ctx) == EGL_TRUE);

	GLint sb = 0, samples = 0;
	drv_glGetIntegerv(GL_SAMPLE_BUFFERS, &sb);
	drv_glGetIntegerv(GL_SAMPLES, &samples);
	assert(sb == 1 && samples >= 4);

	static const char *vs =
		"#version 300 es\n"
		"in vec3 aPos;\n"
		"void main() { gl_Position = vec4(aPos, 1.0); }\n";
	static const char *fs =
		"#version 300 es\n"
		"precision mediump float;\n"
		"out vec4 oCol;\n"
		"void main() { oCol = vec4(1.0, 1.0, 1.0, 1.0); }\n";
	GLuint prog = link_program(vs, fs);
	drv_glUseProgram(prog);
	g_ClearColor(0, 0, 0, 1);
	drv_glClear(GL_COLOR_BUFFER_BIT);
	/* Diagonal triangle splitting the image from top-left to bottom-right. */
	float tri[9] = { -1.0f, 1.0f, 0.0f, -1.0f, -1.0f, 0.0f, 1.0f, -1.0f, 0.0f };
	GLint loc = g_GetAttribLocation(prog, "aPos");
	g_EnableVertexAttribArray((GLuint)loc);
	g_VertexAttribPointer((GLuint)loc, 3, GL_FLOAT, 0, 0, tri);
	drv_glDrawArrays(GL_TRIANGLES, 0, 3);
	g_DisableVertexAttribArray((GLuint)loc);
	assert(drv_glGetError() == GL_NO_ERROR);
	assert(drv_eglSwapBuffers(dpy, surf) == EGL_TRUE);
	assert(drv_glGetError() == GL_NO_ERROR);

	uint64_t qid = mock_win_last_queued_id(mw, NULL, NULL);
	uint32_t *px = calloc((size_t)W * H, 4);
	assert(mock_buf_read_pixels(qid, px, W, H) == 0);
	/* Bottom-left corner is inside white triangle, top-right is black background. */
	assert(px[(H - 2) * W + 1] == rgba(255, 255, 255, 255));
	assert(px[1 * W + (W - 2)] == rgba(0, 0, 0, 255));
	/* Along diagonal, MSAA produces partial coverage grey pixels (0 < r < 255). */
	int blended = 0;
	for (uint32_t i = 0; i < W * H; i++) {
		uint8_t r = (uint8_t)(px[i] & 0xffu);
		if (r > 10 && r < 245)
			blended++;
	}
	assert(blended > 0);
	free(px);

	drv_glDeleteProgram(prog);
	assert(drv_eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) == EGL_TRUE);
	assert(drv_eglDestroySurface(dpy, surf) == EGL_TRUE);
	assert(drv_eglDestroyContext(dpy, ctx) == EGL_TRUE);
	mock_win_release(mw);
	puts("  [OK] 4x MSAA default FBO resolve + Y-flip");
}

/* 4. EGLImage from Gralloc: GL_TEXTURE_2D, user-FBO write, glTexSubImage2D, GL_TEXTURE_EXTERNAL_OES
 *    (both native and forced-emulated modes, ESSL 1.00 + ESSL 3.00 + dual-target same unit!) */
static void run_external_sampling_check(EGLDisplay dpy, EGLContext ctx, EGLSurface surf,
					struct mock_native_window *mw, EGLImageKHR img,
					uint32_t W, uint32_t H, int emulated)
{
	nx2_gles_set_force_emulate_external(emulated);

	/* 4a. ESSL 3.00 shader with comments, partial identifiers, split glShaderSource */
	static const char *vs_uv =
		"#version 300 es\n"
		"in vec3 aPos;\n"
		"out vec2 vUv;\n"
		"void main() {\n"
		"    /* Top of NDC (y=+1) maps to texel row 0 (v=0) in top-down Gralloc buffers. */\n"
		"    vUv = vec2(aPos.x * 0.5 + 0.5, 0.5 - aPos.y * 0.5);\n"
		"    gl_Position = vec4(aPos, 1.0);\n"
		"}\n";
	const char *fs3_parts[] = {
		"#version 300 es\n#exten",
		"sion GL_OES_EGL_image_external_essl3 : require\n"
		"precision mediump float;\n"
		"// comment: samplerExternalOES stays untouched\n"
		"uniform samp",
		"lerExternalOES uExtTex;\n"
		"in vec2 vUv;\n"
		"out vec4 oCol;\n"
		"void main() { float samplerExternalOES_gain = 1.0; oCol = texture(uExtTex, vUv) * samplerExternalOES_gain; }\n"
	};
	GLuint fs3 = 0;
	GLuint prog3 = link_program_multi(vs_uv, 3, fs3_parts, NULL, &fs3);

	/* In emulated mode, glGetShaderSource must return original source and glGetActiveUniform
	 * must report GL_SAMPLER_EXTERNAL_OES. */
	if (emulated) {
		GLint slen = 0;
		drv_glGetShaderiv(fs3, GL_SHADER_SOURCE_LENGTH, &slen);
		assert(slen > 32);
		char *got_src = calloc((size_t)slen + 1, 1);
		drv_glGetShaderSource(fs3, slen, NULL, got_src);
		assert(strstr(got_src, "uniform samplerExternalOES uExtTex;") != NULL);
		free(got_src);

		GLint nu = 0;
		g_GetProgramiv(prog3, GL_ACTIVE_UNIFORMS, &nu);
		int saw_ext_type = 0;
		for (GLint i = 0; i < nu; i++) {
			char uname[64] = "";
			GLsizei ulen = 0;
			GLint usize = 0;
			GLenum utype = 0;
			drv_glGetActiveUniform(prog3, (GLuint)i, sizeof(uname), &ulen, &usize, &utype, uname);
			if (strcmp(uname, "uExtTex") == 0) {
				assert(utype == GL_SAMPLER_EXTERNAL_OES);
				saw_ext_type = 1;
			}
		}
		assert(saw_ext_type == 1);
	}
	drv_glDeleteShader(fs3);

	/* Bind BOTH a solid-magenta GL_TEXTURE_2D and the 4-quadrant Gralloc GL_TEXTURE_EXTERNAL_OES
	 * on texture unit 0 simultaneously to verify target isolation! */
	GLuint tex_ext = 0, tex_2d = 0;
	g_GenTextures(1, &tex_ext);
	g_GenTextures(1, &tex_2d);
	drv_glActiveTexture(GL_TEXTURE0);
	drv_glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex_ext);
	drv_glEGLImageTargetTexture2DOES(GL_TEXTURE_EXTERNAL_OES, img);
	drv_glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	drv_glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	assert(drv_glGetError() == GL_NO_ERROR);

	uint32_t mag_px[4] = {
		rgba(255, 0, 255, 255), rgba(255, 0, 255, 255),
		rgba(255, 0, 255, 255), rgba(255, 0, 255, 255)
	};
	drv_glBindTexture(GL_TEXTURE_2D, tex_2d);
	drv_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, mag_px);
	drv_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	drv_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

	GLint b2d = 0, bext = 0;
	drv_glGetIntegerv(GL_TEXTURE_BINDING_2D, &b2d);
	drv_glGetIntegerv(GL_TEXTURE_BINDING_EXTERNAL_OES, &bext);
	assert((GLuint)b2d == tex_2d && (GLuint)bext == tex_ext);

	/* Draw using external sampler (must sample tex_ext even though tex_2d was bound last!). */
	drv_glUseProgram(prog3);
	drv_glUniform1i(g_GetUniformLocation(prog3, "uExtTex"), 0);
	draw_quad_ndc(prog3, -1, -1, 1, 1, 0);
	assert(drv_eglSwapBuffers(dpy, surf) == EGL_TRUE);

	uint32_t *out = calloc((size_t)W * H, 4);
	uint64_t qid = mock_win_last_queued_id(mw, NULL, NULL);
	assert(mock_buf_read_pixels(qid, out, W, H) == 0);
	assert(out[2 * W + 2] == rgba(255, 0, 0, 255));			/* top-left RED */
	assert(out[2 * W + (W - 3)] == rgba(0, 255, 0, 255));		/* top-right GREEN */
	assert(out[(H - 3) * W + 2] == rgba(0, 0, 255, 255));		/* bottom-left BLUE */
	assert(out[(H - 3) * W + (W - 3)] == rgba(255, 255, 0, 255));	/* bottom-right YELLOW */

	/* Now draw with ESSL 1.00 samplerExternalOES shader too. */
	static const char *vs1 =
		"attribute vec3 aPos;\n"
		"varying vec2 vUv;\n"
		"void main() { vUv = vec2(aPos.x * 0.5 + 0.5, 0.5 - aPos.y * 0.5); gl_Position = vec4(aPos, 1.0); }\n";
	static const char *fs1 =
		"#extension GL_OES_EGL_image_external : require\n"
		"precision mediump float;\n"
		"uniform samplerExternalOES sExt;\n"
		"varying vec2 vUv;\n"
		"void main() { gl_FragColor = texture2D(sExt, vUv); }\n";
	GLuint prog1 = link_program(vs1, fs1);
	drv_glUseProgram(prog1);
	drv_glUniform1i(g_GetUniformLocation(prog1, "sExt"), 0);
	draw_quad_ndc(prog1, -1, -1, 1, 1, 0);
	assert(drv_eglSwapBuffers(dpy, surf) == EGL_TRUE);
	qid = mock_win_last_queued_id(mw, NULL, NULL);
	assert(mock_buf_read_pixels(qid, out, W, H) == 0);
	assert(out[2 * W + 2] == rgba(255, 0, 0, 255));
	assert(out[(H - 3) * W + (W - 3)] == rgba(255, 255, 0, 255));

	/* Also verify regular sampler2D shader still samples tex_2d (MAGENTA) on unit 0! */
	static const char *fs2d =
		"#version 300 es\n"
		"precision mediump float;\n"
		"uniform sampler2D uTex2D;\n"
		"in vec2 vUv;\n"
		"out vec4 oCol;\n"
		"void main() { oCol = texture(uTex2D, vUv); }\n";
	GLuint prog2d = link_program(vs_uv, fs2d);
	drv_glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex_ext); /* bind external last */
	drv_glUseProgram(prog2d);
	drv_glUniform1i(g_GetUniformLocation(prog2d, "uTex2D"), 0);
	draw_quad_ndc(prog2d, -1, -1, 1, 1, 0);
	assert(drv_eglSwapBuffers(dpy, surf) == EGL_TRUE);
	qid = mock_win_last_queued_id(mw, NULL, NULL);
	assert(mock_buf_read_pixels(qid, out, W, H) == 0);
	assert(out[(H / 2) * W + (W / 2)] == rgba(255, 0, 255, 255));

	free(out);
	drv_glDeleteProgram(prog3);
	drv_glDeleteProgram(prog1);
	drv_glDeleteProgram(prog2d);
	drv_glDeleteTextures(1, &tex_ext);
	drv_glDeleteTextures(1, &tex_2d);
	(void)ctx;
	nx2_gles_set_force_emulate_external(0);
}

static void test_egl_image_and_external_textures(EGLDisplay dpy)
{
	const uint32_t W = 32, H = 32;
	EGLConfig cfg = choose_rgba8_ds_config(dpy, 0);
	const EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLContext ctx = drv_eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ca);
	struct mock_native_window *mw = mock_win_create(W, H);
	EGLSurface surf = drv_eglCreateWindowSurface(dpy, cfg, &mw->base, NULL);
	assert(drv_eglMakeCurrent(dpy, surf, surf, ctx) == EGL_TRUE);

	/* Allocate standalone Gralloc buffer and write 4-quadrant CPU pixels (row 0 = top). */
	uint64_t bid = 0;
	int bfd = mock_buf_alloc(W, H, NX2P_FMT_RGBA_8888, &bid);
	assert(bfd >= 0 && bid != 0);
	uint32_t *cpu_pat = calloc((size_t)W * H, 4);
	for (uint32_t y = 0; y < H; y++) {
		for (uint32_t x = 0; x < W; x++) {
			if (y < H / 2 && x < W / 2) cpu_pat[y * W + x] = rgba(255, 0, 0, 255);
			else if (y < H / 2) cpu_pat[y * W + x] = rgba(0, 255, 0, 255);
			else if (x < W / 2) cpu_pat[y * W + x] = rgba(0, 0, 255, 255);
			else cpu_pat[y * W + x] = rgba(255, 255, 0, 255);
		}
	}
	assert(mock_buf_write_cpu(bid, cpu_pat, W, H) == 0);

	struct {
		struct nx2_native_handle hdr;
		int fd;
	} hstore = {
		.hdr = { .version = (int)sizeof(struct nx2_native_handle), .numFds = 1, .numInts = 0 },
		.fd = bfd
	};
	struct nx2_native_buffer nbuf;
	memset(&nbuf, 0, sizeof(nbuf));
	nbuf.common.magic = (int)NX2_BUF_MAGIC;
	nbuf.common.version = (int)sizeof(nbuf);
	nbuf.width = (int)W;
	nbuf.height = (int)H;
	nbuf.stride = (int)W;
	nbuf.format = NX2P_FMT_RGBA_8888;
	nbuf.layerCount = 1;
	nbuf.handle = &hstore.hdr;

	EGLint img_attrs[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
	EGLImageKHR img = drv_eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID,
						(EGLClientBuffer)&nbuf, img_attrs);
	assert(img != EGL_NO_IMAGE_KHR);

	/* Test external texture sampling in BOTH native mode and forced-emulated mode! */
	run_external_sampling_check(dpy, ctx, surf, mw, img, W, H, 0);
	run_external_sampling_check(dpy, ctx, surf, mw, img, W, H, 1);

	/* Test SurfaceFlinger RenderEngine pattern: bind EGLImage to GL_TEXTURE_2D -> FBO -> render -> flush. */
	uint64_t out_bid = 0;
	int out_fd = mock_buf_alloc(W, H, NX2P_FMT_RGBA_8888, &out_bid);
	hstore.fd = out_fd;
	EGLImageKHR out_img = drv_eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID,
						    (EGLClientBuffer)&nbuf, img_attrs);
	assert(out_img != EGL_NO_IMAGE_KHR);

	GLuint dst_tex = 0, dst_fbo = 0;
	g_GenTextures(1, &dst_tex);
	g_GenFramebuffers(1, &dst_fbo);
	drv_glBindTexture(GL_TEXTURE_2D, dst_tex);
	drv_glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, out_img);
	drv_glBindFramebuffer(GL_FRAMEBUFFER, dst_fbo);
	drv_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst_tex, 0);
	assert(drv_glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
	g_ClearColor(0.0f, 1.0f, 1.0f, 1.0f);
	drv_glClear(GL_COLOR_BUFFER_BIT);
	drv_glFlush();

	struct mock_buf_stats st;
	assert(mock_buf_get_stats(out_bid, &st) == 0);
	assert(st.gpu_begin_writes >= 1 && st.gpu_end_writes >= 1);
	uint32_t *verify = calloc((size_t)W * H, 4);
	assert(mock_buf_read_pixels(out_bid, verify, W, H) == 0);
	assert(verify[0] == rgba(0, 255, 255, 255));

	/* Test HWUI HardwareBitmapUploader pattern: glTexSubImage2D into EGLImage texture! */
	for (uint32_t i = 0; i < W * H; i++)
		cpu_pat[i] = rgba(0x12, 0x34, 0x56, 0xFF);
	drv_glBindFramebuffer(GL_FRAMEBUFFER, 0);
	drv_glBindTexture(GL_TEXTURE_2D, dst_tex);
	drv_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei)W, (GLsizei)H, GL_RGBA, GL_UNSIGNED_BYTE, cpu_pat);
	drv_glFinish();
	assert(mock_buf_read_pixels(out_bid, verify, W, H) == 0);
	assert(verify[5 * W + 7] == rgba(0x12, 0x34, 0x56, 0xFF));

	free(verify);
	free(cpu_pat);
	drv_glDeleteFramebuffers(1, &dst_fbo);
	drv_glDeleteTextures(1, &dst_tex);
	assert(drv_eglDestroyImageKHR(dpy, img) == EGL_TRUE);
	assert(drv_eglDestroyImageKHR(dpy, out_img) == EGL_TRUE);
	mock_buf_close_fd(bfd);
	mock_buf_close_fd(out_fd);

	assert(drv_eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) == EGL_TRUE);
	assert(drv_eglDestroySurface(dpy, surf) == EGL_TRUE);
	assert(drv_eglDestroyContext(dpy, ctx) == EGL_TRUE);
	mock_win_release(mw);
	puts("  [OK] EGLImage (2D, FBO write, TexSubImage2D, EXTERNAL_OES native & emulated)");
}

/* 5. Fences: EGL_KHR_fence_sync, EGL_KHR_wait_sync, EGL_ANDROID_native_fence_sync */
static void *signal_efd_thread(void *arg)
{
	int fd = *(int *)arg;
	usleep(15000);
	uint64_t one = 1;
	ssize_t r = write(fd, &one, sizeof(one));
	assert(r == (ssize_t)sizeof(one));
	return NULL;
}

static void test_fences(EGLDisplay dpy)
{
	const EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLContext ctx = drv_eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ca);
	assert(drv_eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx) == EGL_TRUE);

	/* 5a. Standard EGL_KHR_fence_sync + EGL_KHR_wait_sync */
	EGLSyncKHR fsync = drv_eglCreateSyncKHR(dpy, EGL_SYNC_FENCE, NULL);
	assert(fsync != EGL_NO_SYNC_KHR);
	assert(drv_eglWaitSyncKHR(dpy, fsync, 0) == EGL_TRUE);
	assert(drv_eglClientWaitSyncKHR(dpy, fsync, EGL_SYNC_FLUSH_COMMANDS_BIT, EGL_FOREVER) == EGL_CONDITION_SATISFIED);
	EGLint status = 0;
	assert(drv_eglGetSyncAttribKHR(dpy, fsync, EGL_SYNC_STATUS, &status) == EGL_TRUE);
	assert(status == EGL_SIGNALED);
	assert(drv_eglDestroySyncKHR(dpy, fsync) == EGL_TRUE);

	/* 5b. Export native fence FD */
	EGLSyncKHR nexp = drv_eglCreateSyncKHR(dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL);
	assert(nexp != EGL_NO_SYNC_KHR);
	drv_glFlush();
	int exp_fd = drv_eglDupNativeFenceFDANDROID(dpy, nexp);
	int sw_sync = open("/sys/kernel/debug/sync/sw_sync", O_RDWR | O_CLOEXEC);
	if (sw_sync < 0)
		sw_sync = open("/dev/sw_sync", O_RDWR | O_CLOEXEC);
	if (sw_sync >= 0) {
		struct sync_file_info info = { 0 };
		struct pollfd pfd = { .fd = exp_fd, .events = POLLIN, .revents = 0 };
		assert(exp_fd >= 0);
		assert(poll(&pfd, 1, 1000) == 1 && (pfd.revents & POLLIN));
		assert(ioctl(exp_fd, SYNC_IOC_FILE_INFO, &info) == 0 && info.status == 1);   /* the real thing, signaled */
		close(exp_fd);
		close(sw_sync);
	} else {   /* a PC without rights to it: none, and it is said - never some other descriptor */
		assert(exp_fd == EGL_NO_NATIVE_FENCE_FD_ANDROID && drv_eglGetError() == EGL_BAD_ALLOC);
	}
	assert(drv_eglDestroySyncKHR(dpy, nexp) == EGL_TRUE);

	/* 5c. Import unsignaled native fence FD and verify real blocking wait */
	int efd = eventfd(0, EFD_CLOEXEC);
	assert(efd >= 0);
	int dup_for_signal = dup(efd);
	assert(dup_for_signal >= 0);
	EGLint imp_attrs[] = { EGL_SYNC_NATIVE_FENCE_FD_ANDROID, efd, EGL_NONE };
	EGLSyncKHR nimp = drv_eglCreateSyncKHR(dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, imp_attrs);
	assert(nimp != EGL_NO_SYNC_KHR);

	/* Must time out immediately before signal thread writes. */
	assert(drv_eglClientWaitSyncKHR(dpy, nimp, 0, 0) == EGL_TIMEOUT_EXPIRED);
	assert(drv_eglGetSyncAttribKHR(dpy, nimp, EGL_SYNC_STATUS, &status) == EGL_TRUE);
	assert(status == EGL_UNSIGNALED);

	pthread_t th;
	assert(pthread_create(&th, NULL, signal_efd_thread, &dup_for_signal) == 0);
	assert(drv_eglWaitSyncKHR(dpy, nimp, 0) == EGL_TRUE);
	assert(drv_eglGetSyncAttribKHR(dpy, nimp, EGL_SYNC_STATUS, &status) == EGL_TRUE);
	assert(status == EGL_SIGNALED);
	pthread_join(th, NULL);
	close(dup_for_signal);
	assert(drv_eglDestroySyncKHR(dpy, nimp) == EGL_TRUE);

	/* 5d. Acquire fence injected on ANativeWindow::dequeueBuffer */
	EGLConfig cfg = choose_rgba8_ds_config(dpy, 0);
	struct mock_native_window *mw = mock_win_create(16, 16);
	EGLSurface surf = drv_eglCreateWindowSurface(dpy, cfg, &mw->base, NULL);
	int afd = eventfd(0, EFD_CLOEXEC);
	int afd_sig = dup(afd);
	mock_win_inject_acquire_fence(mw, afd);
	assert(pthread_create(&th, NULL, signal_efd_thread, &afd_sig) == 0);
	assert(drv_eglMakeCurrent(dpy, surf, surf, ctx) == EGL_TRUE);
	pthread_join(th, NULL);
	close(afd_sig);

	assert(drv_eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) == EGL_TRUE);
	assert(drv_eglDestroySurface(dpy, surf) == EGL_TRUE);
	assert(drv_eglDestroyContext(dpy, ctx) == EGL_TRUE);
	mock_win_release(mw);
	puts("  [OK] fences (KHR_fence_sync, KHR_wait_sync, ANDROID_native_fence_sync, dequeue acquire fence)");
}

/* 6. Multi-thread one-context-per-thread, concurrent rendering, thread-exit cleanup, deferred destroy */
struct mt_args {
	EGLDisplay dpy;
	EGLContext foreign_ctx;
	EGLSurface foreign_surf;
	int result_ok;
};

static void *mt_worker(void *arg)
{
	struct mt_args *a = (struct mt_args *)arg;
	EGLConfig cfg = choose_rgba8_ds_config(a->dpy, 0);
	const EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLContext own_ctx = drv_eglCreateContext(a->dpy, cfg, EGL_NO_CONTEXT, ca);
	assert(own_ctx != EGL_NO_CONTEXT);

	/* Binding a context or surface already current on main thread MUST fail with EGL_BAD_ACCESS. */
	assert(drv_eglMakeCurrent(a->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, a->foreign_ctx) == EGL_FALSE);
	assert(drv_eglGetError() == EGL_BAD_ACCESS);
	assert(drv_eglMakeCurrent(a->dpy, a->foreign_surf, a->foreign_surf, own_ctx) == EGL_FALSE);
	assert(drv_eglGetError() == EGL_BAD_ACCESS);

	/* Own surface + own context renders GREEN cleanly in parallel with main thread. */
	struct mock_native_window *mw = mock_win_create(24, 24);
	EGLSurface own_surf = drv_eglCreateWindowSurface(a->dpy, cfg, &mw->base, NULL);
	assert(drv_eglMakeCurrent(a->dpy, own_surf, own_surf, own_ctx) == EGL_TRUE);
	g_ClearColor(0.0f, 1.0f, 0.0f, 1.0f);
	drv_glClear(GL_COLOR_BUFFER_BIT);
	assert(drv_eglSwapBuffers(a->dpy, own_surf) == EGL_TRUE);

	uint64_t qid = mock_win_last_queued_id(mw, NULL, NULL);
	uint32_t px[24 * 24];
	assert(mock_buf_read_pixels(qid, px, 24, 24) == 0);
	assert(px[0] == rgba(0, 255, 0, 255));

	/* Destroy surface & context while still current, then exit thread WITHOUT eglReleaseThread:
	 * pthread_key destructor must cleanly unbind and free both without leaks! */
	assert(drv_eglDestroySurface(a->dpy, own_surf) == EGL_TRUE);
	assert(drv_eglDestroyContext(a->dpy, own_ctx) == EGL_TRUE);
	mock_win_release(mw);
	a->result_ok = 1;
	return NULL;
}

static void test_multithread_and_lifecycle(EGLDisplay dpy)
{
	EGLConfig cfg = choose_rgba8_ds_config(dpy, 0);
	const EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLContext ctx = drv_eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ca);
	struct mock_native_window *mw = mock_win_create(24, 24);
	EGLSurface surf = drv_eglCreateWindowSurface(dpy, cfg, &mw->base, NULL);
	assert(drv_eglMakeCurrent(dpy, surf, surf, ctx) == EGL_TRUE);
	g_ClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	drv_glClear(GL_COLOR_BUFFER_BIT);

	struct mt_args args = { .dpy = dpy, .foreign_ctx = ctx, .foreign_surf = surf, .result_ok = 0 };
	pthread_t th;
	assert(pthread_create(&th, NULL, mt_worker, &args) == 0);
	pthread_join(th, NULL);
	assert(args.result_ok == 1);

	/* Main thread surface unaffected by worker thread -> still RED. */
	assert(drv_eglSwapBuffers(dpy, surf) == EGL_TRUE);
	uint64_t qid = mock_win_last_queued_id(mw, NULL, NULL);
	uint32_t px[24 * 24];
	assert(mock_buf_read_pixels(qid, px, 24, 24) == 0);
	assert(px[0] == rgba(255, 0, 0, 255));

	/* Dequeue a buffer via querySurface, then destroy surface without swapping -> cancelBuffer called! */
	EGLint w = 0;
	assert(drv_eglQuerySurface(dpy, surf, EGL_WIDTH, &w) == EGL_TRUE && w == 24);
	int prev_cancels = mw->cancel_count;
	assert(drv_eglDestroySurface(dpy, surf) == EGL_TRUE);
	assert(drv_eglReleaseThread() == EGL_TRUE);
	assert(mw->cancel_count == prev_cancels + 1);
	assert(drv_eglDestroyContext(dpy, ctx) == EGL_TRUE);
	mock_win_release(mw);

	/* Terminate + double terminate + re-initialize cycle. */
	assert(drv_eglTerminate(dpy) == EGL_TRUE);
	assert(drv_eglTerminate(dpy) == EGL_TRUE);
	EGLint maj = 0, min = 0;
	assert(drv_eglInitialize(dpy, &maj, &min) == EGL_TRUE && maj == 1 && min == 5);
	puts("  [OK] multi-thread isolation, thread-exit cleanup, cancelBuffer & terminate lifecycle");
}

int main(void)
{
	assert(mock_host_init() == 0);
	EGLDisplay dpy = drv_eglGetPlatformDisplay(EGL_PLATFORM_ANDROID_KHR, EGL_DEFAULT_DISPLAY, NULL);
	assert(dpy != EGL_NO_DISPLAY);
	EGLint maj = 0, min = 0;
	assert(drv_eglInitialize(dpy, &maj, &min) == EGL_TRUE);
	assert(maj == 1 && min == 5);
	assert(drv_eglBindAPI(EGL_OPENGL_ES_API) == EGL_TRUE);
	assert(drv_eglQueryAPI() == EGL_OPENGL_ES_API);
	load_gl_procs();

	test_configs_and_extensions(dpy);
	test_orientation_and_fbo0_semantics(dpy);
	test_msaa_window(dpy);
	test_egl_image_and_external_textures(dpy);
	test_fences(dpy);
	test_multithread_and_lifecycle(dpy);

	assert(drv_eglReleaseThread() == EGL_TRUE);
	assert(drv_eglTerminate(dpy) == EGL_TRUE);
	assert(mock_buf_live_fds() == 0);
	assert(mock_buf_live_count() == 0);
	mock_host_fini();
	puts("ALL EGL/GLES PIXEL & CONFORMANCE TESTS PASSED");
	return 0;
}
