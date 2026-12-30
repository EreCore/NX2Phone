/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host Mesa headless EGL/GLES3 verification for gfx/buffers.c (WP32):
 *   1) 1,000 frames across producer (EGLImage + CPU) and verifier threads,
 *      with top-left row-0 pixel checks on EVERY frame (EGLImage path).
 *   2) 1,000 frames on the forced CPU-copy fallback path (Switch 2 M8 model).
 *   3) Randomized CPU/GPU state-machine fuzz test against a simple reference
 *      pixel/state oracle (1,500 ops), verifying upload/download skipping and
 *      illegal transitions.
 *   4) Strict CPU/texture memory limits (-ENOMEM), deferred free without drops,
 *      and 0-byte leak check before and after.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _POSIX_C_SOURCE 200809L
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../gfx/buffers.h"
#include "../../diag/include/nx2diag.h"

static int g_fails;

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL [%d]: %s\n", __LINE__, (msg)); \
		g_fails++; \
	} \
} while (0)

static inline uint32_t rgba_px(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
	return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24);
}

static uint32_t frame_top_color(uint32_t seq)
{
	return rgba_px((uint8_t)((seq * 37U + 19U) & 0xFFU),
		       (uint8_t)((seq * 73U + 41U) & 0xFFU),
		       (uint8_t)((seq * 113U + 7U) & 0xFFU), 255U);
}

static uint32_t frame_bot_color(uint32_t seq)
{
	return rgba_px((uint8_t)((seq * 97U + 123U) & 0xFFU),
		       (uint8_t)((seq * 17U + 83U) & 0xFFU),
		       (uint8_t)((seq * 59U + 199U) & 0xFFU), 255U);
}

/* ---- Producer context helper ---- */

enum way { IMAGES, COPIES, SHARED };	/* SHARED is what the console has: no EGLImage, contexts share */

static int backend_of(enum way w)
{
	return w == COPIES ? NX2_BUF_BACKEND_GL_CPU_FALLBACK : w == SHARED ? NX2_BUF_BACKEND_GL_SHARED : NX2_BUF_BACKEND_GL_EGLIMAGE;
}

struct prod_gl {
	EGLDisplay dpy;
	EGLContext ctx;
	GLuint fbo;
	PFNGLEGLIMAGETARGETTEXTURE2DOESPROC img_tex2d;
};

static int prod_gl_open(struct prod_gl *pg)
{
	memset(pg, 0, sizeof(*pg));
	pg->dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (pg->dpy == EGL_NO_DISPLAY || !eglInitialize(pg->dpy, NULL, NULL))
		return -1;
	pg->img_tex2d = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)
		eglGetProcAddress("glEGLImageTargetTexture2DOES");
	static const EGLint cfg_attr[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
		EGL_NONE
	};
	static const EGLint ctx_attr[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE };
	EGLConfig cfg;
	EGLint n = 0;
	if (!eglChooseConfig(pg->dpy, cfg_attr, &cfg, 1, &n) || n < 1)
		return -1;
	if (!eglBindAPI(EGL_OPENGL_ES_API))
		return -1;
	pg->ctx = eglCreateContext(pg->dpy, cfg, (EGLContext)nx2h_buf_share_context(), ctx_attr);
	if (pg->ctx == EGL_NO_CONTEXT ||
	    !eglMakeCurrent(pg->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, pg->ctx))
		return -1;
	glGenFramebuffers(1, &pg->fbo);
	return pg->fbo ? 0 : -1;
}

