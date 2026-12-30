/* SPDX-License-Identifier: GPL-2.0-or-later
 * M8 Step 2: cross-thread, unshared-context EGLImage sharing and FBO rendering.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Tests whether SurfaceFlinger and guest apps in Stage 3 can hand off 1280x720
 * RGBA8 images without glReadPixels copies:
 *   - Thread A (Context A) creates a 1280x720 RGBA8 texture, renders a 4-quadrant
 *     pattern, exports it as an EGLImage, and synchronizes via EGL_KHR_fence_sync
 *     (both with and without glFinish).
 *   - Thread B (Context B, share_context = EGL_NO_CONTEXT) binds the EGLImage,
 *     samples from it into its own FBO, and reads back sample points.
 *   - Reversed: Thread B attaches the EGLImage-backed texture to an FBO and
 *     renders into it; Thread A synchronizes and reads back sample points.
 * Thread teardown follows NX2PC host/horizon/gpu_ouncevk.c:455-470 and
 * host/common/egl_track.h:99-124 (syncs -> contexts -> surfaces -> release).
 */
#include "gpu_m8.h"
#include "gpu_util.h"

#if defined(NX2_WITH_OUNCEVK_GL) || defined(NX2P_HAVE_EGL)

#include <stdio.h>
#include <string.h>

#include "app.h"
#include "nx2host.h"
#include "nx2p_log.h"
#include "probe.h"

#ifdef NX2_SWITCH2
#define SHARE_STACK_SIZE (512U * 1024U)
#else
#define SHARE_STACK_SIZE (2048U * 1024U)
#endif

#define SHARE_FINISH_ROUNDS   5
#define SHARE_NOFINISH_ROUNDS 20
#define SHARE_TOTAL_ROUNDS    (SHARE_FINISH_ROUNDS + SHARE_NOFINISH_ROUNDS)
#define FENCE_TIMEOUT_NS      2000000000ULL
#define WAIT_TOTAL_MS         10000

/* Five interior sample points across all four 1280x720 quadrants (avoiding
 * the x=640 / y=360 quadrant boundaries). */
static const struct {
	int x, y;
	unsigned quad;
} sample_pts[5] = {
	{ 160,  90, 0 },
	{ 1120, 90, 1 },
	{ 160, 630, 2 },
	{ 1120, 630, 3 },
	{ 400, 200, 0 },
};

static const char quad_vs[] =
	"#version 300 es\n"
	"layout(location = 0) in vec2 a_pos;\n"
	"out vec2 v_uv;\n"
	"void main() {\n"
	"  v_uv = a_pos * 0.5 + 0.5;\n"
	"  gl_Position = vec4(a_pos, 0.0, 1.0);\n"
	"}\n";

static const char pattern_fs[] =
	"#version 300 es\n"
	"precision mediump float;\n"
	"in vec2 v_uv;\n"
	"uniform vec4 u_q0;\n"
	"uniform vec4 u_q1;\n"
	"uniform vec4 u_q2;\n"
	"uniform vec4 u_q3;\n"
	"out vec4 o_col;\n"
	"void main() {\n"
	"  if (v_uv.y < 0.5)\n"
	"    o_col = (v_uv.x < 0.5) ? u_q0 : u_q1;\n"
	"  else\n"
	"    o_col = (v_uv.x < 0.5) ? u_q2 : u_q3;\n"
	"}\n";

static const char blit_fs[] =
	"#version 300 es\n"
	"precision mediump float;\n"
	"in vec2 v_uv;\n"
	"uniform sampler2D u_tex;\n"
	"out vec4 o_col;\n"
	"void main() {\n"
	"  o_col = texture(u_tex, v_uv);\n"
	"}\n";

/* Handshake states between Thread A and Thread B. */
enum {
	HS_INIT = 0,
	HS_IMAGE_READY,
	HS_B_READY,
	HS_A_PRODUCED,
	HS_B_CONSUMED,
	HS_B_PRODUCED,
	HS_A_CONSUMED,
	HS_ABORT,
};

struct share_state {
	const struct gpu_env *env;
	volatile uint32_t state;
	volatile uint32_t done_a;
	volatile uint32_t done_b;
	EGLImageKHR img;
	GLuint tex;                  /* M11: the texture itself, both contexts know its name */
	EGLSyncKHR sync;             /* M11: a GLsync */
	unsigned cur_phase;
	int cur_with_finish;

