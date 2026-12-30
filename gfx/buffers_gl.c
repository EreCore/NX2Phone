/* SPDX-License-Identifier: GPL-2.0-or-later
 * Dedicated GL service/presenter backend for gfx/buffers.c (WP32).
 * Supports Mesa EGL_PLATFORM=surfaceless on PC and OunceVK-GL on Switch 2,
 * with clean runtime fallback when EGL_KHR_image_base is unavailable.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "buffers.h"
#include "buffers_os.h"
#include "../diag/include/nx2diag.h"
#include "../diag/include/nx2p_log.h"
#include "yuv.h"

extern void *nx2h_gpu_symbol(const char *name) __attribute__((weak));   /* tests of the buffers alone have no host */

#ifdef NX2P_BUF_WITH_GL

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

typedef void *(*nx2_egl_acquire_fn)(int *maj, int *min);
typedef void (*nx2_egl_release_fn)(void);

extern int nx2h_egl_reap(void) __attribute__((weak));
/* Only the display thread starts, reaps and stops the one shared backend. */
static struct nx2_gl_backend *shared_backend;

struct gl_cmd {
	void (*cleanup)(void *);
	void *arg;
	enum nx2_gl_op_kind kind;
	int done;
	int rc;
	struct nx2_gl_buf_res *res;
	uint32_t w, h, fmt, stride;
	const void *cpu_const;
	void *cpu_rw;
	int flag;
	int want_image;
	void *sync_in;
	void *img_out;
	uint64_t time_ns;
};

struct nx2_gl_backend {
	EGLDisplay dpy;
	EGLContext ctx;
	EGLSurface surf;
	int owns_egl_init;
	int used_external_dpy;
	int headless;
	int has_egl_image;
	int has_khr_fence;
	int has_surfaceless;
	int using_fallback;
	int share;		/* no EGLImage: all contexts belong to the group of ctx */

	PFNEGLCREATEIMAGEKHRPROC create_image;
	PFNEGLDESTROYIMAGEKHRPROC destroy_image;
	PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_target_tex2d;
	PFNEGLCREATESYNCKHRPROC create_sync;
	PFNEGLDESTROYSYNCKHRPROC destroy_sync;
	PFNEGLCLIENTWAITSYNCKHRPROC client_wait_sync;

	GLuint prog;
	GLuint vao;
	GLuint vbo;
	GLuint copy_fbo;
	GLuint scr_fbo;
	GLuint scr_tex;
	GLuint upload_tex;
	GLuint sampler;
	GLuint shown_tex;	/* what the last picture was drawn from */
	GLint dim_at;
	float dim;
	uint32_t scr_w;
	uint32_t scr_h;
	uint32_t upload_w;
	uint32_t upload_h;
	uint8_t *read_tmp;
	size_t read_tmp_bytes;
	uint8_t *rgba;		/* the picture of a video on its way into a texture */
	size_t rgba_bytes;

	nx2b_mutex_t exec_lock;
	nx2b_mutex_t cmd_lock;
	nx2b_cond_t cmd_cv;
	nx2b_cond_t done_cv;
	nx2b_thread_t thread;
	int thread_up;
	int takes_commands;
	struct gl_cmd *cur;
	int start_status;
	int start_done;
};

static int has_ext(const char *list, const char *ext)
{
	if (!list || !ext || !*ext)
		return 0;
	size_t n = strlen(ext);
	const char *p = list;
	while ((p = strstr(p, ext)) != NULL) {
		if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == '\0'))
			return 1;
		p += n;
	}
	return 0;
}

static GLuint compile_shader(GLenum type, const char *src)
{
	GLuint s = glCreateShader(type);
	if (!s)
		return 0;
	glShaderSource(s, 1, &src, NULL);
	glCompileShader(s);
	GLint ok = 0;
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		glDeleteShader(s);
		return 0;
	}
	return s;
}