static void prod_gl_close(struct prod_gl *pg)
{
	if (pg->ctx != EGL_NO_CONTEXT) {
		if (pg->fbo)
			glDeleteFramebuffers(1, &pg->fbo);
		eglMakeCurrent(pg->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		eglDestroyContext(pg->dpy, pg->ctx);
	}
	if (pg->dpy != EGL_NO_DISPLAY)
		eglReleaseThread();
}

/* The texture to draw into: one of our own on the image, or the buffer's itself. */
static GLuint prod_gl_texture(struct prod_gl *pg, uint64_t id)
{
	if (nx2h_buf_share_context()) {
		CHECK(nx2h_buf_image(id) == NULL, "no image where contexts share");
		return nx2h_buf_texture(id);
	}
	CHECK(nx2h_buf_texture(id) == 0, "no texture for contexts that do not share");
	void *img = nx2h_buf_image(id);
	GLuint t = 0;
	if (img && pg->img_tex2d) {
		glGenTextures(1, &t);
		glBindTexture(GL_TEXTURE_2D, t);
		pg->img_tex2d(GL_TEXTURE_2D, (EGLImageKHR)img);
		glBindTexture(GL_TEXTURE_2D, 0);
	}
	return t;
}

static void prod_gl_done(GLuint t)
{
	if (!nx2h_buf_share_context())
		glDeleteTextures(1, &t);
}

static void prod_gl_paint(struct prod_gl *pg, uint64_t buf_id,
			  uint32_t w, uint32_t h, uint32_t top_c, uint32_t bot_c)
{
	GLuint t = prod_gl_texture(pg, buf_id);
	CHECK(t != 0, "a texture for the buffer");
	CHECK(nx2h_buf_gpu_begin(buf_id, 1) == 0, "gpu_begin(write)");
	if (t) {
		glBindFramebuffer(GL_FRAMEBUFFER, pg->fbo);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
		glEnable(GL_SCISSOR_TEST);
		glViewport(0, 0, (GLsizei)w, (GLsizei)h);

		/* Row 0 in GL texture memory corresponds to visual TOP of scanout. */
		glScissor(0, 0, (GLsizei)w, (GLsizei)(h / 2U));
		glClearColor((top_c & 0xFFU) / 255.0f, ((top_c >> 8) & 0xFFU) / 255.0f,
			     ((top_c >> 16) & 0xFFU) / 255.0f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);

		glScissor(0, (GLsizei)(h / 2U), (GLsizei)w, (GLsizei)(h - h / 2U));
		glClearColor((bot_c & 0xFFU) / 255.0f, ((bot_c >> 8) & 0xFFU) / 255.0f,
			     ((bot_c >> 16) & 0xFFU) / 255.0f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);

		glDisable(GL_SCISSOR_TEST);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		prod_gl_done(t);
		/* no glFinish(): the fence of gpu_end() has to be enough */
	}
	CHECK(nx2h_buf_gpu_end(buf_id, 1) == 0, "gpu_end(write)");
}

/* ---- 1,000-frame multi-threaded producer + verifier ---- */

struct mt_state {
	pthread_mutex_t lk;
	pthread_cond_t cv;
	uint64_t expected_seq;
	int use_egl_image;
	uint32_t bad_frames;
	uint64_t verified;
	int producer_done;
};

static void on_present_verify(uint64_t seq, uint64_t buf_id, uint32_t crc,
			      uint64_t present_ns, void *user)
{
	(void)buf_id;
	(void)crc;
	(void)present_ns;
	struct mt_state *s = (struct mt_state *)user;
	pthread_mutex_lock(&s->lk);
	s->expected_seq = seq;
	pthread_cond_broadcast(&s->cv);
	pthread_mutex_unlock(&s->lk);
}

struct producer_args {
	struct mt_state *st;
	int use_egl_image;
	uint64_t ids[3];
	uint32_t strides[3];
};

static void *producer_thread_fn(void *raw)
{
	struct producer_args *a = (struct producer_args *)raw;
	struct prod_gl pg;
	int gl_up = 0;
	if (a->use_egl_image)
		gl_up = (prod_gl_open(&pg) == 0);

	for (uint32_t f = 1; f <= 1000U; f++) {
		uint64_t id = a->ids[(f - 1U) % 3U];
		uint32_t stride = a->strides[(f - 1U) % 3U];
		uint32_t top_c = frame_top_color(f);
		uint32_t bot_c = frame_bot_color(f);

		/* Wait until this buffer slot isn't still waiting verification in consumer. */
		pthread_mutex_lock(&a->st->lk);
		while (f > 3U && a->st->verified < f - 3U)
			pthread_cond_wait(&a->st->cv, &a->st->lk);
		pthread_mutex_unlock(&a->st->lk);

		if (gl_up && (f & 1U)) {
			prod_gl_paint(&pg, id, NX2P_SCR_DEFAULT_W, NX2P_SCR_DEFAULT_H, top_c, bot_c);
		} else {
			uint64_t addr = 0;
			CHECK(nx2h_buf_access(id, 1, NX2P_ACCESS_WRITE, &addr) == 0, "prod access write");
			uint32_t *px = (uint32_t *)(uintptr_t)addr;
			for (uint32_t x = 0; x < NX2P_SCR_DEFAULT_W; x++)
				px[x] = top_c;
			for (uint32_t x = 0; x < NX2P_SCR_DEFAULT_W; x++)
				px[(size_t)(NX2P_SCR_DEFAULT_H - 1U) * stride + x] = bot_c;
			CHECK(nx2h_buf_access(id, 0, NX2P_ACCESS_WRITE, NULL) == 0, "prod access end");
		}
		uint64_t seq = 0;
		CHECK(nx2h_scr_present(id, 0, &seq) == 0 && seq == f, "prod scr_present 1000");
	}
	if (gl_up)
		prod_gl_close(&pg);

	pthread_mutex_lock(&a->st->lk);
	a->st->producer_done = 1;
	pthread_cond_broadcast(&a->st->cv);
	pthread_mutex_unlock(&a->st->lk);
	return NULL;
}

/* The picture on the screen is drawn again with every change of the
 * brightness, though the phone sends none. */
static void run_brightness_test(void)
{
	const struct nx2_buffers_config cfg = { .backend = backend_of(IMAGES), .headless_gl = 1, .capture_presented = 1 };
	CHECK(nx2_buffers_init(&cfg) == 0, "init brightness");
	struct nx2p_gfx_buffer b = { .width = NX2P_SCR_DEFAULT_W, .height = NX2P_SCR_DEFAULT_H, .layers = 1, .format = NX2P_FMT_RGBA_8888 };
	uint64_t at = 0, seq = 0, got = 0;
	uint32_t crc = 0;
	CHECK(nx2h_buf_alloc(&b) == 0 && nx2h_buf_access(b.id, 1, NX2P_ACCESS_WRITE, &at) == 0, "brightness buffer");
	memset((void *)(uintptr_t)at, 0xff, (size_t)b.size);
	CHECK(nx2h_buf_access(b.id, 0, NX2P_ACCESS_WRITE, NULL) == 0 && nx2h_scr_present(b.id, 0, &seq) == 0, "brightness picture");
	const size_t bytes = (size_t)NX2P_SCR_DEFAULT_W * NX2P_SCR_DEFAULT_H * 4U;
	uint32_t *fb = (uint32_t *)malloc(bytes);
	CHECK(fb != NULL, "brightness readback");
	static const struct { uint32_t permille, value; } v[] = { { 1000, 255 }, { 250, 136 }, { 0, 0 }, { 398, 168 }, { 1000, 255 } };
	for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		CHECK(nx2h_scr_brightness(v[i].permille) == 0, "set brightness");
		int same = 0;
		for (int t = 0; t < 400 && !same; t++) {   /* the presenter is another thread */
			nanosleep(&(struct timespec){ .tv_nsec = 5000000 }, NULL);
			if (nx2_buffers_read_presented(fb, bytes, &got, &crc) == 0) {
				const int r = (int)(fb[bytes / 8U] & 0xffU);
				same = abs(r - (int)v[i].value) <= 1 && got == seq;
			}
		}
		CHECK(same, "the picture has the brightness");
	}
	CHECK(nx2h_scr_brightness(1001) == -EINVAL, "too bright");
	struct nx2_buffers_stats st;
	nx2_buffers_stats(&st);
	CHECK(st.presents_acked == 1U && st.presents_dropped == 0U, "no picture of the phone's was counted for it");
	free(fb);
	nx2h_buf_free(b.id);
	nx2_buffers_fini();
}