	int share_fin_ok;
	int share_nofin_ok;
	int render_fin_ok;
	int render_nofin_ok;
	int a_errors;
	int b_errors;
	char err_msg[160];
	volatile uint32_t err_set;

	uint64_t bind_ns[SHARE_TOTAL_ROUNDS];
	size_t n_bind;
	uint64_t fence_nofin_ns[SHARE_NOFINISH_ROUNDS * 2];
	size_t n_fence_nofin;
	uint64_t fence_fin_ns[SHARE_FINISH_ROUNDS * 2];
	size_t n_fence_fin;
};

static void record_err(struct share_state *st, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));
static void record_err(struct share_state *st, const char *fmt, ...)
{
	if (__atomic_exchange_n(&st->err_set, 1, __ATOMIC_ACQ_REL) != 0)
		return;
	va_list ap;
	va_start(ap, fmt);
	nx2p_vsnprintf(st->err_msg, sizeof(st->err_msg), fmt, ap);
	va_end(ap);
	NX2P_WARN(NX2P_GPU, GPU_PH("IMAGE"), "error: %s", st->err_msg);
}

static void hs_set(struct share_state *st, uint32_t next)
{
	__atomic_store_n(&st->state, next, __ATOMIC_RELEASE);
	nx2h_wake_address(&st->state, 4);
}

/* Waits until st->state equals want (returns 1) or becomes HS_ABORT / timeout
 * / exit requested (returns 0). */
static int hs_wait(struct share_state *st, uint32_t want)
{
	uint64_t deadline = nx2h_monotonic_ns() + (uint64_t)WAIT_TOTAL_MS * 1000000ULL;
	for (;;) {
		uint32_t cur = __atomic_load_n(&st->state, __ATOMIC_ACQUIRE);
		if (cur == want)
			return 1;
		if (cur == HS_ABORT || nx2p_app_exit_wanted())
			return 0;
		if (nx2h_monotonic_ns() >= deadline) {
			record_err(st, "handshake timeout waiting for state %u (at %u)", want, cur);
			hs_set(st, HS_ABORT);
			return 0;
		}
		(void)nx2h_wait_on_address(&st->state, cur, 50000000LL);
	}
}

static void draw_pattern(GLuint prog, GLuint vao, GLint u_q[4], unsigned phase)
{
	glUseProgram(prog);
	for (unsigned q = 0; q < 4; q++) {
		uint8_t c[4];
		gpu_pattern_rgba(phase, q, c);
		glUniform4f(u_q[q], c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f, 1.0f);
	}
	glBindVertexArray(vao);
	glViewport(0, 0, GPU_W, GPU_H);
	glDisable(GL_BLEND);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	glBindVertexArray(0);
}