static int setup_presenter_pipeline(struct nx2_gl_backend *g, int headless)
{
	/* Match gpu_ouncevk.c vertex mapping so row 0 in memory appears at top of screen. */
	static const char vs_src[] =
		"#version 300 es\n"
		"layout(location = 0) in vec2 p;\n"
		"out vec2 uv;\n"
		"void main() { uv = vec2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5); gl_Position = vec4(p, 0.0, 1.0); }\n";
	static const char fs_src[] =
		"#version 300 es\n"
		"precision mediump float;\n"
		"in vec2 uv;\n"
		"uniform sampler2D t;\n"
		"uniform float dim;\n"
		"out vec4 c;\n"
		"void main() { c = vec4(texture(t, uv).rgb * dim, 1.0); }\n";
	static const GLfloat quad[] = { -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };

	GLuint vs = compile_shader(GL_VERTEX_SHADER, vs_src);
	GLuint fs = compile_shader(GL_FRAGMENT_SHADER, fs_src);
	if (!vs || !fs) {
		if (vs) glDeleteShader(vs);
		if (fs) glDeleteShader(fs);
		return -1;
	}
	g->prog = glCreateProgram();
	glAttachShader(g->prog, vs);
	glAttachShader(g->prog, fs);
	glLinkProgram(g->prog);
	glDeleteShader(vs);
	glDeleteShader(fs);

	GLint linked = 0;
	glGetProgramiv(g->prog, GL_LINK_STATUS, &linked);
	if (!linked)
		return -1;

	glUseProgram(g->prog);
	glUniform1i(glGetUniformLocation(g->prog, "t"), 0);
	g->dim_at = glGetUniformLocation(g->prog, "dim");
	g->dim = 1.0f;

	glGenVertexArrays(1, &g->vao);
	glBindVertexArray(g->vao);
	glGenBuffers(1, &g->vbo);
	glBindBuffer(GL_ARRAY_BUFFER, g->vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
	glBindVertexArray(0);

	glGenFramebuffers(1, &g->copy_fbo);
	glGenTextures(1, &g->upload_tex);
	glBindTexture(GL_TEXTURE_2D, g->upload_tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

	/* Guests set filters on the buffers' textures; the screen has its own. */
	glGenSamplers(1, &g->sampler);
	glSamplerParameteri(g->sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glSamplerParameteri(g->sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glSamplerParameteri(g->sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glSamplerParameteri(g->sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glBindSampler(0, g->sampler);

	if (headless) {
		g->scr_w = NX2P_SCR_DEFAULT_W;
		g->scr_h = NX2P_SCR_DEFAULT_H;
		glGenTextures(1, &g->scr_tex);
		glBindTexture(GL_TEXTURE_2D, g->scr_tex);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)g->scr_w, (GLsizei)g->scr_h,
			     0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		glGenFramebuffers(1, &g->scr_fbo);
		glBindFramebuffer(GL_FRAMEBUFFER, g->scr_fbo);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
				       GL_TEXTURE_2D, g->scr_tex, 0);
		if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
			return -1;
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
	}
	glBindTexture(GL_TEXTURE_2D, 0);
	return glGetError() == GL_NO_ERROR ? 0 : -1;
}

static void consume_sync(struct nx2_gl_backend *g, void *sync_ptr)
{
	if (!sync_ptr)
		return;
	if (g->share) {
		GLsync s = (GLsync)sync_ptr;
		/* Keep glClientWaitSync even on present so Mesa Zink / OunceVK NVK retires
		 * producer batches and releases GPU segments cleanly every frame (glWaitSync
		 * alone caused pending-release accumulation + GL 0x505 in run 0043). */
		GLenum r = glClientWaitSync(s, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ULL);
		if (r != GL_ALREADY_SIGNALED && r != GL_CONDITION_SATISFIED)
			NX2_LOGE(GFX, 16421, "buffers: waiting for a drawing ended with %#x, the picture may be incomplete", (unsigned)r);
		glDeleteSync(s);
		return;
	}
	EGLSyncKHR sync = (EGLSyncKHR)sync_ptr;
	if (g->client_wait_sync && g->destroy_sync && g->dpy != EGL_NO_DISPLAY) {
		EGLint r = g->client_wait_sync(g->dpy, sync, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR,
					       1000000000ULL);
		if (r != EGL_CONDITION_SATISFIED_KHR)
			NX2_LOGE(GFX, 16421, "buffers: waiting for a drawing ended with %#x, the picture may be incomplete", (unsigned)r);
		(void)g->destroy_sync(g->dpy, sync);
	}
}

/* How GL names a buffer's format. BLOB is no picture. What the decoders of
 * videos write is converted on its way into the texture (yuv.c), as the driver
 * of a phone does it for an external texture. Until 0.1.0 it was refused, and
 * SurfaceFlinger ended with the first video, and with it the whole phone. */
static const struct tex_format {
	uint32_t fmt;
	GLenum internal, format, type;
	uint32_t bytes;		/* of a pixel */
	int direct;		/* glReadPixels() gives the buffer's own layout */
} tex_formats[] = {
	{ NX2P_FMT_RGBA_8888, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4, 1 },
	{ NX2P_FMT_RGBX_8888, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4, 1 },
	{ NX2P_FMT_BGRA_8888, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4, 0 },
	{ NX2P_FMT_RGB_565, GL_RGB565, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 2, 0 },
	{ NX2P_FMT_RGBA_1010102, GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, 4, 1 },
	{ NX2P_FMT_RGBA_FP16, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, 8, 1 },
	{ NX2P_FMT_R_8, GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1, 1 },
	{ NX2P_FMT_YV12, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4, 0 },
	{ NX2P_FMT_YCBCR_420_888, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4, 0 },
};

static const struct tex_format *tex_format_of(uint32_t fmt)
{
	for (size_t i = 0; i < sizeof(tex_formats) / sizeof(*tex_formats); i++)
		if (tex_formats[i].fmt == fmt)
			return &tex_formats[i];
	NX2_LOGE(GFX, 16423, "buffers: format %#x cannot be a texture", fmt);
	return NULL;
}

static uint32_t swap_red_blue(uint32_t p)
{
	return (p & 0xFF00FF00U) | ((p & 0x00FF0000U) >> 16) | ((p & 0x000000FFU) << 16);
}

static int gl_result(const char *what, uint32_t fmt)
{
	GLenum e = glGetError();
	if (e == GL_NO_ERROR)
		return 0;
	NX2_LOGE(GFX, 16424, "buffers: %s, format %#x: GL %#x", what, fmt, (unsigned)e);
	return e == GL_OUT_OF_MEMORY ? -ENOMEM : -EIO;
}

/* The pixels (NULL: none yet) into the texture, with new storage or into the old one. */
static int upload_cpu_to_tex(struct nx2_gl_backend *g, GLuint tex, uint32_t w, uint32_t h, uint32_t fmt,
			     uint32_t stride, const void *cpu_pixels, int alloc_storage)
{
	const struct tex_format *f = tex_format_of(fmt);
	uint32_t *tmp = NULL;
	struct nx2_yuv yuv;
	if (!f)
		return -ENOTSUP;
	if (fmt == NX2P_FMT_BGRA_8888 && cpu_pixels) {
		const uint32_t *src = (const uint32_t *)cpu_pixels;
		tmp = (uint32_t *)malloc((size_t)w * h * 4U);
		if (!tmp)
			return -ENOMEM;
		for (uint32_t y = 0; y < h; y++)
			for (uint32_t x = 0; x < w; x++)
				tmp[(size_t)y * w + x] = swap_red_blue(src[(size_t)y * stride + x]);
		cpu_pixels = tmp;
		stride = w;
	} else if (cpu_pixels && !nx2_yuv_layout(&yuv, fmt, w, h, stride, cpu_pixels)) {
		const size_t need = (size_t)w * h * 4U;
		if (g->rgba_bytes < need) {
			free(g->rgba);
			g->rgba = malloc(need);
			g->rgba_bytes = g->rgba ? need : 0;
		}
		if (!g->rgba)
			return -ENOMEM;
		nx2_yuv_to_rgba(&yuv, w, h, g->rgba, (size_t)w * 4U);
		cpu_pixels = g->rgba;
		stride = w;
	}
	glBindTexture(GL_TEXTURE_2D, tex);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, (GLint)stride);
	if (alloc_storage)
		glTexImage2D(GL_TEXTURE_2D, 0, (GLint)f->internal, (GLsizei)w, (GLsizei)h, 0, f->format, f->type, cpu_pixels);
	else if (cpu_pixels)
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei)w, (GLsizei)h, f->format, f->type, cpu_pixels);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
	free(tmp);
	return gl_result("upload", fmt);
}

/* The bound read framebuffer into the buffer's memory. */
static int download_to_cpu(uint32_t w, uint32_t h, uint32_t fmt, uint32_t stride, void *cpu)
{
	const struct tex_format *f = tex_format_of(fmt);
	if (!f || fmt == NX2P_FMT_YV12 || fmt == NX2P_FMT_YCBCR_420_888)	/* nobody draws into those */
		return -ENOTSUP;
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	if (f->direct) {
		glPixelStorei(GL_PACK_ROW_LENGTH, (GLint)stride);
		glReadPixels(0, 0, (GLsizei)w, (GLsizei)h, f->format, f->type, cpu);
		glPixelStorei(GL_PACK_ROW_LENGTH, 0);
		return gl_result("download", fmt);
	}
	uint32_t *tmp = (uint32_t *)malloc((size_t)w * h * 4U);
	if (!tmp)
		return -ENOMEM;
	glPixelStorei(GL_PACK_ROW_LENGTH, 0);
	glReadPixels(0, 0, (GLsizei)w, (GLsizei)h, GL_RGBA, GL_UNSIGNED_BYTE, tmp);
	int rc = gl_result("download", fmt);
	for (uint32_t y = 0; y < h && !rc; y++) {
		const uint32_t *in = tmp + (size_t)y * w;
		if (fmt == NX2P_FMT_BGRA_8888) {
			uint32_t *out = (uint32_t *)cpu + (size_t)y * stride;
			for (uint32_t x = 0; x < w; x++)
				out[x] = swap_red_blue(in[x]);
		} else {	/* RGB_565; what was made from 5 and 6 bits goes back without loss */
			uint16_t *out = (uint16_t *)cpu + (size_t)y * stride;
			for (uint32_t x = 0; x < w; x++)
				out[x] = (uint16_t)(((in[x] & 0xF8U) << 8) | ((in[x] >> 5) & 0x7E0U) | ((in[x] >> 19) & 0x1FU));
		}
	}
	free(tmp);
	return rc;
}

static int ensure_tex_on_gl(struct nx2_gl_backend *g, struct nx2_gl_buf_res *res,
			    uint32_t w, uint32_t h, uint32_t fmt, uint32_t stride,
			    const void *cpu, int cpu_valid, int want_egl_image)
{
	if (!res->tex) {
		GLuint t = 0;
		glGenTextures(1, &t);
		if (!t)
			return -ENOMEM;
		glBindTexture(GL_TEXTURE_2D, t);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		if (fmt == NX2P_FMT_RGBX_8888)	/* whatever stands in X */
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ONE);
		int rc = upload_cpu_to_tex(g, t, w, h, fmt, stride, cpu_valid ? cpu : NULL, 1);
		glBindTexture(GL_TEXTURE_2D, 0);
		if (rc) {
			glDeleteTextures(1, &t);
			return rc;
		}
		res->tex = t;
		res->tex_allocated = 1;
		if (g->share)
			glFinish();	/* the other contexts are to find it complete */
	}
	if (want_egl_image && !res->egl_image) {
		if (!g->create_image || !g->has_egl_image || g->using_fallback)
			return -ENOTSUP;
		EGLImageKHR img = g->create_image(g->dpy, g->ctx, EGL_GL_TEXTURE_2D_KHR,
						  (EGLClientBuffer)(uintptr_t)res->tex, NULL);
		if (img == EGL_NO_IMAGE_KHR)
			return -ENOMEM;
		res->egl_image = (void *)img;
		glFinish();
	}
	return 0;
}