static void run_1000_frames_test(enum way way)
{
	int cpu_fallback = way == COPIES;
	struct mt_state st;
	memset(&st, 0, sizeof(st));
	pthread_mutex_init(&st.lk, NULL);
	pthread_cond_init(&st.cv, NULL);
	st.use_egl_image = !cpu_fallback;

	struct nx2_buffers_config cfg = {
		.backend = backend_of(way),
		.force_cpu_fallback = cpu_fallback,
		.headless_gl = 1,
		.pace_60hz = 0,
		.capture_presented = 1,
		.on_present = on_present_verify,
		.on_present_user = &st,
	};
	CHECK(nx2_buffers_init(&cfg) == 0, "init mesa 1000");

	struct nx2_buffers_stats bst;
	nx2_buffers_stats(&bst);
	CHECK(bst.gl_active == 1, "GL active");
	CHECK(bst.using_cpu_fallback == cpu_fallback, "expected fallback flag");
	CHECK(bst.using_shared_contexts == (way == SHARED), "expected sharing flag");
	CHECK(bst.cpu_bytes == 0U && bst.tex_bytes == 0U, "0 bytes before alloc");

	struct producer_args pa = { .st = &st, .use_egl_image = !cpu_fallback };
	for (int i = 0; i < 3; i++) {
		struct nx2p_gfx_buffer b = {
			.width = NX2P_SCR_DEFAULT_W,
			.height = NX2P_SCR_DEFAULT_H,
			.layers = 1,
			.format = NX2P_FMT_RGBA_8888,
		};
		CHECK(nx2h_buf_alloc(&b) == 0, "alloc triple buf");
		pa.ids[i] = b.id;
		pa.strides[i] = b.stride;
	}
	nx2_buffers_stats(&bst);
	CHECK(bst.tex_bytes == 0U, "lazy GL texture allocation verified");

	pthread_t pt;
	CHECK(pthread_create(&pt, NULL, producer_thread_fn, &pa) == 0, "spawn producer");

	uint32_t *fb = (uint32_t *)malloc((size_t)NX2P_SCR_DEFAULT_W * NX2P_SCR_DEFAULT_H * 4U);
	CHECK(fb != NULL, "alloc readback buf");

	for (uint32_t want = 1; want <= 1000U; want++) {
		uint64_t got_f = 0;
		uint32_t got_crc = 0;
		while (nx2_buffers_read_presented(fb, (size_t)NX2P_SCR_DEFAULT_W * NX2P_SCR_DEFAULT_H * 4U,
						  &got_f, &got_crc) != 0 || got_f < want) {
			pthread_mutex_lock(&st.lk);
			if (st.expected_seq < want)
				pthread_cond_wait(&st.cv, &st.lk);
			pthread_mutex_unlock(&st.lk);
		}
		if (got_f == want) {
			uint32_t top_want = frame_top_color((uint32_t)got_f);
			uint32_t bot_want = frame_bot_color((uint32_t)got_f);
			if (fb[0] != top_want ||
			    fb[NX2P_SCR_DEFAULT_W - 1U] != top_want ||
			    fb[(size_t)(NX2P_SCR_DEFAULT_H - 1U) * NX2P_SCR_DEFAULT_W] != bot_want)
				st.bad_frames++;
		}
		pthread_mutex_lock(&st.lk);
		st.verified = got_f;
		pthread_cond_broadcast(&st.cv);
		pthread_mutex_unlock(&st.lk);
	}
	free(fb);
	pthread_join(pt, NULL);

	CHECK(st.bad_frames == 0U, "every sampled presented frame pixel-exact (row 0 on top)");
	for (int i = 0; i < 3; i++)
		nx2h_buf_free(pa.ids[i]);

	nx2_buffers_stats(&bst);
	CHECK(bst.presents_acked == 1000U && bst.presents_shown == 1000U, "1000/1000 frames shown");
	CHECK(bst.presents_dropped == 0U, "0 frames dropped");
	CHECK(bst.queue_depth_max <= NX2P_PRESENT_MAX_AHEAD, "queue depth <= 2");
	CHECK(bst.cpu_bytes == 0U && bst.tex_bytes == 0U && bst.live_count == 0U, "0 leaked bytes after");

	nx2_buffers_fini();
	pthread_cond_destroy(&st.cv);
	pthread_mutex_destroy(&st.lk);
}