static int verify_samples(struct share_state *st, const char *dir, unsigned phase, int with_finish)
{
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	for (size_t i = 0; i < sizeof(sample_pts) / sizeof(sample_pts[0]); i++) {
		uint8_t got[4] = { 0, 0, 0, 0 };
		uint8_t want[4];
		gpu_pattern_rgba(phase, sample_pts[i].quad, want);
		glReadPixels(sample_pts[i].x, sample_pts[i].y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, got);
		if (!gpu_pixel_matches(got, want, 2)) {
			record_err(st, "%s (finish=%d phase=%u) px(%d,%d) got=(%u,%u,%u,%u) want=(%u,%u,%u,%u)",
				   dir, with_finish, phase, sample_pts[i].x, sample_pts[i].y,
				   got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
			return 0;
		}
	}
	return 1;
}

static EGLSyncKHR create_fence(const struct gpu_env *env, struct share_state *st, const char *who)
{
	if (env->share_root) {
		GLsync g = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
		if (!g)
			record_err(st, "%s: glFenceSync failed (%#x)", who, (unsigned)glGetError());
		glFlush();
		return (EGLSyncKHR)g;
	}
	EGLSyncKHR sync = env->create_sync_khr(env->dpy, EGL_SYNC_FENCE_KHR, NULL);
	if (sync == EGL_NO_SYNC_KHR) {
		EGLint ee = eglGetError();
		record_err(st, "%s: eglCreateSyncKHR failed (%#x %s)", who, (unsigned)ee, gpu_egl_err_str((unsigned)ee));
		return EGL_NO_SYNC_KHR;
	}
	/* EGL_KHR_fence_sync requires flushing the producing context so the
	 * fence command reaches the GPU before another thread waits on it. */
	glFlush();
	return sync;
}

static int wait_and_destroy_fence(const struct gpu_env *env, struct share_state *st, EGLSyncKHR sync,
				  int with_finish, const char *who)
{
	uint64_t t0 = nx2h_monotonic_ns();
	EGLint wr;
	if (env->share_root) {
		GLenum gr = glClientWaitSync((GLsync)sync, 0, FENCE_TIMEOUT_NS);
		wr = gr == GL_ALREADY_SIGNALED || gr == GL_CONDITION_SATISFIED ? EGL_CONDITION_SATISFIED_KHR : (EGLint)gr;
	} else {
		wr = env->client_wait_sync_khr(env->dpy, sync, 0, FENCE_TIMEOUT_NS);
	}
	uint64_t dt = nx2h_monotonic_ns() - t0;
	EGLBoolean dr = EGL_TRUE;
	if (env->share_root)
		glDeleteSync((GLsync)sync);
	else
		dr = env->destroy_sync_khr(env->dpy, sync);
	if (!dr) {
		EGLint ee = eglGetError();
		record_err(st, "%s: eglDestroySyncKHR failed (%#x %s)", who, (unsigned)ee, gpu_egl_err_str((unsigned)ee));
		return 0;
	}
	if (wr != EGL_CONDITION_SATISFIED_KHR) {
		EGLint ee = eglGetError();
		record_err(st, "%s: eglClientWaitSyncKHR rc=%#x (err=%#x %s)", who, (unsigned)wr,
			   (unsigned)ee, gpu_egl_err_str((unsigned)ee));
		return 0;
	}
	if (with_finish) {
		if (st->n_fence_fin < (sizeof(st->fence_fin_ns) / sizeof(st->fence_fin_ns[0])))
			st->fence_fin_ns[st->n_fence_fin++] = dt;
	} else {
		if (st->n_fence_nofin < (sizeof(st->fence_nofin_ns) / sizeof(st->fence_nofin_ns[0])))
			st->fence_nofin_ns[st->n_fence_nofin++] = dt;
	}
	return 1;
}

static void thread_a_main(void *arg)
{
	struct share_state *st = arg;
	const struct gpu_env *env = st->env;
	struct gpu_offscreen off = { .ctx = EGL_NO_CONTEXT, .pbuf = EGL_NO_SURFACE };
	GLuint prog_pat = 0, prog_blit = 0, vao = 0, vbo = 0;
	GLuint tex_a = 0, fbo_a = 0, tex_read = 0, fbo_read = 0;
	GLint u_q[4] = { -1, -1, -1, -1 };

	nx2p_thread_name("gpuA");
	nx2p_note("M8 step2 thread A init");

	if (gpu_offscreen_open(env, &off, GPU_PH("IMAGE")) != 0) {
		record_err(st, "thread A: offscreen context open failed");
		hs_set(st, HS_ABORT);
		goto cleanup;
	}
	prog_pat = gpu_build_program(GPU_PH("IMAGE"), quad_vs, pattern_fs);
	prog_blit = gpu_build_program(GPU_PH("IMAGE"), quad_vs, blit_fs);
	if (!prog_pat || !prog_blit || gpu_quad_create(&vao, &vbo) != 0) {
		record_err(st, "thread A: shader or quad setup failed");
		hs_set(st, HS_ABORT);
		goto cleanup;
	}
	u_q[0] = glGetUniformLocation(prog_pat, "u_q0");
	u_q[1] = glGetUniformLocation(prog_pat, "u_q1");
	u_q[2] = glGetUniformLocation(prog_pat, "u_q2");
	u_q[3] = glGetUniformLocation(prog_pat, "u_q3");
	glUseProgram(prog_blit);
	glUniform1i(glGetUniformLocation(prog_blit, "u_tex"), 0);

	if (gpu_target_create(GPU_W, GPU_H, NULL, &tex_a, &fbo_a, GPU_PH("IMAGE")) != 0 ||
	    gpu_target_create(GPU_W, GPU_H, NULL, &tex_read, &fbo_read, GPU_PH("IMAGE")) != 0) {
		record_err(st, "thread A: 1280x720 RGBA8 texture/FBO creation failed");
		hs_set(st, HS_ABORT);
		goto cleanup;
	}

	/* Fill tex_a once before exporting it as an EGLImage. */
	glBindFramebuffer(GL_FRAMEBUFFER, fbo_a);
	draw_pattern(prog_pat, vao, u_q, 0);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glFinish();

	static const EGLint img_attr_preserved[] = {
		EGL_GL_TEXTURE_LEVEL_KHR, 0,
		EGL_IMAGE_PRESERVED_KHR, EGL_TRUE,
		EGL_NONE
	};
	static const EGLint img_attr_plain[] = {
		EGL_GL_TEXTURE_LEVEL_KHR, 0,
		EGL_NONE
	};
	st->tex = tex_a;
	if (!env->share_root)
		st->img = env->create_image_khr(env->dpy, off.ctx, EGL_GL_TEXTURE_2D_KHR,
						(EGLClientBuffer)(uintptr_t)tex_a, img_attr_preserved);
	if (st->img == EGL_NO_IMAGE_KHR && !env->share_root) {
		EGLint ee = eglGetError();
		NX2P_INFO(NX2P_GPU, GPU_PH("IMAGE"),
			  "eglCreateImageKHR(PRESERVED) failed (%#x %s), retrying without PRESERVED",
			  (unsigned)ee, gpu_egl_err_str((unsigned)ee));
		st->img = env->create_image_khr(env->dpy, off.ctx, EGL_GL_TEXTURE_2D_KHR,
						(EGLClientBuffer)(uintptr_t)tex_a, img_attr_plain);
	}
	if (st->img == EGL_NO_IMAGE_KHR && !env->share_root) {
		EGLint ee = eglGetError();
		record_err(st, "eglCreateImageKHR(GL_TEXTURE_2D) failed (%#x %s)",
			   (unsigned)ee, gpu_egl_err_str((unsigned)ee));
		hs_set(st, HS_ABORT);
		goto cleanup;
	}
	hs_set(st, HS_IMAGE_READY);

	/* Phases 2.1 & 2.2: Thread A draws into tex_a, Thread B samples EGLImage. */
	for (int r = 0; r < SHARE_TOTAL_ROUNDS; r++) {
		if (!hs_wait(st, r == 0 ? HS_B_READY : HS_B_CONSUMED))
			goto wait_b_exit;
		int with_finish = (r < SHARE_FINISH_ROUNDS);
		unsigned phase = (unsigned)(r + 1);
		nx2p_note("M8 A->B round %d", r);

		glBindFramebuffer(GL_FRAMEBUFFER, fbo_a);
		draw_pattern(prog_pat, vao, u_q, phase);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		if (with_finish)
			glFinish();

		EGLSyncKHR sync = create_fence(env, st, "thread A");
		if (sync == EGL_NO_SYNC_KHR) {
			hs_set(st, HS_ABORT);
			goto wait_b_exit;
		}
		st->cur_phase = phase;
		st->cur_with_finish = with_finish;
		st->sync = sync;
		hs_set(st, HS_A_PRODUCED);
	}

	/* Phases 2.3 & 2.4: Thread B renders into EGLImage via FBO, Thread A reads. */
	int fin_ok = 1;
	int nofin_ok = 1;
	for (int r = 0; r < SHARE_TOTAL_ROUNDS; r++) {
		if (!hs_wait(st, HS_B_PRODUCED)) {
			fin_ok = 0;
			nofin_ok = 0;
			goto wait_b_exit;
		}
		int with_finish = st->cur_with_finish;
		unsigned phase = st->cur_phase;
		EGLSyncKHR sync = st->sync;
		st->sync = EGL_NO_SYNC_KHR;
		nx2p_note("M8 B->A round %d", r);

		int ok = wait_and_destroy_fence(env, st, sync, with_finish, "thread A");
		if (ok) {
			/* Sample tex_a into fbo_read so both texture cache coherency and
			 * backing storage updates from Context B are verified. */
			glBindFramebuffer(GL_FRAMEBUFFER, fbo_read);
			glUseProgram(prog_blit);
			glActiveTexture(GL_TEXTURE0);
			glBindTexture(GL_TEXTURE_2D, tex_a);
			glBindVertexArray(vao);
			glViewport(0, 0, GPU_W, GPU_H);
			glDisable(GL_BLEND);
			glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
			glBindVertexArray(0);
			glBindTexture(GL_TEXTURE_2D, 0);
			ok = verify_samples(st, "B->A", phase, with_finish);
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
		}
		if (!ok) {
			if (with_finish)
				fin_ok = 0;
			else
				nofin_ok = 0;
		}
		hs_set(st, HS_A_CONSUMED);
	}
	st->render_fin_ok = fin_ok;
	st->render_nofin_ok = nofin_ok;

wait_b_exit:
	/* Wait for Thread B to finish and release its sibling texture before
	 * Thread A destroys the EGLImage and original texture. Never overwrite
	 * HS_A_CONSUMED here, because Thread B may still be waking on it. */
	{
		uint64_t dl = nx2h_monotonic_ns() + (uint64_t)WAIT_TOTAL_MS * 1000000ULL;
		while (!__atomic_load_n(&st->done_b, __ATOMIC_ACQUIRE) && nx2h_monotonic_ns() < dl)
			(void)nx2h_wait_on_address(&st->done_b, 0, 50000000LL);
	}

cleanup:
	if (off.ctx != EGL_NO_CONTEXT) {
		glFinish();
		if (st->sync != EGL_NO_SYNC_KHR) {
			if (env->share_root)
				glDeleteSync((GLsync)st->sync);
			else
				(void)env->destroy_sync_khr(env->dpy, st->sync);
			st->sync = EGL_NO_SYNC_KHR;
		}
		if (st->img != EGL_NO_IMAGE_KHR) {
			if (!env->destroy_image_khr(env->dpy, st->img)) {
				NX2P_WARN(NX2P_GPU, GPU_PH("IMAGE"), "eglDestroyImageKHR failed (%#x)",
					  (unsigned)eglGetError());
				st->a_errors++;
			}
			st->img = EGL_NO_IMAGE_KHR;
		}
		if (fbo_read)
			glDeleteFramebuffers(1, &fbo_read);
		if (tex_read)
			glDeleteTextures(1, &tex_read);
		if (fbo_a)
			glDeleteFramebuffers(1, &fbo_a);
		if (tex_a)
			glDeleteTextures(1, &tex_a);
		gpu_quad_destroy(&vao, &vbo);
		if (prog_blit)
			glDeleteProgram(prog_blit);
		if (prog_pat)
			glDeleteProgram(prog_pat);
		st->a_errors += gpu_check_errors(GPU_PH("IMAGE"), "thread_a_cleanup", 1);
		if (gpu_offscreen_close(env, &off, GPU_PH("IMAGE")) != 0)
			st->a_errors++;
	}
	/* NX2PC host/horizon/gpu_ouncevk.c:468: release EGL thread state before exit. */
	if (!eglReleaseThread())
		st->a_errors++;
	__atomic_store_n(&st->done_a, 1, __ATOMIC_RELEASE);
	nx2h_wake_address(&st->done_a, 2);
	nx2p_thread_done();
}

static void thread_b_main(void *arg)
{
	struct share_state *st = arg;
	const struct gpu_env *env = st->env;
	struct gpu_offscreen off = { .ctx = EGL_NO_CONTEXT, .pbuf = EGL_NO_SURFACE };
	GLuint prog_pat = 0, prog_blit = 0, vao = 0, vbo = 0;
	GLuint tex_b = 0, tex_read = 0, fbo_read = 0, fbo_img = 0;
	GLint u_q[4] = { -1, -1, -1, -1 };

	nx2p_thread_name("gpuB");
	nx2p_note("M8 step2 thread B init");

	if (!hs_wait(st, HS_IMAGE_READY))
		goto cleanup;
	if (gpu_offscreen_open(env, &off, GPU_PH("IMAGE")) != 0) {
		record_err(st, "thread B: offscreen context open failed");
		hs_set(st, HS_ABORT);
		goto cleanup;
	}
	prog_pat = gpu_build_program(GPU_PH("IMAGE"), quad_vs, pattern_fs);
	prog_blit = gpu_build_program(GPU_PH("IMAGE"), quad_vs, blit_fs);
	if (!prog_pat || !prog_blit || gpu_quad_create(&vao, &vbo) != 0) {
		record_err(st, "thread B: shader or quad setup failed");
		hs_set(st, HS_ABORT);
		goto cleanup;
	}
	u_q[0] = glGetUniformLocation(prog_pat, "u_q0");
	u_q[1] = glGetUniformLocation(prog_pat, "u_q1");
	u_q[2] = glGetUniformLocation(prog_pat, "u_q2");
	u_q[3] = glGetUniformLocation(prog_pat, "u_q3");
	glUseProgram(prog_blit);
	glUniform1i(glGetUniformLocation(prog_blit, "u_tex"), 0);

	if (gpu_target_create(GPU_W, GPU_H, NULL, &tex_read, &fbo_read, GPU_PH("IMAGE")) != 0) {
		record_err(st, "thread B: readback FBO creation failed");
		hs_set(st, HS_ABORT);
		goto cleanup;
	}
	if (env->share_root)
		tex_b = st->tex;
	else
		glGenTextures(1, &tex_b);
	if (!tex_b) {
		record_err(st, "thread B: glGenTextures failed");
		hs_set(st, HS_ABORT);
		goto cleanup;
	}
	glBindTexture(GL_TEXTURE_2D, tex_b);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glBindTexture(GL_TEXTURE_2D, 0);
	hs_set(st, HS_B_READY);

	/* Phases 2.1 & 2.2: bind EGLImage, wait fence, sample into fbo_read, verify. */
	int fin_ok = 1;
	int nofin_ok = 1;
	for (int r = 0; r < SHARE_TOTAL_ROUNDS; r++) {
		if (!hs_wait(st, HS_A_PRODUCED)) {
			fin_ok = 0;
			nofin_ok = 0;
			goto cleanup;
		}
		int with_finish = st->cur_with_finish;
		unsigned phase = st->cur_phase;
		EGLSyncKHR sync = st->sync;
		st->sync = EGL_NO_SYNC_KHR;
		nx2p_note("M8 B consume %d", r);

		int ok = wait_and_destroy_fence(env, st, sync, with_finish, "thread B");
		if (ok) {
			glActiveTexture(GL_TEXTURE0);
			glBindTexture(GL_TEXTURE_2D, tex_b);
			uint64_t b0 = nx2h_monotonic_ns();
			if (!env->share_root)
				env->image_target_tex2d(GL_TEXTURE_2D, (GLeglImageOES)st->img);
			uint64_t bdt = nx2h_monotonic_ns() - b0;
			GLenum ge = glGetError();
			if (ge != GL_NO_ERROR) {
				record_err(st, "glEGLImageTargetTexture2DOES failed (%#x %s)",
					   (unsigned)ge, gpu_gl_err_str((unsigned)ge));
				ok = 0;
			} else if (st->n_bind < SHARE_TOTAL_ROUNDS) {
				st->bind_ns[st->n_bind++] = bdt;
			}
		}
		if (ok) {
			glBindFramebuffer(GL_FRAMEBUFFER, fbo_read);
			glUseProgram(prog_blit);
			glBindVertexArray(vao);
			glViewport(0, 0, GPU_W, GPU_H);
			glDisable(GL_BLEND);
			glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
			glBindVertexArray(0);
			ok = verify_samples(st, "A->B", phase, with_finish);
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
		}
		glBindTexture(GL_TEXTURE_2D, 0);
		if (!ok) {
			if (with_finish)
				fin_ok = 0;
			else
				nofin_ok = 0;
		}
		if (r + 1 < SHARE_TOTAL_ROUNDS)
			hs_set(st, HS_B_CONSUMED);
	}
	st->share_fin_ok = fin_ok;
	st->share_nofin_ok = nofin_ok;

	/* Phases 2.3 & 2.4: attach EGLImage texture to FBO and render into it. */
	glGenFramebuffers(1, &fbo_img);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo_img);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex_b, 0);
	GLenum fbo_st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	if (fbo_st != GL_FRAMEBUFFER_COMPLETE) {
		record_err(st, "thread B: EGLImage FBO incomplete (%#x)", (unsigned)fbo_st);
		hs_set(st, HS_ABORT);
		goto cleanup;
	}

	for (int r = 0; r < SHARE_TOTAL_ROUNDS; r++) {
		if (r > 0 && !hs_wait(st, HS_A_CONSUMED))
			goto cleanup;
		int with_finish = (r < SHARE_FINISH_ROUNDS);
		unsigned phase = (unsigned)(100 + r);
		nx2p_note("M8 B->A round %d", r);

		glBindFramebuffer(GL_FRAMEBUFFER, fbo_img);
		draw_pattern(prog_pat, vao, u_q, phase);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		if (with_finish)
			glFinish();

		EGLSyncKHR sync = create_fence(env, st, "thread B");
		if (sync == EGL_NO_SYNC_KHR) {
			hs_set(st, HS_ABORT);
			goto cleanup;
		}
		st->cur_phase = phase;
		st->cur_with_finish = with_finish;
		st->sync = sync;
		hs_set(st, HS_B_PRODUCED);
	}
	(void)hs_wait(st, HS_A_CONSUMED);