static void handle_cmd_on_gl_thread(struct nx2_gl_backend *g, struct gl_cmd *c)
{
	switch (c->kind) {
	case NX2_GL_OP_NONE:
		if (c->cleanup) {
			c->cleanup(c->arg);
			c->rc = 0;
		} else {
			c->rc = -EINVAL;
		}
		break;
	case NX2_GL_OP_ENSURE_IMAGE: {
		c->rc = ensure_tex_on_gl(g, c->res, c->w, c->h, c->fmt, c->stride,
					 c->cpu_const, c->flag, c->want_image);
		c->img_out = c->res->egl_image;
		break;
	}
	case NX2_GL_OP_UPLOAD: {
		consume_sync(g, c->sync_in);
		int was_new = (c->res->tex == 0);
		c->rc = ensure_tex_on_gl(g, c->res, c->w, c->h, c->fmt, c->stride,
					 c->cpu_const, 1, 0);
		if (c->rc == 0 && !was_new && c->cpu_const) {
			c->rc = upload_cpu_to_tex(g, c->res->tex, c->w, c->h, c->fmt, c->stride,
						  c->cpu_const, 0);
			glBindTexture(GL_TEXTURE_2D, 0);
		}
		glFinish();
		break;
	}
	case NX2_GL_OP_DOWNLOAD: {
		consume_sync(g, c->sync_in);
		if (!c->res->tex || !c->cpu_rw) {
			c->rc = -EINVAL;
			break;
		}
		glBindFramebuffer(GL_FRAMEBUFFER, g->copy_fbo);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
				       GL_TEXTURE_2D, c->res->tex, 0);
		if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
			c->rc = -EIO;
			break;
		}
		c->rc = download_to_cpu(c->w, c->h, c->fmt, c->stride, c->cpu_rw);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		break;
	}
	case NX2_GL_OP_PRESENT: {
		consume_sync(g, c->sync_in);
		GLuint present_tex = 0;
		if (!g->using_fallback && c->flag /* gpu_valid */ && c->res && c->res->tex) {
			present_tex = c->res->tex;
		} else if (c->cpu_const) {
			int need_alloc = (g->upload_w != c->w || g->upload_h != c->h);
			c->rc = upload_cpu_to_tex(g, g->upload_tex, c->w, c->h, c->fmt, c->stride,
						  c->cpu_const, need_alloc);
			if (c->rc)
				break;
			g->upload_w = c->w;
			g->upload_h = c->h;
			present_tex = g->upload_tex;
		} else if (c->res && c->res->tex) {
			present_tex = c->res->tex;
		}
		if (!present_tex) {
			c->rc = -EINVAL;
			break;
		}

		g->shown_tex = present_tex;
		glBindFramebuffer(GL_FRAMEBUFFER, g->headless ? g->scr_fbo : 0);
		glViewport(0, 0, (GLsizei)c->w, (GLsizei)c->h);
		glDisable(GL_BLEND);
		glUseProgram(g->prog);
		glUniform1f(g->dim_at, g->dim);
		glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, present_tex);
		glBindVertexArray(g->vao);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		glBindVertexArray(0);
		glBindTexture(GL_TEXTURE_2D, 0);

		c->rc = 0;
		if (g->headless || g->surf == EGL_NO_SURFACE) {
			glFinish();
		} else if (!eglSwapBuffers(g->dpy, g->surf)) {
			NX2_LOGE(GFX, 16420, "buffers: eglSwapBuffers failed (%#x), the picture is not on the screen", (unsigned)eglGetError());
			c->rc = -EIO;
		}
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		c->time_ns = nx2b_mono_ns();
		break;
	}
	case NX2_GL_OP_READ_SCREEN: {
		if (!g->headless && g->shown_tex && c->cpu_rw) {
			/* the window's own pixels are gone after the swap; what it was
			 * drawn from is still there, the first row on top */
			glBindFramebuffer(GL_FRAMEBUFFER, g->copy_fbo);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g->shown_tex, 0);
			c->rc = download_to_cpu(c->w, c->h, NX2P_FMT_RGBA_8888, c->w, c->cpu_rw);
			/* as bright as it is on the screen */
			for (size_t k = 0; g->dim < 1.0f && !c->rc && k < (size_t)c->w * c->h * 4U; k++)
				if ((k & 3U) != 3U)
					((uint8_t *)c->cpu_rw)[k] = (uint8_t)((float)((uint8_t *)c->cpu_rw)[k] * g->dim + 0.5f);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
			break;
		}
		if (!g->headless || !g->scr_fbo || !c->cpu_rw) {
			c->rc = -ENOTSUP;
			break;
		}
		size_t row_bytes = (size_t)c->w * 4U;
		size_t total_bytes = row_bytes * c->h;
		if (g->read_tmp_bytes < total_bytes) {
			free(g->read_tmp);
			g->read_tmp = (uint8_t *)malloc(total_bytes);
			g->read_tmp_bytes = g->read_tmp ? total_bytes : 0;
		}
		if (!g->read_tmp) {
			c->rc = -ENOMEM;
			break;
		}
		glBindFramebuffer(GL_FRAMEBUFFER, g->scr_fbo);
		glPixelStorei(GL_PACK_ALIGNMENT, 4);
		glPixelStorei(GL_PACK_ROW_LENGTH, 0);
		glReadPixels(0, 0, (GLsizei)c->w, (GLsizei)c->h, GL_RGBA, GL_UNSIGNED_BYTE, g->read_tmp);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		/* Reverse rows so row 0 at top of the simulated screen is returned at offset 0. */
		uint8_t *dst = (uint8_t *)c->cpu_rw;
		for (uint32_t y = 0; y < c->h; y++)
			memcpy(dst + (size_t)y * row_bytes,
			       g->read_tmp + (size_t)(c->h - 1U - y) * row_bytes, row_bytes);
		c->rc = 0;
		break;
	}
	case NX2_GL_OP_DESTROY_BUF: {
		consume_sync(g, c->sync_in);
		if (c->res) {
			if (c->res->egl_image && g->destroy_image)
				(void)g->destroy_image(g->dpy, (EGLImageKHR)c->res->egl_image);
			if (c->res->tex) {
				GLuint t = (GLuint)c->res->tex;
				glDeleteTextures(1, &t);
			}
			memset(c->res, 0, sizeof(*c->res));
		}
		c->rc = 0;
		break;
	}
	default:
		break;
	}
}