/* ---- State-machine fuzz test vs independent simple reference model ---- */

struct ref_buf {
	int alive;
	uint64_t id;
	uint32_t stride;
	uint32_t pixels[64 * 64];
	uint32_t state;
	int cpu_w, cpu_r, gpu_w, gpu_r;
};

static uint32_t next_rng(uint32_t *s)
{
	uint32_t x = *s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*s = x;
	return x;
}

static void run_fuzz_vs_reference(enum way way)
{
	struct nx2_buffers_config cfg = {
		.backend = backend_of(way),
		.headless_gl = 1,
		.pace_60hz = 0,
	};
	CHECK(nx2_buffers_init(&cfg) == 0, "fuzz init");

	struct prod_gl pg;
	CHECK(prod_gl_open(&pg) == 0, "fuzz prod gl");

	struct ref_buf refs[6];
	memset(refs, 0, sizeof(refs));
	uint32_t rng = 0x12345678U;
	uint64_t seen_skip_up = 0, seen_skip_dn = 0;

	for (int step = 0; step < 1500; step++) {
		int idx = (int)(next_rng(&rng) % 6U);
		struct ref_buf *r = &refs[idx];
		int op = (int)(next_rng(&rng) % 8U);

		if (!r->alive || op == 0) {
			if (!r->alive) {
				struct nx2p_gfx_buffer b = {
					.width = 64, .height = 64, .layers = 1, .format = NX2P_FMT_RGBA_8888
				};
				CHECK(nx2h_buf_alloc(&b) == 0, "fuzz alloc");
				memset(r, 0, sizeof(*r));
				r->alive = 1;
				r->id = b.id;
				r->stride = b.stride;
				r->state = NX2P_BUF_CPU_VALID;
				CHECK(nx2h_buf_state(r->id) == r->state, "fuzz alloc state");
			}
			continue;
		}

		switch (op) {
		case 1: /* access READ */
			if (r->gpu_w) {
				CHECK(nx2h_buf_access(r->id, 1, NX2P_ACCESS_READ, &(uint64_t){0}) == -EBUSY,
				      "fuzz read vs gpu write -> EBUSY");
			} else {
				uint64_t addr = 0;
				struct nx2_buffers_stats b0, b1;
				nx2_buffers_stats(&b0);
				CHECK(nx2h_buf_access(r->id, 1, NX2P_ACCESS_READ, &addr) == 0, "fuzz access read");
				nx2_buffers_stats(&b1);
				if (r->state & NX2P_BUF_CPU_VALID)
					seen_skip_dn += (b1.skipped_downloads > b0.skipped_downloads);
				else
					r->state |= NX2P_BUF_CPU_VALID;
				const uint32_t *px = (const uint32_t *)(uintptr_t)addr;
				for (uint32_t y = 0; y < 64; y++) {
					for (uint32_t x = 0; x < 64; x++) {
						if (px[y * r->stride + x] != r->pixels[y * 64 + x]) {
							fprintf(stderr, "FAIL fuzz pixel mismatch step=%d\n", step);
							g_fails++;
							y = 64;
							break;
						}
					}
				}
				CHECK(nx2h_buf_access(r->id, 0, NX2P_ACCESS_READ, NULL) == 0, "fuzz access read end");
				CHECK(nx2h_buf_state(r->id) == r->state, "fuzz read state match");
			}
			break;
		case 2: /* access WRITE */
			if (r->gpu_w || r->gpu_r) {   /* the CPU may be there several times */
				CHECK(nx2h_buf_access(r->id, 1, NX2P_ACCESS_WRITE, &(uint64_t){0}) == -EBUSY,
				      "fuzz write busy");
			} else {
				uint64_t addr = 0;
				CHECK(nx2h_buf_access(r->id, 1, NX2P_ACCESS_WRITE, &addr) == 0, "fuzz write begin");
				uint32_t c = rgba_px((uint8_t)step, (uint8_t)(step >> 4), 0xAB, 255);
				uint32_t *px = (uint32_t *)(uintptr_t)addr;
				for (uint32_t y = 0; y < 64; y++) {
					for (uint32_t x = 0; x < 64; x++) {
						px[y * r->stride + x] = c;
						r->pixels[y * 64 + x] = c;
					}
				}
				CHECK(nx2h_buf_access(r->id, 0, NX2P_ACCESS_WRITE, NULL) == 0, "fuzz write end");
				r->state = NX2P_BUF_CPU_VALID;
				CHECK(nx2h_buf_state(r->id) == r->state, "fuzz write state match");
			}
			break;
		case 3: /* gpu WRITE */
			if (r->cpu_w || r->cpu_r || r->gpu_w || r->gpu_r) {
				CHECK(nx2h_buf_gpu_begin(r->id, 1) == -EBUSY, "fuzz gpu write busy");
			} else {
				struct nx2_buffers_stats b0, b1;
				nx2_buffers_stats(&b0);
				GLuint t = prod_gl_texture(&pg, r->id);
				CHECK(t != 0, "fuzz buf texture");
				CHECK(nx2h_buf_gpu_begin(r->id, 1) == 0, "fuzz gpu write begin");
				nx2_buffers_stats(&b1);
				if (r->state & NX2P_BUF_GPU_VALID)
					seen_skip_up += (b1.skipped_uploads > b0.skipped_uploads);
				uint32_t c = rgba_px((uint8_t)(step * 3), (uint8_t)(step * 7), 0x55, 255);
				glBindFramebuffer(GL_FRAMEBUFFER, pg.fbo);
				glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
				glViewport(0, 0, 64, 64);
				glClearColor((c & 0xFFU) / 255.0f, ((c >> 8) & 0xFFU) / 255.0f,
					     ((c >> 16) & 0xFFU) / 255.0f, 1.0f);
				glClear(GL_COLOR_BUFFER_BIT);
				glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
				glBindFramebuffer(GL_FRAMEBUFFER, 0);
				prod_gl_done(t);
				for (uint32_t i = 0; i < 64 * 64; i++)
					r->pixels[i] = c;
				CHECK(nx2h_buf_gpu_end(r->id, 1) == 0, "fuzz gpu write end");
				r->state = NX2P_BUF_GPU_VALID;
				CHECK(nx2h_buf_state(r->id) == r->state, "fuzz gpu write state match");
			}
			break;
		case 4: /* gpu READ (check upload skip when GPU valid) */
			if (r->cpu_w || r->gpu_w) {
				CHECK(nx2h_buf_gpu_begin(r->id, 0) == -EBUSY, "fuzz gpu read busy");
			} else {
				struct nx2_buffers_stats b0, b1;
				nx2_buffers_stats(&b0);
				CHECK(nx2h_buf_gpu_begin(r->id, 0) == 0, "fuzz gpu read begin");
				nx2_buffers_stats(&b1);
				if (r->state & NX2P_BUF_GPU_VALID)
					seen_skip_up += (b1.skipped_uploads > b0.skipped_uploads);
				else
					r->state |= NX2P_BUF_GPU_VALID;
				CHECK(nx2h_buf_gpu_end(r->id, 0) == 0, "fuzz gpu read end");
				CHECK(nx2h_buf_state(r->id) == r->state, "fuzz gpu read state match");
			}
			break;
		case 5: /* invalid end calls must fail cleanly without corrupting state */
			CHECK(nx2h_buf_access(r->id, 0, NX2P_ACCESS_WRITE, NULL) == -EINVAL, "illegal access end");
			CHECK(nx2h_buf_gpu_end(r->id, 1) == -EINVAL, "illegal gpu end");
			CHECK(nx2h_buf_state(r->id) == r->state, "state preserved on illegal op");
			break;
		case 6: /* open read left open across concurrent gpu read */
			if (!r->gpu_w) {
				uint64_t addr = 0;
				CHECK(nx2h_buf_access(r->id, 1, NX2P_ACCESS_READ, &addr) == 0, "concurrent cpu read");
				r->state |= NX2P_BUF_CPU_VALID;
				CHECK(nx2h_buf_gpu_begin(r->id, 0) == 0, "concurrent gpu read");
				r->state |= NX2P_BUF_GPU_VALID;
				CHECK(nx2h_buf_gpu_end(r->id, 0) == 0, "end gpu read");
				CHECK(nx2h_buf_access(r->id, 0, NX2P_ACCESS_READ, NULL) == 0, "end cpu read");
			}
			break;
		case 7:
			nx2h_buf_free(r->id);
			r->alive = 0;
			break;
		}
	}

	for (int i = 0; i < 6; i++)
		if (refs[i].alive)
			nx2h_buf_free(refs[i].id);

	struct nx2_buffers_stats fst;
	nx2_buffers_stats(&fst);
	CHECK(fst.downloads > 0 && fst.uploads > 0 && seen_skip_up > 0 && seen_skip_dn > 0 &&
	      fst.invalid_transitions > 0, "fuzz exercised downloads/uploads/skips/errors");
	CHECK(fst.cpu_bytes == 0U && fst.tex_bytes == 0U && fst.live_count == 0U, "fuzz zero leaks");

	prod_gl_close(&pg);
	nx2_buffers_fini();
}