cleanup:
	if (off.ctx != EGL_NO_CONTEXT) {
		glFinish();
		if (fbo_img)
			glDeleteFramebuffers(1, &fbo_img);
		if (fbo_read)
			glDeleteFramebuffers(1, &fbo_read);
		if (tex_read)
			glDeleteTextures(1, &tex_read);
		if (tex_b && !env->share_root)
			glDeleteTextures(1, &tex_b);
		gpu_quad_destroy(&vao, &vbo);
		if (prog_blit)
			glDeleteProgram(prog_blit);
		if (prog_pat)
			glDeleteProgram(prog_pat);
		st->b_errors += gpu_check_errors(GPU_PH("IMAGE"), "thread_b_cleanup", 1);
		if (gpu_offscreen_close(env, &off, GPU_PH("IMAGE")) != 0)
			st->b_errors++;
	}
	if (!eglReleaseThread())
		st->b_errors++;
	__atomic_store_n(&st->done_b, 1, __ATOMIC_RELEASE);
	nx2h_wake_address(&st->done_b, 2);
	nx2p_thread_done();
}

void gpu_step_image_share(const struct gpu_env *env)
{
	struct nx2p_step s;
	const int shared = env->share_root != EGL_NO_CONTEXT;
#define KEY(image, share) (shared ? "m11." share : "m8." image)
	nx2p_begin(&s, NX2P_GPU, GPU_PH("IMAGE"), "%s between two threads (%dx%d)", shared ? "shared texture" : "EGLImage", GPU_W, GPU_H);

	if (!shared && (!env->has_egl_image || !env->has_khr_fence || !env->create_sync_khr ||
	    !env->destroy_sync_khr || !env->client_wait_sync_khr)) {
		char reason[128];
		nx2p_snprintf(reason, sizeof(reason), "missing capability (egl_image=%d khr_fence=%d sync_procs=%d)",
			      env->has_egl_image, env->has_khr_fence,
			      env->create_sync_khr && env->destroy_sync_khr && env->client_wait_sync_khr ? 1 : 0);
		(void)nx2p_end(&s, 0, 1, "%s", reason);
		nx2p_put_bool(GPU_PH("IMAGE"), "m8.image_share_ok", 0);
		nx2p_put_bool(GPU_PH("IMAGE"), "m8.image_render_ok", 0);
		nx2p_put_str(GPU_PH("IMAGE"), "m8.image_error", "%s", reason);
		(void)gpu_check_errors(GPU_PH("IMAGE"), "step2_caps", 0);
		return;
	}

	struct share_state st;
	memset(&st, 0, sizeof(st));
	st.env = env;
	st.img = EGL_NO_IMAGE_KHR;
	st.sync = EGL_NO_SYNC_KHR;

	nx2h_thread_t ta = 0, tb = 0;
	int rc_a = nx2h_thread_create(&ta, thread_a_main, &st, NULL, SHARE_STACK_SIZE, 0);
	int rc_b = (rc_a == 0) ? nx2h_thread_create(&tb, thread_b_main, &st, NULL, SHARE_STACK_SIZE, 1) : -1;
	if (rc_a != 0 || rc_b != 0) {
		record_err(&st, "thread create failed (rc_a=%d rc_b=%d)", rc_a, rc_b);
		hs_set(&st, HS_ABORT);
		if (rc_b != 0)
			__atomic_store_n(&st.done_b, 1, __ATOMIC_RELEASE);
	}

	/* Keep the watchdog fed while both worker threads execute. */
	while ((rc_a == 0 && !__atomic_load_n(&st.done_a, __ATOMIC_ACQUIRE)) ||
	       (rc_b == 0 && !__atomic_load_n(&st.done_b, __ATOMIC_ACQUIRE))) {
		nx2p_beat();
		if (nx2p_app_exit_wanted())
			hs_set(&st, HS_ABORT);
		nx2h_sleep_ns(20000000ULL);
	}
	if (rc_b == 0)
		(void)nx2h_thread_join(tb);
	if (rc_a == 0)
		(void)nx2h_thread_join(ta);

	int share_ok = st.share_fin_ok && st.share_nofin_ok && st.a_errors == 0 && st.b_errors == 0;
	int render_ok = st.render_fin_ok && st.render_nofin_ok && st.a_errors == 0 && st.b_errors == 0;
	int step_errs = gpu_check_errors(GPU_PH("IMAGE"), "step2_end", 0);
	if (step_errs) {
		share_ok = 0;
		render_ok = 0;
	}

	NX2P_INFO(NX2P_GPU, GPU_PH("IMAGE"),
		  "detail: A->B finish=%d nofinish=%d | B->A finish=%d nofinish=%d | binds=%zu fences_nofin=%zu fences_fin=%zu",
		  st.share_fin_ok, st.share_nofin_ok, st.render_fin_ok, st.render_nofin_ok,
		  st.n_bind, st.n_fence_nofin, st.n_fence_fin);
	if (st.n_fence_fin > 0)
		NX2P_INFO(NX2P_GPU, GPU_PH("IMAGE"), "fence_wait_with_finish p50=%llu ns p99=%llu ns",
			  (unsigned long long)gpu_percentile_u64(st.fence_fin_ns, st.n_fence_fin, 50),
			  (unsigned long long)gpu_percentile_u64(st.fence_fin_ns, st.n_fence_fin, 99));

	nx2p_put_bool(GPU_PH("IMAGE"), KEY("image_share_ok", "share_ok"), share_ok);
	nx2p_put_bool(GPU_PH("IMAGE"), KEY("image_render_ok", "render_ok"), render_ok);
	if (st.n_bind > 0)
		nx2p_put_u64(GPU_PH("IMAGE"), KEY("image_bind_ns_p50", "bind_ns_p50"),
			     gpu_percentile_u64(st.bind_ns, st.n_bind, 50), "ns");
	if (st.n_fence_nofin > 0) {
		nx2p_put_u64(GPU_PH("IMAGE"), KEY("fence_wait_ns_p50", "fence_wait_ns_p50"),
			     gpu_percentile_u64(st.fence_nofin_ns, st.n_fence_nofin, 50), "ns");
		nx2p_put_u64(GPU_PH("IMAGE"), KEY("fence_wait_ns_p99", "fence_wait_ns_p99"),
			     gpu_percentile_u64(st.fence_nofin_ns, st.n_fence_nofin, 99), "ns");
	} else if (st.n_fence_fin > 0) {
		nx2p_put_u64(GPU_PH("IMAGE"), KEY("fence_wait_ns_p50", "fence_wait_ns_p50"),
			     gpu_percentile_u64(st.fence_fin_ns, st.n_fence_fin, 50), "ns");
		nx2p_put_u64(GPU_PH("IMAGE"), KEY("fence_wait_ns_p99", "fence_wait_ns_p99"),
			     gpu_percentile_u64(st.fence_fin_ns, st.n_fence_fin, 99), "ns");
	}
	if (!share_ok || !render_ok) {
		if (!st.err_msg[0])
			nx2p_snprintf(st.err_msg, sizeof(st.err_msg),
				      "share_fin=%d share_nofin=%d render_fin=%d render_nofin=%d a_err=%d b_err=%d",
				      st.share_fin_ok, st.share_nofin_ok, st.render_fin_ok, st.render_nofin_ok,
				      st.a_errors, st.b_errors);
		nx2p_put_str(GPU_PH("IMAGE"), KEY("image_error", "error"), "%s", st.err_msg);
	}
	(void)nx2p_end(&s, share_ok && render_ok, (uint64_t)(st.a_errors + st.b_errors + step_errs),
		       "share=%d render=%d", share_ok, render_ok);
#undef KEY
}

#endif