static void gl_thread_main(void *arg)
{
	struct nx2_gl_backend *g = (struct nx2_gl_backend *)arg;
	EGLSurface draw = g->headless ? EGL_NO_SURFACE : g->surf;

	if (!eglBindAPI(EGL_OPENGL_ES_API) || !eglMakeCurrent(g->dpy, draw, draw, g->ctx)) {
		nx2b_mutex_lock(&g->cmd_lock);
		g->start_status = -EIO;
		g->start_done = 1;
		nx2b_cond_signal(&g->done_cv);
		nx2b_mutex_unlock(&g->cmd_lock);
		return;
	}
	if (!g->headless && g->surf != EGL_NO_SURFACE)
		eglSwapInterval(g->dpy, 1);

	int pipe_rc = setup_presenter_pipeline(g, g->headless);
	nx2b_mutex_lock(&g->cmd_lock);
	g->start_status = pipe_rc == 0 ? 0 : -EIO;
	g->takes_commands = 1;
	g->start_done = 1;
	nx2b_cond_signal(&g->done_cv);

	for (;;) {
		while (!g->cur)
			nx2b_cond_wait(&g->cmd_cv, &g->cmd_lock);
		struct gl_cmd *c = g->cur;
		g->cur = NULL;
		if (c->kind == NX2_GL_OP_QUIT) {
			c->done = 1;
			c->rc = 0;
			nx2b_cond_signal(&g->done_cv);
			break;
		}
		nx2b_mutex_unlock(&g->cmd_lock);
		handle_cmd_on_gl_thread(g, c);
		nx2b_mutex_lock(&g->cmd_lock);
		c->done = 1;
		nx2b_cond_broadcast(&g->done_cv);
	}
	nx2b_mutex_unlock(&g->cmd_lock);

	if (g->scr_fbo) glDeleteFramebuffers(1, &g->scr_fbo);
	if (g->copy_fbo) glDeleteFramebuffers(1, &g->copy_fbo);
	if (g->scr_tex) glDeleteTextures(1, &g->scr_tex);
	if (g->upload_tex) glDeleteTextures(1, &g->upload_tex);
	if (g->sampler) glDeleteSamplers(1, &g->sampler);
	if (g->vao) glDeleteVertexArrays(1, &g->vao);
	if (g->vbo) glDeleteBuffers(1, &g->vbo);
	if (g->prog) glDeleteProgram(g->prog);

	eglMakeCurrent(g->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	eglReleaseThread();
}

static int run_gl_cmd(struct nx2_gl_backend *g, struct gl_cmd *c)
{
	if (!g)
		return -ENODEV;
	nx2b_mutex_lock(&g->exec_lock);
	nx2b_mutex_lock(&g->cmd_lock);
	c->done = 0;
	g->cur = c;
	nx2b_cond_signal(&g->cmd_cv);
	while (!c->done)
		nx2b_cond_wait(&g->done_cv, &g->cmd_lock);
	nx2b_mutex_unlock(&g->cmd_lock);
	nx2b_mutex_unlock(&g->exec_lock);
	return c->rc;
}

/* Use the group's own context even when the guest destroyed its last one. */
/* one of those this thread draws the screen with */
int nx2_gl_own_framebuffer(unsigned id)
{
	return shared_backend && (id == shared_backend->copy_fbo || id == shared_backend->scr_fbo);
}

int nx2_gl_cleanup(void (*work)(void *), void *arg)
{
	struct gl_cmd c = { .kind = NX2_GL_OP_NONE, .cleanup = work, .arg = arg };
	return run_gl_cmd(shared_backend, &c);
}

struct nx2_gl_backend *nx2_gl_backend_start(const struct nx2_buffers_config *cfg,
					    int *out_has_egl_image,
					    int *out_has_khr_fence,
					    int *out_using_fallback)
{
	*out_has_egl_image = 0;
	*out_has_khr_fence = 0;
	*out_using_fallback = 1;

#ifdef NX2_SWITCH2
	if (nx2h_info()->sysres_total < (8ULL << 20)) {
		NX2_LOGI(GFX, 16405, "buffers: skipping GL init on low sysres (%llu KiB)",
			 (unsigned long long)(nx2h_info()->sysres_total >> 10));
		return NULL;
	}
#endif

	struct nx2_gl_backend *g = (struct nx2_gl_backend *)calloc(1, sizeof(*g));
	if (!g)
		return NULL;
	g->dpy = EGL_NO_DISPLAY;
	g->ctx = EGL_NO_CONTEXT;
	g->surf = EGL_NO_SURFACE;
	g->headless = cfg->headless_gl;
#ifndef NX2_SWITCH2
	g->headless = 1;
#endif

	/* the one guests use. Without it no display of its own: guests would have
	 * none while everything here works, which nobody notices (26 December 2026) */
	if (cfg->use_external_egl_dpy) {
		nx2_egl_acquire_fn acq = nx2h_gpu_symbol ? (nx2_egl_acquire_fn)nx2h_gpu_symbol("nx2gpu_egl_acquire") : NULL;
		g->dpy = acq ? (EGLDisplay)acq(NULL, NULL) : EGL_NO_DISPLAY;
		if (g->dpy == EGL_NO_DISPLAY) {
			NX2_LOGE(GFX, 16406, "buffers: the host's display is not open");
			free(g);
			return NULL;
		}
		g->used_external_dpy = 1;
	}
	if (g->dpy == EGL_NO_DISPLAY) {
		g->dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
		if (g->dpy == EGL_NO_DISPLAY || !eglInitialize(g->dpy, NULL, NULL)) {
			free(g);
			return NULL;
		}
		g->owns_egl_init = 1;
	}

	const char *exts = eglQueryString(g->dpy, EGL_EXTENSIONS);
	g->has_surfaceless = has_ext(exts, "EGL_KHR_surfaceless_context");
	g->has_egl_image = has_ext(exts, "EGL_KHR_image_base") &&
			   has_ext(exts, "EGL_KHR_gl_texture_2D_image");
	g->has_khr_fence = has_ext(exts, "EGL_KHR_fence_sync");

	if (!g->headless && !g->has_surfaceless) {
#ifdef NX2_SWITCH2
		/* Window surface requires window bit on Switch 2 default window. */
#endif
	}

	g->create_image = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
	g->destroy_image = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
	g->image_target_tex2d =
		(PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
	g->create_sync = (PFNEGLCREATESYNCKHRPROC)eglGetProcAddress("eglCreateSyncKHR");
	g->destroy_sync = (PFNEGLDESTROYSYNCKHRPROC)eglGetProcAddress("eglDestroySyncKHR");
	g->client_wait_sync =
		(PFNEGLCLIENTWAITSYNCKHRPROC)eglGetProcAddress("eglClientWaitSyncKHR");

	if (!g->create_image || !g->destroy_image || !g->image_target_tex2d)
		g->has_egl_image = 0;

	if (cfg->backend == NX2_BUF_BACKEND_GL_SHARED)
		g->has_egl_image = 0;
	g->using_fallback = (!g->has_egl_image || cfg->force_cpu_fallback) ? 1 : 0;

	static const EGLint win_cfg_attr[] = {
		EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
		EGL_DEPTH_SIZE, 0, EGL_NONE
	};
	static const EGLint sl_cfg_attr[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
		EGL_NONE
	};
	static const EGLint ctx_attr[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE };

	EGLConfig egl_cfg = NULL;
	EGLint ncfg = 0;
	const EGLint *cattr = g->headless ? sl_cfg_attr : win_cfg_attr;
	if (!eglChooseConfig(g->dpy, cattr, &egl_cfg, 1, &ncfg) || ncfg < 1) {
		if (!eglChooseConfig(g->dpy, sl_cfg_attr, &egl_cfg, 1, &ncfg) || ncfg < 1)
			goto fail;
	}

#ifdef NX2_SWITCH2
	if (!g->headless) {
		NWindow *win = nwindowGetDefault();
		(void)nwindowSetDimensions(win, NX2P_SCR_DEFAULT_W, NX2P_SCR_DEFAULT_H);
		g->surf = eglCreateWindowSurface(g->dpy, egl_cfg, win, NULL);
		if (g->surf == EGL_NO_SURFACE)
			goto fail;
	}
#endif
	if (!eglBindAPI(EGL_OPENGL_ES_API))
		goto fail;
	g->ctx = eglCreateContext(g->dpy, egl_cfg, EGL_NO_CONTEXT, ctx_attr);
	if (g->ctx == EGL_NO_CONTEXT)
		goto fail;
	if (!g->has_egl_image && !cfg->force_cpu_fallback) {
		/* measured on the console (M11): textures are seen in both directions */
		EGLContext partner = eglCreateContext(g->dpy, egl_cfg, g->ctx, ctx_attr);
		if (partner != EGL_NO_CONTEXT) {
			(void)eglDestroyContext(g->dpy, partner);
			g->share = 1;
			g->using_fallback = 0;
		} else {
			NX2_LOGW(GFX, 16422, "buffers: neither images nor shared contexts (%#x), every picture is copied", (unsigned)eglGetError());
		}
	}

	nx2b_mutex_init(&g->exec_lock);
	nx2b_mutex_init(&g->cmd_lock);
	nx2b_cond_init(&g->cmd_cv);
	nx2b_cond_init(&g->done_cv);

	if (nx2b_thread_start(&g->thread, gl_thread_main, g) != 0)
		goto fail_sync;
	g->thread_up = 1;

	nx2b_mutex_lock(&g->cmd_lock);
	while (!g->start_done)
		nx2b_cond_wait(&g->done_cv, &g->cmd_lock);
	int st = g->start_status;
	nx2b_mutex_unlock(&g->cmd_lock);
	if (st != 0)
		goto fail_thread;

	if (g->share)
		shared_backend = g;
	*out_has_egl_image = g->has_egl_image;
	*out_has_khr_fence = g->has_khr_fence;
	*out_using_fallback = g->using_fallback;
	return g;

fail_thread:
	nx2_gl_backend_stop(g);
	return NULL;
fail_sync:
	nx2b_cond_destroy(&g->done_cv);
	nx2b_cond_destroy(&g->cmd_cv);
	nx2b_mutex_destroy(&g->cmd_lock);
	nx2b_mutex_destroy(&g->exec_lock);
fail:
	if (g->ctx != EGL_NO_CONTEXT)
		eglDestroyContext(g->dpy, g->ctx);
	if (g->surf != EGL_NO_SURFACE)
		eglDestroySurface(g->dpy, g->surf);
	if (g->owns_egl_init && g->dpy != EGL_NO_DISPLAY)
		eglTerminate(g->dpy);
	if (g->used_external_dpy) {
		nx2_egl_release_fn rel = (nx2_egl_release_fn)nx2h_gpu_symbol("nx2gpu_egl_release");
		if (rel)
			rel();
	}
	free(g);
	return NULL;
}

void nx2_gl_backend_stop(struct nx2_gl_backend *g)
{
	if (!g)
		return;
	/* Keep the presenter and its share group alive through the last guest. */
	if (g->takes_commands && nx2h_egl_reap)
		while (nx2h_egl_reap())
			nx2p_beat();
	if (shared_backend == g)
		shared_backend = NULL;
	if (g->thread_up) {
		struct gl_cmd q = { .kind = NX2_GL_OP_QUIT };
		if (g->takes_commands)   /* not if it could not even start drawing: it has ended */
			(void)run_gl_cmd(g, &q);
		nx2b_thread_join(g->thread);
		g->thread_up = 0;
	}
	if (g->surf != EGL_NO_SURFACE)
		eglDestroySurface(g->dpy, g->surf);
	if (g->ctx != EGL_NO_CONTEXT)
		eglDestroyContext(g->dpy, g->ctx);
	if (g->owns_egl_init && g->dpy != EGL_NO_DISPLAY)
		eglTerminate(g->dpy);
	if (g->used_external_dpy) {
		nx2_egl_release_fn rel = (nx2_egl_release_fn)nx2h_gpu_symbol("nx2gpu_egl_release");
		if (rel)
			rel();
	}
	nx2b_cond_destroy(&g->done_cv);
	nx2b_cond_destroy(&g->cmd_cv);
	nx2b_mutex_destroy(&g->cmd_lock);
	nx2b_mutex_destroy(&g->exec_lock);
	free(g->read_tmp);
	free(g->rgba);
	free(g);
}

int nx2_gl_ensure_image(struct nx2_gl_backend *g, struct nx2_gl_buf_res *res,
			uint32_t w, uint32_t h, uint32_t fmt, uint32_t stride,
			const void *cpu_pixels, int cpu_valid,
			uint64_t max_tex_bytes, uint64_t *cur_tex_bytes,
			int create_egl_image, void **out_image)
{
	(void)max_tex_bytes;
	(void)cur_tex_bytes;
	struct gl_cmd c = {
		.kind = NX2_GL_OP_ENSURE_IMAGE,
		.want_image = create_egl_image,
		.res = res,
		.w = w,
		.h = h,
		.fmt = fmt,
		.stride = stride,
		.cpu_const = cpu_pixels,
		.flag = cpu_valid,
	};
	int rc = run_gl_cmd(g, &c);
	if (out_image)
		*out_image = c.img_out;
	return rc;
}

int nx2_gl_upload_buf(struct nx2_gl_backend *g, struct nx2_gl_buf_res *res,
		      uint32_t w, uint32_t h, uint32_t fmt, uint32_t stride,
		      const void *cpu_pixels, uint64_t max_tex_bytes,
		      uint64_t *cur_tex_bytes, void *wait_sync)
{
	(void)max_tex_bytes;
	(void)cur_tex_bytes;
	struct gl_cmd c = {
		.kind = NX2_GL_OP_UPLOAD,
		.res = res,
		.w = w,
		.h = h,
		.fmt = fmt,
		.stride = stride,
		.cpu_const = cpu_pixels,
		.sync_in = wait_sync,
	};
	return run_gl_cmd(g, &c);
}

int nx2_gl_download_buf(struct nx2_gl_backend *g, struct nx2_gl_buf_res *res,
			uint32_t w, uint32_t h, uint32_t fmt, uint32_t stride,
			void *cpu_pixels, void *wait_sync)
{
	struct gl_cmd c = {
		.kind = NX2_GL_OP_DOWNLOAD,
		.res = res,
		.w = w,
		.h = h,
		.fmt = fmt,
		.stride = stride,
		.cpu_rw = cpu_pixels,
		.sync_in = wait_sync,
	};
	return run_gl_cmd(g, &c);
}

/* Only the thread that has the pictures drawn calls this, between two of them. */
void nx2_gl_set_dim(struct nx2_gl_backend *g, float dim) { g->dim = dim; }

int nx2_gl_present_buf(struct nx2_gl_backend *g, struct nx2_gl_buf_res *res,
		       uint32_t w, uint32_t h, uint32_t fmt, uint32_t stride,
		       const void *cpu_pixels, int gpu_valid, void *wait_sync,
		       uint64_t *out_present_ns)
{
	struct gl_cmd c = {
		.kind = NX2_GL_OP_PRESENT,
		.res = res,
		.w = w,
		.h = h,
		.fmt = fmt,
		.stride = stride,
		.cpu_const = cpu_pixels,
		.flag = gpu_valid,
		.sync_in = wait_sync,
	};
	int rc = run_gl_cmd(g, &c);
	if (rc == 0 && out_present_ns)
		*out_present_ns = c.time_ns;
	return rc;
}

int nx2_gl_read_screen(struct nx2_gl_backend *g, uint32_t w, uint32_t h, void *out_rgba)
{
	struct gl_cmd c = {
		.kind = NX2_GL_OP_READ_SCREEN,
		.w = w,
		.h = h,
		.cpu_rw = out_rgba,
	};
	return run_gl_cmd(g, &c);
}

void nx2_gl_destroy_buf(struct nx2_gl_backend *g, struct nx2_gl_buf_res *res,
			void *sync)
{
	struct gl_cmd c = {
		.kind = NX2_GL_OP_DESTROY_BUF,
		.res = res,
		.sync_in = sync,
	};
	(void)run_gl_cmd(g, &c);
}

void *nx2_gl_capture_caller_fence(struct nx2_gl_backend *g)
{
	if (!g || eglGetCurrentContext() == EGL_NO_CONTEXT)
		return NULL;
	if (g->share) {
		GLsync s = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
		if (s) {
			glFlush();
			return (void *)s;
		}
		(void)glGetError();	/* ours, not the program's */
		glFinish();
		return NULL;
	}
	if (g->has_khr_fence && g->create_sync) {
		EGLSyncKHR s = g->create_sync(g->dpy, EGL_SYNC_FENCE_KHR, NULL);
		glFlush();
		if (s != EGL_NO_SYNC_KHR)
			return (void *)s;
	}
	glFinish();
	return NULL;
}

int nx2_gl_wait_caller_fence(struct nx2_gl_backend *g, void *sync)
{
	if (!g || !sync)
		return 0;
	if (eglGetCurrentContext() == EGL_NO_CONTEXT)
		return -1;
	if (g->share) {
		GLsync s = (GLsync)sync;
		GLenum r = glClientWaitSync(s, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ULL);
		if (r != GL_ALREADY_SIGNALED && r != GL_CONDITION_SATISFIED)
			NX2_LOGE(GFX, 16421, "buffers: waiting for a drawing ended with %#x, the picture may be incomplete", (unsigned)r);
		glDeleteSync(s);
		return 0;
	}
	if (g->client_wait_sync && g->destroy_sync && g->dpy != EGL_NO_DISPLAY) {
		EGLSyncKHR s = (EGLSyncKHR)sync;
		EGLint r = g->client_wait_sync(g->dpy, s, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR, 1000000000ULL);
		if (r != EGL_CONDITION_SATISFIED_KHR)
			NX2_LOGE(GFX, 16421, "buffers: waiting for a drawing ended with %#x, the picture may be incomplete", (unsigned)r);
		(void)g->destroy_sync(g->dpy, s);
		return 0;
	}
	return -1;
}

void nx2_gl_drop_fence(struct nx2_gl_backend *g, void *sync)
{
	if (!g || !sync)
		return;
	if (g->share)
		glDeleteSync((GLsync)sync);
	else if (g->destroy_sync)
		(void)g->destroy_sync(g->dpy, (EGLSyncKHR)sync);
}

void *nx2_gl_share_context(struct nx2_gl_backend *g)
{
	return g && g->share ? (void *)g->ctx : NULL;
}

#else /* !NX2P_BUF_WITH_GL */

struct nx2_gl_backend *nx2_gl_backend_start(const struct nx2_buffers_config *cfg,
					    int *out_has_egl_image,
					    int *out_has_khr_fence,
					    int *out_using_fallback)
{
	(void)cfg;
	*out_has_egl_image = 0;
	*out_has_khr_fence = 0;
	*out_using_fallback = 1;
	return NULL;
}

void nx2_gl_backend_stop(struct nx2_gl_backend *gl) { (void)gl; }

int nx2_gl_ensure_image(struct nx2_gl_backend *gl, struct nx2_gl_buf_res *res,
			uint32_t w, uint32_t h, uint32_t fmt, uint32_t stride,
			const void *cpu_pixels, int cpu_valid,
			uint64_t max_tex_bytes, uint64_t *cur_tex_bytes,
			int create_egl_image, void **out_image)
{
	(void)gl; (void)res; (void)w; (void)h; (void)fmt; (void)stride;
	(void)cpu_pixels; (void)cpu_valid; (void)max_tex_bytes; (void)cur_tex_bytes;
	(void)create_egl_image;
	if (out_image)
		*out_image = NULL;
	return -ENODEV;
}

int nx2_gl_upload_buf(struct nx2_gl_backend *gl, struct nx2_gl_buf_res *res,
		      uint32_t w, uint32_t h, uint32_t fmt, uint32_t stride,
		      const void *cpu_pixels, uint64_t max_tex_bytes,
		      uint64_t *cur_tex_bytes, void *wait_sync)
{
	(void)gl; (void)res; (void)w; (void)h; (void)fmt; (void)stride;
	(void)cpu_pixels; (void)max_tex_bytes; (void)cur_tex_bytes; (void)wait_sync;
	return -ENODEV;
}

int nx2_gl_download_buf(struct nx2_gl_backend *gl, struct nx2_gl_buf_res *res,
			uint32_t w, uint32_t h, uint32_t fmt, uint32_t stride,
			void *cpu_pixels, void *wait_sync)
{
	(void)gl; (void)res; (void)w; (void)h; (void)fmt; (void)stride;
	(void)cpu_pixels; (void)wait_sync;
	return -ENODEV;
}

void nx2_gl_set_dim(struct nx2_gl_backend *gl, float dim) { (void)gl; (void)dim; }

int nx2_gl_present_buf(struct nx2_gl_backend *gl, struct nx2_gl_buf_res *res,
		       uint32_t w, uint32_t h, uint32_t fmt, uint32_t stride,
		       const void *cpu_pixels, int gpu_valid, void *wait_sync,
		       uint64_t *out_present_ns)
{
	(void)gl; (void)res; (void)w; (void)h; (void)fmt; (void)stride;
	(void)cpu_pixels; (void)gpu_valid; (void)wait_sync; (void)out_present_ns;
	return -ENODEV;
}

int nx2_gl_read_screen(struct nx2_gl_backend *gl, uint32_t w, uint32_t h, void *out_rgba)
{
	(void)gl; (void)w; (void)h; (void)out_rgba;
	return -ENODEV;
}

void nx2_gl_destroy_buf(struct nx2_gl_backend *gl, struct nx2_gl_buf_res *res,
			void *sync)
{
	(void)gl; (void)res; (void)sync;
}

void *nx2_gl_capture_caller_fence(struct nx2_gl_backend *gl)
{
	(void)gl;
	return NULL;
}

int nx2_gl_wait_caller_fence(struct nx2_gl_backend *gl, void *sync)
{
	(void)gl;
	(void)sync;
	return 0;
}

void nx2_gl_drop_fence(struct nx2_gl_backend *gl, void *sync)
{
	(void)gl;
	(void)sync;
}

void *nx2_gl_share_context(struct nx2_gl_backend *gl)
{
	(void)gl;
	return NULL;
}

#endif