/* ---- Memory limits (-ENOMEM) ---- */

static void run_limits_test(void)
{
	struct nx2_buffers_config cfg = {
		.max_cpu_bytes = 512ULL * 1024ULL,
		.max_tex_bytes = 256ULL * 1024ULL,
		.backend = NX2_BUF_BACKEND_GL_EGLIMAGE,
		.headless_gl = 1,
	};
	CHECK(nx2_buffers_init(&cfg) == 0, "limits init");

	/* 256x256 RGBA = 256 KiB. First alloc succeeds; second stays under CPU cap,
	 * third hits CPU -ENOMEM! Second GPU alloc hits tex -ENOMEM! */
	struct nx2p_gfx_buffer b1 = { .width = 256, .height = 256, .layers = 1, .format = NX2P_FMT_RGBA_8888 };
	struct nx2p_gfx_buffer b2 = b1, b3 = b1;
	CHECK(nx2h_buf_alloc(&b1) == 0, "limit b1 alloc");
	CHECK(nx2h_buf_alloc(&b2) == 0, "limit b2 alloc");
	CHECK(nx2h_buf_alloc(&b3) == -ENOMEM, "limit b3 hits CPU -ENOMEM");
	CHECK(nx2h_buf_gpu_begin(b1.id, 0) == 0, "limit b1 gpu ok (256 KiB)");
	CHECK(nx2h_buf_gpu_end(b1.id, 0) == 0, "limit b1 gpu end");
	CHECK(nx2h_buf_gpu_begin(b2.id, 0) == -ENOMEM, "limit b2 hits tex -ENOMEM");
	CHECK(nx2h_buf_image(b2.id) == NULL, "limit b2 buf_image NULL on tex cap");

	nx2h_buf_free(b1.id);
	nx2h_buf_free(b2.id);

	struct nx2_buffers_stats st;
	nx2_buffers_stats(&st);
	CHECK(st.cpu_bytes == 0U && st.tex_bytes == 0U && st.live_count == 0U, "limits 0 leak");
	nx2_buffers_fini();
}

