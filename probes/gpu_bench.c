/* SPDX-License-Identifier: GPL-2.0-or-later
 * M8 Steps 3, 4, and 5: copy baseline, 180-frame presentation, multi-context.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Step 4 window presentation order follows NX2PC verbatim:
 *   - host/horizon/gpu_ouncevk.c:865-935  (nwindowGetDefault, nwindowSetDimensions,
 *     eglBindAPI, eglChooseConfig WINDOW_BIT ES3 RGBA8, eglCreateWindowSurface,
 *     eglCreateContext, eglMakeCurrent, eglSwapInterval(1), shaders, quad)
 *   - host/horizon/gpu_ouncevk.c:962-971  (draw + eglSwapBuffers)
 *   - host/horizon/gpu_ouncevk.c:815-835  (scr_teardown)
 * On PC (non-Switch2), Step 4 runs against a 1280x720 Pbuffer surface instead.
 */
#include "gpu_m8.h"
#include "gpu_util.h"

#if defined(NX2_WITH_OUNCEVK_GL) || defined(NX2P_HAVE_EGL)

#include <stdlib.h>
#include <string.h>

#ifdef NX2_SWITCH2
#include <switch.h>
#endif

#include "app.h"
#include "nx2host.h"
#include "nx2p_log.h"
#include "probe.h"

#define COPY_ITERS       60
#define PRESENT_FRAMES   180
#define LATE_FRAME_NS    20000000ULL
#define MULTI_THREADS    8
#define MULTI_FRAMES     10
#define MULTI_TEX_SIZE   256
#define LEAK_CYCLES      20

#ifdef NX2_SWITCH2
#define MULTI_STACK_SIZE (512U * 1024U)
#else
#define MULTI_STACK_SIZE (2048U * 1024U)
#endif

static const char bar_vs[] =
	"#version 300 es\n"
	"layout(location = 0) in vec2 a_pos;\n"
	"out vec2 v_uv;\n"
	"void main() {\n"
	"  v_uv = a_pos * 0.5 + 0.5;\n"
	"  gl_Position = vec4(a_pos, 0.0, 1.0);\n"
	"}\n";

static const char bar_fs[] =
	"#version 300 es\n"
	"precision mediump float;\n"
	"in vec2 v_uv;\n"
	"uniform float u_bar;\n"
	"out vec4 o_col;\n"
	"void main() {\n"
	"  float d = abs(v_uv.x - u_bar);\n"
	"  if (d < 0.06) {\n"
	"    vec3 c = vec3(0.5 + 0.5 * sin(6.28318 * (u_bar + 0.0)),\n"
	"                  0.5 + 0.5 * sin(6.28318 * (u_bar + 0.333)),\n"
	"                  0.5 + 0.5 * sin(6.28318 * (u_bar + 0.666)));\n"
	"    o_col = vec4(c, 1.0);\n"
	"  } else {\n"
	"    o_col = vec4(0.08, 0.10, 0.14, 1.0);\n"
	"  }\n"
	"}\n";

static const char solid_vs[] =
	"#version 300 es\n"
	"layout(location = 0) in vec2 a_pos;\n"
	"void main() {\n"
	"  gl_Position = vec4(a_pos, 0.0, 1.0);\n"
	"}\n";

static const char solid_fs[] =
	"#version 300 es\n"
	"precision mediump float;\n"
	"uniform vec4 u_col;\n"
	"out vec4 o_col;\n"
	"void main() {\n"
	"  o_col = u_col;\n"
	"}\n";