/* ---- Many threads want a fresh buffer at once, and buffers end while in use ---- */

struct first_use { pthread_barrier_t *b; uint64_t id; uint32_t tex; int rc; };

static void *first_use_thread(void *raw)
{
	struct first_use *a = (struct first_use *)raw;
	pthread_barrier_wait(a->b);
	a->rc = nx2h_buf_gpu_begin(a->id, 0);
	a->tex = nx2h_buf_texture(a->id);
	if (a->rc == 0)
		a->rc = nx2h_buf_gpu_end(a->id, 0);
	return NULL;
}

static void run_first_use_test(void)
{
	struct nx2_buffers_config cfg = { .backend = NX2_BUF_BACKEND_GL_SHARED, .headless_gl = 1 };
	struct nx2_buffers_stats st;
	struct prod_gl pg;
	CHECK(nx2_buffers_init(&cfg) == 0, "first use init");
	CHECK(nx2h_buf_texture(77) == 0, "no texture for an unknown buffer");
	for (int round = 0; round < 60; round++) {
		struct nx2p_gfx_buffer b = { .width = 64, .height = 64, .layers = 1, .format = NX2P_FMT_RGBA_8888 };
		struct first_use a[6];
		pthread_t th[6];
		pthread_barrier_t bar;
		CHECK(nx2h_buf_alloc(&b) == 0, "first use alloc");
		pthread_barrier_init(&bar, NULL, 6);
		for (int i = 0; i < 6; i++) {
			a[i] = (struct first_use){ .b = &bar, .id = b.id };
			CHECK(pthread_create(&th[i], NULL, first_use_thread, &a[i]) == 0, "first use thread");
		}
		for (int i = 0; i < 6; i++)
			pthread_join(th[i], NULL);
		pthread_barrier_destroy(&bar);
		for (int i = 0; i < 6; i++)
			CHECK(a[i].rc == 0 && a[i].tex != 0 && a[i].tex == a[0].tex, "all get the one texture");
		nx2h_buf_free(b.id);
	}
	CHECK(prod_gl_open(&pg) == 0, "first use producer");
	for (int write = 0; write < 2; write++) {
		struct nx2p_gfx_buffer b = { .width = 64, .height = 64, .layers = 1, .format = NX2P_FMT_RGBA_8888 };
		uint64_t at = 0;
		CHECK(nx2h_buf_alloc(&b) == 0, "alloc");
		CHECK(nx2h_buf_gpu_begin(b.id, write) == 0, "begin before the end of the buffer");
		nx2h_buf_free(b.id);
		CHECK(nx2h_buf_gpu_begin(b.id, 0) == -ENOENT, "a freed buffer begins nothing new");
		CHECK(nx2h_buf_gpu_end(b.id, write) == 0, "but what was begun can end");
		CHECK(nx2h_buf_alloc(&b) == 0, "alloc");
		CHECK(nx2h_buf_access(b.id, 1, write ? NX2P_ACCESS_WRITE : NX2P_ACCESS_READ, &at) == 0, "access before the end");
		nx2h_buf_free(b.id);
		CHECK(nx2h_buf_access(b.id, 0, write ? NX2P_ACCESS_WRITE : NX2P_ACCESS_READ, NULL) == 0, "access can end");
	}
	prod_gl_close(&pg);
	nx2_buffers_stats(&st);
	CHECK(st.cpu_bytes == 0U && st.tex_bytes == 0U && st.live_count == 0U, "first use 0 leak");
	nx2_buffers_fini();
}

/* ---- Every format: what the processor writes the GPU sees, and the other way round ---- */

static float half_to_float(uint16_t h)
{
	int e = h >> 10 & 31, m = h & 1023;
	float v = e ? (float)(1024 + m) / 1024.0f : (float)m / 512.0f;
	for (e -= 15; e > 0; e--) v *= 2.0f;
	for (; e < 0; e++) v /= 2.0f;
	return h >> 15 ? -v : v;
}

/* one pixel as RGBA with 8 bits each */
static uint32_t pixel_of(uint32_t fmt, const uint8_t *p)
{
	uint32_t v;
	uint16_t s, half[4];
	switch (fmt) {
	case NX2P_FMT_RGB_565:
		memcpy(&s, p, 2);
		return rgba_px((uint8_t)((s >> 11) * 255 / 31), (uint8_t)((s >> 5 & 63) * 255 / 63), (uint8_t)((s & 31) * 255 / 31), 255);
	case NX2P_FMT_RGBA_1010102:
		memcpy(&v, p, 4);
		return rgba_px((uint8_t)((v & 1023) >> 2), (uint8_t)((v >> 10 & 1023) >> 2), (uint8_t)((v >> 20 & 1023) >> 2), (uint8_t)((v >> 30) * 85));
	case NX2P_FMT_RGBA_FP16:
		memcpy(half, p, 8);
		return rgba_px((uint8_t)(half_to_float(half[0]) * 255.0f + 0.5f), (uint8_t)(half_to_float(half[1]) * 255.0f + 0.5f),
			       (uint8_t)(half_to_float(half[2]) * 255.0f + 0.5f), (uint8_t)(half_to_float(half[3]) * 255.0f + 0.5f));
	case NX2P_FMT_R_8:
		return rgba_px(p[0], 0, 0, 255);
	default:
		memcpy(&v, p, 4);
		if (fmt == NX2P_FMT_BGRA_8888)
			v = (v & 0xFF00FF00U) | (v >> 16 & 255U) | (v & 255U) << 16;
		return fmt == NX2P_FMT_RGBX_8888 ? v | 0xFF000000U : v;
	}
}

static int near_px(uint32_t a, uint32_t b, int by)
{
	for (int s = 0; s < 32; s += 8)
		if (abs((int)(a >> s & 255) - (int)(b >> s & 255)) > by)
			return 0;
	return 1;
}