/* ---- Step 3: copy baseline (glReadPixels + glTexSubImage2D) ---- */
void gpu_step_copy_bench(const struct gpu_env *env)
{
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_GPU, GPU_PH("COPY"), "60x glReadPixels + 60x glTexSubImage2D (%dx%d)", GPU_W, GPU_H);

	struct gpu_offscreen off = { .ctx = EGL_NO_CONTEXT, .pbuf = EGL_NO_SURFACE };
	uint8_t *buf = calloc((size_t)GPU_W * (size_t)GPU_H, 4);
	if (!buf) {
		(void)nx2p_end(&s, 0, 1, "calloc 1280x720 RGBA8 buffer failed");
		return;
	}
	if (gpu_offscreen_open(env, &off, GPU_PH("COPY")) != 0) {
		free(buf);
		(void)nx2p_end(&s, 0, (uint64_t)(unsigned)eglGetError(), "offscreen context open failed");
		return;
	}

	GLuint fbo_tex = 0, fbo = 0, up_tex = 0;
	if (gpu_target_create(GPU_W, GPU_H, NULL, &fbo_tex, &fbo, GPU_PH("COPY")) != 0 ||
	    gpu_target_create(GPU_W, GPU_H, NULL, &up_tex, NULL, GPU_PH("COPY")) != 0) {
		if (fbo)
			glDeleteFramebuffers(1, &fbo);
		if (fbo_tex)
			glDeleteTextures(1, &fbo_tex);
		if (up_tex)
			glDeleteTextures(1, &up_tex);
		(void)gpu_offscreen_close(env, &off, GPU_PH("COPY"));
		free(buf);
		(void)nx2p_end(&s, 0, 1, "target creation failed");
		return;
	}

	/* Warmup: trigger backing allocation before timing. */
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glViewport(0, 0, GPU_W, GPU_H);
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	for (int w = 0; w < 2; w++) {
		glClearColor(0.2f, 0.4f, 0.6f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
		glReadPixels(0, 0, GPU_W, GPU_H, GL_RGBA, GL_UNSIGNED_BYTE, buf);
		glBindTexture(GL_TEXTURE_2D, up_tex);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, GPU_W, GPU_H, GL_RGBA, GL_UNSIGNED_BYTE, buf);
	}
	glFinish();

	uint64_t read_ns[COPY_ITERS];
	uint64_t upload_ns[COPY_ITERS];
	size_t n_read = 0, n_up = 0;
	int px_ok = 1;

	for (int i = 0; i < COPY_ITERS; i++) {
		if (nx2p_app_exit_wanted())
			break;
		uint8_t expect_r = (uint8_t)(40 + (i * 3) % 180);
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);
		glClearColor(expect_r / 255.0f, 0.5f, 0.25f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);

		uint64_t t0 = nx2h_monotonic_ns();
		glReadPixels(0, 0, GPU_W, GPU_H, GL_RGBA, GL_UNSIGNED_BYTE, buf);
		uint64_t dt = nx2h_monotonic_ns() - t0;
		read_ns[n_read++] = dt;

		/* Verify pixel data actually came back from the cleared FBO. */
		uint8_t want[4] = { expect_r, 128, 64, 255 };
		if (!gpu_pixel_matches(buf, want, 2))
			px_ok = 0;
		if ((i % 5) == 4)
			nx2p_beat();
	}

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glBindTexture(GL_TEXTURE_2D, up_tex);
	for (int i = 0; i < COPY_ITERS; i++) {
		if (nx2p_app_exit_wanted())
			break;
		buf[0] = (uint8_t)(i & 0xff);
		uint64_t t0 = nx2h_monotonic_ns();
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, GPU_W, GPU_H, GL_RGBA, GL_UNSIGNED_BYTE, buf);
		uint64_t dt = nx2h_monotonic_ns() - t0;
		upload_ns[n_up++] = dt;
		if ((i % 5) == 4)
			nx2p_beat();
	}
	glBindTexture(GL_TEXTURE_2D, 0);
	glFinish();

	int errs = gpu_check_errors(GPU_PH("COPY"), "step3_gl", 1);
	glDeleteFramebuffers(1, &fbo);
	glDeleteTextures(1, &fbo_tex);
	glDeleteTextures(1, &up_tex);
	if (gpu_offscreen_close(env, &off, GPU_PH("COPY")) != 0)
		errs++;
	free(buf);
	errs += gpu_check_errors(GPU_PH("COPY"), "step3_end", 0);

	if (n_read > 0) {
		uint64_t rp50 = gpu_percentile_u64(read_ns, n_read, 50);
		uint64_t rp99 = gpu_percentile_u64(read_ns, n_read, 99);
		nx2p_put_u64(GPU_PH("COPY"), "m8.readpixels_ns_p50", rp50, "ns");
		NX2P_INFO(NX2P_GPU, GPU_PH("COPY"), "glReadPixels n=%zu p50=%llu ns p99=%llu ns px_ok=%d",
			  n_read, (unsigned long long)rp50, (unsigned long long)rp99, px_ok);
	}
	if (n_up > 0) {
		uint64_t up50 = gpu_percentile_u64(upload_ns, n_up, 50);
		uint64_t up99 = gpu_percentile_u64(upload_ns, n_up, 99);
		nx2p_put_u64(GPU_PH("COPY"), "m8.upload_ns_p50", up50, "ns");
		NX2P_INFO(NX2P_GPU, GPU_PH("COPY"), "glTexSubImage2D n=%zu p50=%llu ns p99=%llu ns",
			  n_up, (unsigned long long)up50, (unsigned long long)up99);
	}
	int ok = errs == 0 && px_ok && n_read == COPY_ITERS && n_up == COPY_ITERS;
	(void)nx2p_end(&s, ok, (uint64_t)errs, "read=%zu upload=%zu px_ok=%d", n_read, n_up, px_ok);
}

/* ---- Step 4: presentation (180 frames at 1280x720, moving color bar) ---- */
void gpu_step_present(const struct gpu_env *env)
{
	struct nx2p_step s;
#ifdef NX2_SWITCH2
	const char *mode = "window";
#else
	const char *mode = "pbuffer";
#endif
	nx2p_begin(&s, NX2P_GPU, GPU_PH("PRESENT"), "%s %dx%d, %d frames, eglSwapInterval(1)",
		   mode, GPU_W, GPU_H, PRESENT_FRAMES);

	EGLSurface surf = EGL_NO_SURFACE;
	EGLContext ctx = EGL_NO_CONTEXT;
	GLuint prog = 0, vao = 0, vbo = 0;
	uint64_t frame_ns[PRESENT_FRAMES];
	size_t n_frames = 0;
	uint64_t frames_late = 0;
	uint64_t present_errors = 0;
	int setup_ok = 0;

	/* Exact NX2PC sequence: host/horizon/gpu_ouncevk.c:865-901. */
#ifdef NX2_SWITCH2
	NWindow *win = nwindowGetDefault();
	Result wr = nwindowSetDimensions(win, GPU_W, GPU_H);
	if (R_FAILED(wr))
		NX2P_WARN(NX2P_GPU, GPU_PH("PRESENT"), "nwindowSetDimensions(%d, %d) rc=%#x", GPU_W, GPU_H, wr);
	static const EGLint cfg_attr[] = {
		EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
		EGL_DEPTH_SIZE, 0,
		EGL_NONE
	};
#else
	static const EGLint cfg_attr[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
		EGL_DEPTH_SIZE, 0,
		EGL_NONE
	};
#endif
	static const EGLint ctx_attr[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE };
	EGLConfig cfg = NULL;
	EGLint ncfg = 0;

	if (!eglBindAPI(EGL_OPENGL_ES_API)) {
		NX2P_WARN(NX2P_GPU, GPU_PH("PRESENT"), "eglBindAPI failed (%#x)", (unsigned)eglGetError());
		present_errors++;
		goto teardown;
	}
	if (!eglChooseConfig(env->dpy, cfg_attr, &cfg, 1, &ncfg) || ncfg < 1) {
		NX2P_WARN(NX2P_GPU, GPU_PH("PRESENT"), "eglChooseConfig(%s) failed (%#x)",
			  mode, (unsigned)eglGetError());
		present_errors++;
		goto teardown;
	}
#ifdef NX2_SWITCH2
	surf = eglCreateWindowSurface(env->dpy, cfg, (EGLNativeWindowType)win, NULL);
#else
	static const EGLint pb_attr[] = { EGL_WIDTH, GPU_W, EGL_HEIGHT, GPU_H, EGL_NONE };
	surf = eglCreatePbufferSurface(env->dpy, cfg, pb_attr);
#endif
	if (surf == EGL_NO_SURFACE) {
		NX2P_WARN(NX2P_GPU, GPU_PH("PRESENT"), "surface creation (%s) failed (%#x)",
			  mode, (unsigned)eglGetError());
		present_errors++;
		goto teardown;
	}
	ctx = eglCreateContext(env->dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
	if (ctx == EGL_NO_CONTEXT) {
		NX2P_WARN(NX2P_GPU, GPU_PH("PRESENT"), "eglCreateContext failed (%#x)", (unsigned)eglGetError());
		present_errors++;
		goto teardown;
	}
	if (!eglMakeCurrent(env->dpy, surf, surf, ctx)) {
		NX2P_WARN(NX2P_GPU, GPU_PH("PRESENT"), "eglMakeCurrent failed (%#x)", (unsigned)eglGetError());
		present_errors++;
		goto teardown;
	}
	if (!eglSwapInterval(env->dpy, 1)) {
		EGLint ee = eglGetError();
#ifdef NX2_SWITCH2
		NX2P_WARN(NX2P_GPU, GPU_PH("PRESENT"), "eglSwapInterval(1) failed (%#x %s)",
			  (unsigned)ee, gpu_egl_err_str((unsigned)ee));
		present_errors++;
#else
		/* EGL spec allows eglSwapInterval to be a no-op or fail on Pbuffers. */
		NX2P_INFO(NX2P_GPU, GPU_PH("PRESENT"), "eglSwapInterval(1) on pbuffer returned false (%#x)",
			  (unsigned)ee);
#endif
	}

	prog = gpu_build_program(GPU_PH("PRESENT"), bar_vs, bar_fs);
	if (!prog || gpu_quad_create(&vao, &vbo) != 0) {
		NX2P_WARN(NX2P_GPU, GPU_PH("PRESENT"), "shader/quad setup failed");
		present_errors++;
		goto teardown;
	}
	GLint u_bar = glGetUniformLocation(prog, "u_bar");
	glUseProgram(prog);
	glBindVertexArray(vao);
	glViewport(0, 0, GPU_W, GPU_H);
	glDisable(GL_BLEND);
	if (gpu_check_errors(GPU_PH("PRESENT"), "setup", 1) != 0) {
		present_errors++;
		goto teardown;
	}
	setup_ok = 1;

	for (int i = 0; i < PRESENT_FRAMES; i++) {
		if (nx2p_app_exit_wanted())
			break;
		uint64_t f0 = nx2h_monotonic_ns();
		glUniform1f(u_bar, (float)i / (float)PRESENT_FRAMES);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
#ifndef NX2_SWITCH2
		/* Force actual rendering work on Pbuffer where SwapBuffers is a no-op. */
		glFinish();
#endif
		EGLBoolean sw = eglSwapBuffers(env->dpy, surf);
		uint64_t dt = nx2h_monotonic_ns() - f0;
		if (!sw) {
			EGLint ee = eglGetError();
			if (present_errors < 5)
				NX2P_WARN(NX2P_GPU, GPU_PH("PRESENT"), "frame %d eglSwapBuffers failed (%#x %s)",
					  i, (unsigned)ee, gpu_egl_err_str((unsigned)ee));
			present_errors++;
		}
		GLenum ge = glGetError();
		if (ge != GL_NO_ERROR) {
			if (present_errors < 5)
				NX2P_WARN(NX2P_GPU, GPU_PH("PRESENT"), "frame %d glGetError=%#x (%s)",
					  i, (unsigned)ge, gpu_gl_err_str((unsigned)ge));
			present_errors++;
		}
		frame_ns[n_frames++] = dt;
		if (dt > LATE_FRAME_NS)
			frames_late++;
		if ((i % 15) == 14)
			nx2p_beat();
	}
	glBindVertexArray(0);
	glFinish();

teardown:
	/* Exact NX2PC scr_teardown order: host/horizon/gpu_ouncevk.c:815-835. */
	if (ctx != EGL_NO_CONTEXT && surf != EGL_NO_SURFACE && eglGetCurrentContext() == ctx) {
		gpu_quad_destroy(&vao, &vbo);
		if (prog)
			glDeleteProgram(prog);
		if (gpu_check_errors(GPU_PH("PRESENT"), "teardown_gl", 1) != 0)
			present_errors++;
	}
	if (!eglMakeCurrent(env->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT)) {
		NX2P_WARN(NX2P_GPU, GPU_PH("PRESENT"), "teardown eglMakeCurrent failed (%#x)",
			  (unsigned)eglGetError());
		present_errors++;
	}
	if (ctx != EGL_NO_CONTEXT) {
		if (!eglDestroyContext(env->dpy, ctx)) {
			NX2P_WARN(NX2P_GPU, GPU_PH("PRESENT"), "eglDestroyContext failed (%#x)",
				  (unsigned)eglGetError());
			present_errors++;
		}
	}
	if (surf != EGL_NO_SURFACE) {
		if (!eglDestroySurface(env->dpy, surf)) {
			NX2P_WARN(NX2P_GPU, GPU_PH("PRESENT"), "eglDestroySurface failed (%#x)",
				  (unsigned)eglGetError());
			present_errors++;
		}
	}
	if (gpu_check_errors(GPU_PH("PRESENT"), "step4_end", 0) != 0)
		present_errors++;

	int ok = setup_ok && n_frames == PRESENT_FRAMES && present_errors == 0;
	nx2p_put_bool(GPU_PH("PRESENT"), "m8.present_ok", ok);
	if (n_frames > 0) {
		uint64_t fp50 = gpu_percentile_u64(frame_ns, n_frames, 50);
		uint64_t fp99 = gpu_percentile_u64(frame_ns, n_frames, 99);
		nx2p_put_u64(GPU_PH("PRESENT"), "m8.frame_ns_p50", fp50, "ns");
		nx2p_put_u64(GPU_PH("PRESENT"), "m8.frame_ns_p99", fp99, "ns");
		NX2P_INFO(NX2P_GPU, GPU_PH("PRESENT"), "mode=%s frames=%zu p50=%llu ns p99=%llu ns late=%llu err=%llu",
			  mode, n_frames, (unsigned long long)fp50, (unsigned long long)fp99,
			  (unsigned long long)frames_late, (unsigned long long)present_errors);
	}
	nx2p_put_u64(GPU_PH("PRESENT"), "m8.frames_late", frames_late, "");
	nx2p_put_u64(GPU_PH("PRESENT"), "m8.present_errors", present_errors, "");
	(void)nx2p_end(&s, ok, present_errors, "frames=%zu/%d late=%llu", n_frames, PRESENT_FRAMES,
		       (unsigned long long)frames_late);
}

/* ---- Step 5A: 8 concurrent contexts in 8 threads ---- */
struct multi_shared {
	const struct gpu_env *env;
	volatile uint32_t arrived;
	volatile uint32_t go;
	volatile uint32_t finished;
	int expected;
};

struct multi_worker {
	struct multi_shared *sh;
	int id;
	int ok;
	int errors;
};

static void multi_thread_main(void *arg)
{
	struct multi_worker *w = arg;
	struct multi_shared *sh = w->sh;
	const struct gpu_env *env = sh->env;
	struct gpu_offscreen off = { .ctx = EGL_NO_CONTEXT, .pbuf = EGL_NO_SURFACE };
	GLuint prog = 0, vao = 0, vbo = 0, tex = 0, fbo = 0;
	char tname[8];

	nx2p_snprintf(tname, sizeof(tname), "gpu%d", w->id);
	nx2p_thread_name(tname);
	nx2p_note("M8 multi init");

	int ready = 0;
	if (gpu_offscreen_open(env, &off, GPU_PH("MULTI")) == 0) {
		prog = gpu_build_program(GPU_PH("MULTI"), solid_vs, solid_fs);
		if (prog && gpu_quad_create(&vao, &vbo) == 0 &&
		    gpu_target_create(MULTI_TEX_SIZE, MULTI_TEX_SIZE, NULL, &tex, &fbo, GPU_PH("MULTI")) == 0)
			ready = 1;
	}
	if (!ready)
		w->errors++;

	/* Signal arrival even on setup failure so sibling threads never deadlock. */
	__atomic_fetch_add(&sh->arrived, 1, __ATOMIC_ACQ_REL);
	nx2h_wake_address(&sh->arrived, 2);

	uint64_t dl = nx2h_monotonic_ns() + 10000000000ULL;
	while (!__atomic_load_n(&sh->go, __ATOMIC_ACQUIRE) && !nx2p_app_exit_wanted() && nx2h_monotonic_ns() < dl)
		(void)nx2h_wait_on_address(&sh->go, 0, 50000000LL);

	int draw_ok = ready;
	if (ready && !nx2p_app_exit_wanted()) {
		GLint u_col = glGetUniformLocation(prog, "u_col");
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);
		glUseProgram(prog);
		glBindVertexArray(vao);
		glViewport(0, 0, MULTI_TEX_SIZE, MULTI_TEX_SIZE);
		glDisable(GL_BLEND);
		glPixelStorei(GL_PACK_ALIGNMENT, 4);

		for (int f = 0; f < MULTI_FRAMES; f++) {
			if (nx2p_app_exit_wanted()) {
				draw_ok = 0;
				break;
			}
			uint8_t want[4] = {
				(uint8_t)(24 + w->id * 28),
				(uint8_t)(30 + f * 20),
				(uint8_t)(230 - w->id * 24),
				255,
			};
			glUniform4f(u_col, want[0] / 255.0f, want[1] / 255.0f, want[2] / 255.0f, 1.0f);
			glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
			glFinish();
			uint8_t got[4] = { 0, 0, 0, 0 };
			glReadPixels(MULTI_TEX_SIZE / 2, MULTI_TEX_SIZE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, got);
			if (!gpu_pixel_matches(got, want, 2)) {
				NX2P_WARN(NX2P_GPU, GPU_PH("MULTI"),
					  "worker %d frame %d got=(%u,%u,%u,%u) want=(%u,%u,%u,%u)",
					  w->id, f, got[0], got[1], got[2], got[3],
					  want[0], want[1], want[2], want[3]);
				draw_ok = 0;
				w->errors++;
				break;
			}
		}
		glBindVertexArray(0);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
	}

	if (off.ctx != EGL_NO_CONTEXT) {
		glFinish();
		if (fbo)
			glDeleteFramebuffers(1, &fbo);
		if (tex)
			glDeleteTextures(1, &tex);
		gpu_quad_destroy(&vao, &vbo);
		if (prog)
			glDeleteProgram(prog);
		w->errors += gpu_check_errors(GPU_PH("MULTI"), tname, 1);
		if (gpu_offscreen_close(env, &off, GPU_PH("MULTI")) != 0)
			w->errors++;
	}
	/* NX2PC host/horizon/gpu_ouncevk.c:468: every thread calls eglReleaseThread. */
	if (!eglReleaseThread())
		w->errors++;
	w->ok = draw_ok && w->errors == 0;
	__atomic_fetch_add(&sh->finished, 1, __ATOMIC_ACQ_REL);
	nx2h_wake_address(&sh->finished, 2);
	nx2p_thread_done();
}