static void run_formats_test(enum way way)
{
	static const struct { uint32_t fmt, bytes; uint8_t px[2][8]; } f[] = {	/* two pixels: orange, half clear blue */
		{ NX2P_FMT_RGBA_8888, 4, { { 255, 128, 0, 255 }, { 0, 0, 255, 128 } } },
		{ NX2P_FMT_RGBX_8888, 4, { { 255, 128, 0, 7 }, { 0, 0, 255, 0 } } },
		{ NX2P_FMT_BGRA_8888, 4, { { 0, 128, 255, 255 }, { 255, 0, 0, 128 } } },
		{ NX2P_FMT_RGB_565, 2, { { 0x00, 0xFC }, { 0x1F, 0x00 } } },
		{ NX2P_FMT_RGBA_1010102, 4, { { 0xFF, 0x03, 0x08, 0xC0 }, { 0x00, 0x00, 0xF0, 0x7F } } },
		{ NX2P_FMT_RGBA_FP16, 8, { { 0x00, 0x3C, 0x00, 0x38, 0, 0, 0x00, 0x3C }, { 0, 0, 0, 0, 0x00, 0x3C, 0x00, 0x38 } } },
		{ NX2P_FMT_R_8, 1, { { 200 }, { 3 } } },
	};
	const uint32_t W = 37, H = 9;	/* an odd width: rows are longer than the picture */
	struct nx2_buffers_config cfg = { .backend = backend_of(way), .headless_gl = 1 };
	struct prod_gl pg;
	CHECK(nx2_buffers_init(&cfg) == 0, "formats init");
	CHECK(prod_gl_open(&pg) == 0, "formats producer");
	GLuint rb = 0, dst = 0, src = 0;
	glGenRenderbuffers(1, &rb);
	glBindRenderbuffer(GL_RENDERBUFFER, rb);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, (GLsizei)W, (GLsizei)H);
	glGenFramebuffers(1, &dst);
	glGenFramebuffers(1, &src);
	for (size_t i = 0; i < sizeof(f) / sizeof(*f); i++) {
		struct nx2p_gfx_buffer b = { .width = W, .height = H, .layers = 1, .format = f[i].fmt };
		uint64_t at = 0;
		uint32_t *px = calloc((size_t)W * H, 4);
		int wrong = 0;
		CHECK(px && nx2h_buf_alloc(&b) == 0, "format alloc");
		CHECK(nx2h_buf_access(b.id, 1, NX2P_ACCESS_WRITE, &at) == 0, "format write");
		for (uint32_t y = 0; y < H; y++)
			for (uint32_t x = 0; x < b.stride; x++)
				memcpy((uint8_t *)(uintptr_t)at + ((size_t)y * b.stride + x) * f[i].bytes, f[i].px[x < W ? (x ^ y) & 1 : 0], f[i].bytes);
		CHECK(nx2h_buf_access(b.id, 0, NX2P_ACCESS_WRITE, NULL) == 0, "format write end");

		/* the GPU's view of it */
		CHECK(nx2h_buf_gpu_begin(b.id, 0) == 0, "format gpu read");
		GLuint t = prod_gl_texture(&pg, b.id);
		CHECK(t != 0, "format texture");
		glBindFramebuffer(GL_READ_FRAMEBUFFER, src);
		glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
		CHECK(glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "format can be drawn to");
		if (f[i].fmt == NX2P_FMT_RGBA_FP16) {	/* no blit from floating point; compare what the CPU gets back below */
			CHECK(nx2h_buf_gpu_end(b.id, 0) == 0, "format gpu read end");
		} else {
			glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst);
			glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
			glBlitFramebuffer(0, 0, (GLint)W, (GLint)H, 0, 0, (GLint)W, (GLint)H, GL_COLOR_BUFFER_BIT, GL_NEAREST);
			glBindFramebuffer(GL_READ_FRAMEBUFFER, dst);
			glReadPixels(0, 0, (GLsizei)W, (GLsizei)H, GL_RGBA, GL_UNSIGNED_BYTE, px);
			CHECK(glGetError() == GL_NO_ERROR, "format blit");
			CHECK(nx2h_buf_gpu_end(b.id, 0) == 0, "format gpu read end");
			for (uint32_t y = 0; y < H; y++)
				for (uint32_t x = 0; x < W; x++) {
					uint32_t want = pixel_of(f[i].fmt, f[i].px[(x ^ y) & 1]), got = px[y * W + x];
					if (f[i].fmt == NX2P_FMT_RGBX_8888)
						got |= 0xFF000000U;	/* a blit takes the X as it is, samplers do not */
					wrong += !near_px(got, want, 4);
				}
		}

		/* the GPU draws, the CPU reads */
		CHECK(nx2h_buf_gpu_begin(b.id, 1) == 0, "format gpu write");
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, src);
		glDisable(GL_SCISSOR_TEST);
		glClearColor(0.0f, 1.0f, 0.0f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
		glEnable(GL_SCISSOR_TEST);
		glScissor(3, 2, 1, 1);
		glClearColor(1.0f, 0.0f, 1.0f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
		glDisable(GL_SCISSOR_TEST);
		CHECK(nx2h_buf_gpu_end(b.id, 1) == 0, "format gpu write end");
		CHECK(nx2h_buf_access(b.id, 1, NX2P_ACCESS_READ, &at) == 0, "format read");
		for (uint32_t y = 0; y < H; y++)
			for (uint32_t x = 0; x < W; x++) {
				uint32_t got = pixel_of(f[i].fmt, (const uint8_t *)(uintptr_t)at + ((size_t)y * b.stride + x) * f[i].bytes);
				uint32_t want = x == 3 && y == 2 ? rgba_px(255, 0, 255, 255) : rgba_px(0, 255, 0, 255);
				if (f[i].fmt == NX2P_FMT_R_8)
					want &= 0xFF0000FFU;
				wrong += !near_px(got, want, 1);
			}
		CHECK(nx2h_buf_access(b.id, 0, NX2P_ACCESS_READ, NULL) == 0, "format read end");
		if (wrong)
			fprintf(stderr, "format %#x: %d wrong pixels\n", f[i].fmt, wrong);
		CHECK(wrong == 0, "every pixel of the format");
		glBindFramebuffer(GL_FRAMEBUFFER, src);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		prod_gl_done(t);
		nx2h_buf_free(b.id);
		free(px);
	}
	/* what videos write is converted on its way into the texture (yuv.c); nobody draws into it */
	struct nx2p_gfx_buffer yuv = { .width = 64, .height = 64, .layers = 1, .format = NX2P_FMT_YCBCR_420_888 };
	CHECK(nx2h_buf_alloc(&yuv) == 0 && nx2h_buf_gpu_begin(yuv.id, 0) == 0 && nx2h_buf_gpu_end(yuv.id, 0) == 0, "yuv becomes a texture");
	nx2h_buf_free(yuv.id);
	/* what cannot be a texture says so, and does not run past its end */
	struct nx2p_gfx_buffer blob = { .width = 64, .height = 1, .layers = 1, .format = NX2P_FMT_BLOB };
	CHECK(nx2h_buf_alloc(&blob) == 0 && nx2h_buf_gpu_begin(blob.id, 0) == -EINVAL, "a blob is refused as a texture");
	nx2h_buf_free(blob.id);
	glDeleteFramebuffers(1, &src);
	glDeleteFramebuffers(1, &dst);
	glDeleteRenderbuffers(1, &rb);
	prod_gl_close(&pg);
	struct nx2_buffers_stats st;
	nx2_buffers_stats(&st);
	CHECK(st.cpu_bytes == 0U && st.tex_bytes == 0U && st.live_count == 0U, "formats 0 leak");
	nx2_buffers_fini();
}

int main(int argc, char **argv)
{
	const char *part = argc > 1 ? argv[1] : "";	/* one part alone, so that they can run side by side */
#define PART(name) (!*part || !strcmp(part, (name)))
	struct nx2diag_options dopt = { .app = "NX2MesaTest", .version = "0.1", .build_id = "wp32" };
	nx2diag_open(&dopt, NULL);

	if (PART("images"))
		run_1000_frames_test(IMAGES); /* Full GL + EGLImage path (1000 frames) */
	if (PART("copies"))
		run_1000_frames_test(COPIES); /* CPU-copy fallback path (1000 frames) */
	if (PART("shared"))
		run_1000_frames_test(SHARED); /* one group of contexts, as measured on the console */
	if (PART("states")) {
		run_fuzz_vs_reference(IMAGES); /* Randomized state machine vs reference model */
		run_fuzz_vs_reference(SHARED);
		run_first_use_test();
		run_brightness_test();
		run_formats_test(IMAGES);
		run_formats_test(SHARED);
		run_limits_test();       /* Memory caps (-ENOMEM) & lazy textures */
	}

	nx2diag_close("mesa test done");
	if (g_fails) {
		fprintf(stderr, "composer_buffers_mesa: %d failure(s)\n", g_fails);
		return 1;
	}
	printf("composer_buffers_mesa: all checks passed\n");
	return 0;
}