static uint64_t sample_mem_bytes(uint64_t *out_os, uint64_t *out_sysres)
{
	struct nx2p_usage u;
	nx2p_usage(&u);
	if (out_os)
		*out_os = u.mem_used;
	if (out_sysres)
		*out_sysres = u.sysres_used;
#ifdef NX2_SWITCH2
	/* On Switch 2 the loader heap is pre-allocated, so InfoType_UsedMemorySize
	 * stays flat while malloc leaks reduce heapGetFreeSize() (horizon.c:253). */
	u64 total = heapGetTotalSize();
	u64 free_b = heapGetFreeSize();
	return total >= free_b ? total - free_b : 0ULL;
#else
	/* On Linux PC, RSS captures both malloc and mmap growth (LLVMpipe/Mesa). */
	return u.mem_used;
#endif
}

/* ---- Step 5: 8 concurrent contexts + 20 create/destroy leak cycles ---- */
void gpu_step_contexts(const struct gpu_env *env)
{
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_GPU, GPU_PH("MULTI"), "%d concurrent threads/contexts", MULTI_THREADS);

	struct multi_shared sh;
	memset(&sh, 0, sizeof(sh));
	sh.env = env;

	struct multi_worker workers[MULTI_THREADS];
	nx2h_thread_t tids[MULTI_THREADS];
	int started[MULTI_THREADS];
	memset(workers, 0, sizeof(workers));
	memset(tids, 0, sizeof(tids));
	memset(started, 0, sizeof(started));

	int cores = nx2h_info()->cores > 0 ? nx2h_info()->cores : 1;
	int created = 0;
	for (int i = 0; i < MULTI_THREADS; i++) {
		workers[i].sh = &sh;
		workers[i].id = i;
		if (nx2h_thread_create(&tids[i], multi_thread_main, &workers[i], NULL, MULTI_STACK_SIZE, i % cores) == 0) {
			started[i] = 1;
			created++;
		} else {
			NX2P_WARN(NX2P_GPU, GPU_PH("MULTI"), "nx2h_thread_create worker %d failed", i);
		}
	}
	sh.expected = created;

	/* Wait for all started threads to reach the barrier, then release together. */
	uint64_t dl = nx2h_monotonic_ns() + 10000000000ULL;
	while ((int)__atomic_load_n(&sh.arrived, __ATOMIC_ACQUIRE) < created &&
	       !nx2p_app_exit_wanted() && nx2h_monotonic_ns() < dl) {
		nx2p_beat();
		(void)nx2h_wait_on_address(&sh.arrived, __atomic_load_n(&sh.arrived, __ATOMIC_ACQUIRE), 50000000LL);
	}
	__atomic_store_n(&sh.go, 1, __ATOMIC_RELEASE);
	nx2h_wake_address(&sh.go, MULTI_THREADS);

	while ((int)__atomic_load_n(&sh.finished, __ATOMIC_ACQUIRE) < created) {
		nx2p_beat();
		(void)nx2h_wait_on_address(&sh.finished, __atomic_load_n(&sh.finished, __ATOMIC_ACQUIRE), 50000000LL);
	}
	for (int i = 0; i < MULTI_THREADS; i++) {
		if (started[i])
			(void)nx2h_thread_join(tids[i]);
	}

	int ok_cnt = 0;
	for (int i = 0; i < MULTI_THREADS; i++) {
		if (started[i] && workers[i].ok)
			ok_cnt++;
	}
	int multi_errs = gpu_check_errors(GPU_PH("MULTI"), "step5a_end", 0);
	int contexts_ok = (created == MULTI_THREADS && ok_cnt == MULTI_THREADS && multi_errs == 0);
	nx2p_put_bool(GPU_PH("MULTI"), "m8.contexts_ok", contexts_ok);
	(void)nx2p_end(&s, contexts_ok, (uint64_t)(MULTI_THREADS - ok_cnt + multi_errs),
		       "%d/%d threads ok", ok_cnt, MULTI_THREADS);

	if (nx2p_app_exit_wanted())
		return;

	/* Step 5B: 20 create/destroy context cycles, memory before and after. */
	nx2p_begin(&s, NX2P_GPU, GPU_PH("LEAK"), "%d context create/destroy cycles", LEAK_CYCLES);

	/* Warmup cycle to settle any one-time driver caches before measuring. */
	{
		struct gpu_offscreen woff;
		if (gpu_offscreen_open(env, &woff, GPU_PH("LEAK")) == 0) {
			GLuint wtex = 0, wfbo = 0;
			if (gpu_target_create(64, 64, NULL, &wtex, &wfbo, GPU_PH("LEAK")) == 0) {
				glBindFramebuffer(GL_FRAMEBUFFER, wfbo);
				glClear(GL_COLOR_BUFFER_BIT);
				glFinish();
				glBindFramebuffer(GL_FRAMEBUFFER, 0);
				glDeleteFramebuffers(1, &wfbo);
				glDeleteTextures(1, &wtex);
			}
			(void)gpu_offscreen_close(env, &woff, GPU_PH("LEAK"));
		}
	}

	uint64_t os0 = 0, sys0 = 0, os1 = 0, sys1 = 0;
	uint64_t mem0 = sample_mem_bytes(&os0, &sys0);
	int completed = 0;
	int leak_errs = 0;

	for (int i = 0; i < LEAK_CYCLES; i++) {
		if (nx2p_app_exit_wanted())
			break;
		struct gpu_offscreen coff;
		if (gpu_offscreen_open(env, &coff, GPU_PH("LEAK")) != 0) {
			leak_errs++;
			break;
		}
		GLuint ctex = 0, cfbo = 0;
		if (gpu_target_create(64, 64, NULL, &ctex, &cfbo, GPU_PH("LEAK")) == 0) {
			glBindFramebuffer(GL_FRAMEBUFFER, cfbo);
			glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
			glClear(GL_COLOR_BUFFER_BIT);
			glFinish();
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
			glDeleteFramebuffers(1, &cfbo);
			glDeleteTextures(1, &ctex);
		} else {
			leak_errs++;
		}
		leak_errs += gpu_check_errors(GPU_PH("LEAK"), "leak_cycle_gl", 1);
		if (gpu_offscreen_close(env, &coff, GPU_PH("LEAK")) != 0)
			leak_errs++;
		completed++;
		if ((i & 3) == 3)
			nx2p_beat();
	}

	uint64_t mem1 = sample_mem_bytes(&os1, &sys1);
	leak_errs += gpu_check_errors(GPU_PH("LEAK"), "step5b_end", 0);
	int64_t delta = (int64_t)mem1 - (int64_t)mem0;
	int64_t per_ctx = completed > 0 ? delta / completed : 0;

	NX2P_INFO(NX2P_GPU, GPU_PH("LEAK"),
		  "cycles=%d mem %llu -> %llu B (delta=%lld B, %lld B/ctx) | os %llu -> %llu B | sysres %llu -> %llu B",
		  completed, (unsigned long long)mem0, (unsigned long long)mem1, (long long)delta,
		  (long long)per_ctx, (unsigned long long)os0, (unsigned long long)os1,
		  (unsigned long long)sys0, (unsigned long long)sys1);
	if (completed > 0)
		nx2p_put_i64(GPU_PH("LEAK"), "m8.context_leak", per_ctx, "B");
	(void)nx2p_end(&s, completed == LEAK_CYCLES && leak_errs == 0, (uint64_t)leak_errs,
		       "cycles=%d/%d leak=%lld B/ctx", completed, LEAK_CYCLES, (long long)per_ctx);
}

#endif
