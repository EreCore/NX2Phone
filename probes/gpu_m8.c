/* SPDX-License-Identifier: GPL-2.0-or-later
 * M8 GPU probe: EGL startup, extension audit, shared helpers, and teardown.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Console call order follows NX2PC verbatim:
 *   - host/horizon/terminal.c:96-119   (close CPU framebuffer before EGL)
 *   - host/horizon/gpu_ouncevk.c:57    (shader cache directory)
 *   - host/horizon/gpu_ouncevk.c:149   (eglGetDisplay / eglInitialize on main)
 *   - host/horizon/gpu_ouncevk.c:455   (per-thread unbind + eglReleaseThread)
 *   - host/horizon/gpu_ouncevk.c:575   (teardown -> eglTerminate -> release)
 *   - host/horizon/gpu_ouncevk.c:815   (scr_teardown resource order)
 *   - host/horizon/gpu_ouncevk.c:844   (sysres guard, debug callback, ES3)
 *   - host/common/egl_track.h:99-124  (reverse-dependency destroy order)
 *   - gfx/guest/libegl_nx2.c:949-960   (surfaceless or 1x1 Pbuffer fallback)
 */
#include "gpu_m8.h"
#include "gpu_util.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "nx2host.h"
#include "nx2p_build.h"
#include "nx2p_log.h"
#include "probe.h"

#if defined(NX2_WITH_OUNCEVK_GL) || defined(NX2P_HAVE_EGL)

#ifdef NX2_SWITCH2
#include <sys/stat.h>
#include <switch.h>
#endif

static void EGLAPIENTRY gpu_debug_cb(EGLenum err, const char *cmd, EGLint type, EGLLabelKHR thread, EGLLabelKHR obj,
				     const char *msg)
{
	(void)thread;
	(void)obj;
	/* NX2PC host/horizon/gpu_ouncevk.c:127 gpu_debug */
	if (type == EGL_DEBUG_MSG_CRITICAL_KHR || type == EGL_DEBUG_MSG_ERROR_KHR)
		NX2P_WARN(NX2P_GPU, GPU_PH("DBG"), "EGL %s %#x (%s): %.180s", cmd ? cmd : "?", (unsigned)err,
			  gpu_egl_err_str((unsigned)err), msg ? msg : "-");
	else
		NX2P_INFO(NX2P_GPU, GPU_PH("DBG"), "EGL %s %#x: %.180s", cmd ? cmd : "?", (unsigned)err, msg ? msg : "-");
}

int gpu_check_errors(const char *phase, const char *where, int has_ctx)
{
	int errs = 0;
	EGLint ee = eglGetError();
	if (ee != EGL_SUCCESS) {
		NX2P_WARN(NX2P_GPU, phase, "%s: eglGetError=%#x (%s)", where, (unsigned)ee,
			  gpu_egl_err_str((unsigned)ee));
		errs++;
	}
	if (has_ctx) {
		for (int i = 0; i < 16; i++) {
			GLenum ge = glGetError();
			if (ge == GL_NO_ERROR)
				break;
			NX2P_WARN(NX2P_GPU, phase, "%s: glGetError=%#x (%s)", where, (unsigned)ge,
				  gpu_gl_err_str((unsigned)ge));
			errs++;
		}
	}
	return errs;
}

int gpu_offscreen_open(const struct gpu_env *env, struct gpu_offscreen *out, const char *phase)
{
	static const EGLint ctx_attr[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE };
	static const EGLint pb_attr[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
	memset(out, 0, sizeof(*out));
	out->ctx = EGL_NO_CONTEXT;
	out->pbuf = EGL_NO_SURFACE;
	/* EGL API selection is per-thread; bind ES3 explicitly in every thread
	 * (NX2PC host/horizon/gpu_ouncevk.c:870). */
	if (!eglBindAPI(EGL_OPENGL_ES_API)) {
		NX2P_WARN(NX2P_GPU, phase, "eglBindAPI failed (%#x)", (unsigned)eglGetError());
		return -1;
	}
	/* share_root is EGL_NO_CONTEXT in M8: isolated context groups. */
	out->ctx = eglCreateContext(env->dpy, env->offscreen_cfg, env->share_root, ctx_attr);
	if (out->ctx == EGL_NO_CONTEXT) {
		NX2P_WARN(NX2P_GPU, phase, "eglCreateContext failed (%#x)", (unsigned)eglGetError());
		return -1;
	}
	/* Prefer surfaceless makeCurrent; fall back to 1x1 Pbuffer as in
	 * NX2PC gfx/guest/libegl_nx2.c:949-960. */
	if (env->has_surfaceless && eglMakeCurrent(env->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, out->ctx))
		return 0;
	(void)eglGetError();
	out->pbuf = eglCreatePbufferSurface(env->dpy, env->offscreen_cfg, pb_attr);
	if (out->pbuf == EGL_NO_SURFACE) {
		NX2P_WARN(NX2P_GPU, phase, "eglCreatePbufferSurface(1x1) failed (%#x)", (unsigned)eglGetError());
		eglDestroyContext(env->dpy, out->ctx);
		out->ctx = EGL_NO_CONTEXT;
		return -1;
	}
	if (!eglMakeCurrent(env->dpy, out->pbuf, out->pbuf, out->ctx)) {
		NX2P_WARN(NX2P_GPU, phase, "eglMakeCurrent(pbuf) failed (%#x)", (unsigned)eglGetError());
		eglDestroyContext(env->dpy, out->ctx);
		eglDestroySurface(env->dpy, out->pbuf);
		out->ctx = EGL_NO_CONTEXT;
		out->pbuf = EGL_NO_SURFACE;
		return -1;
	}
	return 0;
}

int gpu_offscreen_close(const struct gpu_env *env, struct gpu_offscreen *off, const char *phase)
{
	int ok = 1;
	/* NX2PC host/horizon/gpu_ouncevk.c:826-830 and egl_track.h:118-120:
	 * unbind -> destroy context -> destroy surface. */
	if (!eglMakeCurrent(env->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT)) {
		NX2P_WARN(NX2P_GPU, phase, "eglMakeCurrent(NO_CONTEXT) failed (%#x)", (unsigned)eglGetError());
		ok = 0;
	}
	if (off->ctx != EGL_NO_CONTEXT) {
		if (!eglDestroyContext(env->dpy, off->ctx)) {
			NX2P_WARN(NX2P_GPU, phase, "eglDestroyContext failed (%#x)", (unsigned)eglGetError());
			ok = 0;
		}
		off->ctx = EGL_NO_CONTEXT;
	}
	if (off->pbuf != EGL_NO_SURFACE) {
		if (!eglDestroySurface(env->dpy, off->pbuf)) {
			NX2P_WARN(NX2P_GPU, phase, "eglDestroySurface failed (%#x)", (unsigned)eglGetError());
			ok = 0;
		}
		off->pbuf = EGL_NO_SURFACE;
	}
	return ok ? 0 : -1;
}

static GLuint compile_shader(const char *phase, GLenum type, const char *src)
{
	GLuint sh = glCreateShader(type);
	if (!sh)
		return 0;
	glShaderSource(sh, 1, &src, NULL);
	glCompileShader(sh);
	GLint ok = 0;
	glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[220] = "";
		glGetShaderInfoLog(sh, (GLsizei)sizeof(log), NULL, log);
		NX2P_WARN(NX2P_GPU, phase, "%s shader compile failed: %.180s",
			  type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
		glDeleteShader(sh);
		return 0;
	}
	return sh;
}

GLuint gpu_build_program(const char *phase, const char *vs_src, const char *fs_src)
{
	/* Matches NX2PC host/horizon/gpu_ouncevk.c:903-913. */
	GLuint vs = compile_shader(phase, GL_VERTEX_SHADER, vs_src);
	GLuint fs = compile_shader(phase, GL_FRAGMENT_SHADER, fs_src);
	GLuint prog = 0;
	GLint linked = 0;
	if (vs && fs && (prog = glCreateProgram()) != 0) {
		glAttachShader(prog, vs);
		glAttachShader(prog, fs);
		glLinkProgram(prog);
		glGetProgramiv(prog, GL_LINK_STATUS, &linked);
		if (!linked) {
			char log[220] = "";
			glGetProgramInfoLog(prog, (GLsizei)sizeof(log), NULL, log);
			NX2P_WARN(NX2P_GPU, phase, "program link failed: %.180s", log);
		}
	}
	if (vs)
		glDeleteShader(vs);
	if (fs)
		glDeleteShader(fs);
	if (!linked && prog) {
		glDeleteProgram(prog);
		prog = 0;
	}
	return prog;
}

int gpu_quad_create(GLuint *vao, GLuint *vbo)
{
	static const GLfloat quad[8] = { -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };
	*vao = 0;
	*vbo = 0;
	glGenVertexArrays(1, vao);
	glGenBuffers(1, vbo);
	if (!*vao || !*vbo) {
		gpu_quad_destroy(vao, vbo);
		return -1;
	}
	glBindVertexArray(*vao);
	glBindBuffer(GL_ARRAY_BUFFER, *vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
	glBindVertexArray(0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	return 0;
}

void gpu_quad_destroy(GLuint *vao, GLuint *vbo)
{
	if (vao && *vao) {
		glDeleteVertexArrays(1, vao);
		*vao = 0;
	}
	if (vbo && *vbo) {
		glDeleteBuffers(1, vbo);
		*vbo = 0;
	}
}

int gpu_target_create(int w, int h, const void *pixels, GLuint *tex, GLuint *fbo, const char *phase)
{
	*tex = 0;
	if (fbo)
		*fbo = 0;
	glGenTextures(1, tex);
	if (!*tex)
		return -1;
	glBindTexture(GL_TEXTURE_2D, *tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
	glBindTexture(GL_TEXTURE_2D, 0);
	if (fbo) {
		glGenFramebuffers(1, fbo);
		if (!*fbo) {
			glDeleteTextures(1, tex);
			*tex = 0;
			return -1;
		}
		glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *tex, 0);
		GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		if (st != GL_FRAMEBUFFER_COMPLETE) {
			NX2P_WARN(NX2P_GPU, phase, "FBO incomplete status=%#x (%dx%d)", (unsigned)st, w, h);
			glDeleteFramebuffers(1, fbo);
			glDeleteTextures(1, tex);
			*fbo = 0;
			*tex = 0;
			return -1;
		}
	}
	return 0;
}

static void log_gl_extensions(const char *phase, int *out_has_oes_egl_image)
{
	*out_has_oes_egl_image = 0;
	GLint num_ext = 0;
	glGetIntegerv(GL_NUM_EXTENSIONS, &num_ext);
	GLenum ge = glGetError();
	if (ge == GL_NO_ERROR && num_ext > 0) {
		for (GLint i = 0; i < num_ext; i++) {
			const char *ext = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
			if (!ext || !ext[0])
				continue;
			NX2P_INFO(NX2P_GPU, phase, "gl_ext: %s", ext);
			if (strcmp(ext, "GL_OES_EGL_image") == 0)
				*out_has_oes_egl_image = 1;
			if ((i & 31) == 31)
				nx2p_beat();
		}
		NX2P_INFO(NX2P_GPU, phase, "gl_ext count=%d", (int)num_ext);
		return;
	}
	const char *all = (const char *)glGetString(GL_EXTENSIONS);
	size_t n = gpu_log_ext_list(phase, "gl_ext", all);
	*out_has_oes_egl_image = gpu_has_ext(all, "GL_OES_EGL_image");
	NX2P_INFO(NX2P_GPU, phase, "gl_ext count=%zu (fallback string)", n);
}

#ifdef NX2_SWITCH2
static void ensure_shader_cache_dir(void)
{
	/* As in NX2PC (host/horizon/gpu_ouncevk.c:57), but inside the folder of
	 * this program, so that deleting the program leaves nothing behind. */
	const char *cache = "sdmc:/switch/" NX2P_NAME "-" NX2P_STAGE "/shader-cache";
	(void)mkdir("sdmc:/switch", 0777);
	(void)mkdir("sdmc:/switch/" NX2P_NAME "-" NX2P_STAGE, 0777);
	if (mkdir(cache, 0777) && errno != EEXIST)
		NX2P_WARN(NX2P_GPU, GPU_PH("INIT"), "mkdir(%s) errno=%d, shaders are compiled at every start", cache, errno);
	setenv("MESA_SHADER_CACHE_DIR", cache, 1);
	setenv("MESA_SHADER_CACHE_MAX_SIZE", "128M", 0);
}
#endif

static int gpu_step_init(struct gpu_env *env)
{
	struct nx2p_step s;
	memset(env, 0, sizeof(*env));
	env->dpy = EGL_NO_DISPLAY;

#ifdef NX2_SWITCH2
	/* Matches NX2PC host/horizon/gpu_ouncevk.c:844: refuse EGL when the host
	 * game provides < 8 MiB KSystemResource (Civ VII has 2 MiB and runs out). */
	struct nx2p_usage u;
	nx2p_usage(&u);
	if (u.sysres_total > 0 && u.sysres_total < (8ULL << 20)) {
		NX2P_WARN(NX2P_GPU, GPU_PH("INIT"), "refusing EGL: sysres_total=%llu KiB < 8192 KiB",
			  (unsigned long long)(u.sysres_total >> 10));
		nx2p_put_bool(GPU_PH("INIT"), "m8.egl_ok", 0);
		return -1;
	}
	ensure_shader_cache_dir();
#endif

	/* NX2PC host/horizon/gpu_ouncevk.c:852: register EGL debug callback before
	 * opening the display so any OunceVK initialization errors are captured. */
	env->debug_ctrl = (PFNEGLDEBUGMESSAGECONTROLKHRPROC)eglGetProcAddress("eglDebugMessageControlKHR");
	if (env->debug_ctrl)
		env->debug_ctrl(gpu_debug_cb, NULL);

	nx2p_begin(&s, NX2P_GPU, GPU_PH("INIT"), "eglGetDisplay + eglInitialize");
	uint64_t t0 = nx2h_monotonic_ns();
	/* NX2PC host/horizon/gpu_ouncevk.c:150: EGL_DEFAULT_DISPLAY on main thread.
	 * On PC with EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 this selects
	 * Mesa llvmpipe; on Switch 2 it opens OunceVK's nwindow platform after
	 * consoleExit() closed the CPU framebuffer (terminal.c:107-111). */
	env->dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (env->dpy == EGL_NO_DISPLAY) {
		EGLint ee = eglGetError();
		uint64_t dt = nx2h_monotonic_ns() - t0;
		(void)nx2p_end(&s, 0, (uint64_t)(unsigned)ee, "eglGetDisplay failed (%s)", gpu_egl_err_str((unsigned)ee));
		nx2p_put_bool(GPU_PH("INIT"), "m8.egl_ok", 0);
		nx2p_put_u64(GPU_PH("INIT"), "m8.egl_init_ns", dt, "ns");
		return -1;
	}
	if (!eglInitialize(env->dpy, &env->egl_maj, &env->egl_min)) {
		EGLint ee = eglGetError();
		uint64_t dt = nx2h_monotonic_ns() - t0;
		(void)nx2p_end(&s, 0, (uint64_t)(unsigned)ee, "eglInitialize failed (%s)", gpu_egl_err_str((unsigned)ee));
		env->dpy = EGL_NO_DISPLAY;
		nx2p_put_bool(GPU_PH("INIT"), "m8.egl_ok", 0);
		nx2p_put_u64(GPU_PH("INIT"), "m8.egl_init_ns", dt, "ns");
		return -1;
	}
	uint64_t init_ns = nx2h_monotonic_ns() - t0;
	env->egl_init_ok = 1;
	(void)nx2p_end(&s, 1, 0, "EGL %d.%d in %llu us", (int)env->egl_maj, (int)env->egl_min,
		       (unsigned long long)(init_ns / 1000ULL));

	/* NX2PC host/horizon/gpu_ouncevk.c:167-169: query EGL metadata. */
	const char *egl_vend = eglQueryString(env->dpy, EGL_VENDOR);
	const char *egl_ver = eglQueryString(env->dpy, EGL_VERSION);
	const char *egl_apis = eglQueryString(env->dpy, EGL_CLIENT_APIS);
	const char *egl_ext = eglQueryString(env->dpy, EGL_EXTENSIONS);
	const char *egl_cli_ext = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
	(void)eglGetError(); /* EGL_NO_DISPLAY query may set EGL_BAD_DISPLAY if client exts unsupported */

	NX2P_INFO(NX2P_GPU, GPU_PH("INIT"), "vendor=%s apis=%s", egl_vend ? egl_vend : "?", egl_apis ? egl_apis : "?");
	size_t n_cli = gpu_log_ext_list(GPU_PH("EXT"), "egl_client_ext", egl_cli_ext);
	size_t n_egl = gpu_log_ext_list(GPU_PH("EXT"), "egl_ext", egl_ext);
	NX2P_INFO(NX2P_GPU, GPU_PH("EXT"), "egl_ext count=%zu (client=%zu)", n_egl, n_cli);

	env->has_surfaceless = gpu_has_ext(egl_ext, "EGL_KHR_surfaceless_context");
	int has_img_base = gpu_has_ext(egl_ext, "EGL_KHR_image_base") || gpu_has_ext(egl_ext, "EGL_KHR_image");
	int has_tex2d_img = gpu_has_ext(egl_ext, "EGL_KHR_gl_texture_2D_image");
	env->has_khr_fence = gpu_has_ext(egl_ext, "EGL_KHR_fence_sync");
	env->has_native_fence = gpu_has_ext(egl_ext, "EGL_ANDROID_native_fence_sync");

	env->create_image_khr = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
	env->destroy_image_khr = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
	env->create_sync_khr = (PFNEGLCREATESYNCKHRPROC)eglGetProcAddress("eglCreateSyncKHR");
	env->destroy_sync_khr = (PFNEGLDESTROYSYNCKHRPROC)eglGetProcAddress("eglDestroySyncKHR");
	env->client_wait_sync_khr = (PFNEGLCLIENTWAITSYNCKHRPROC)eglGetProcAddress("eglClientWaitSyncKHR");
	env->image_target_tex2d = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");

	/* Choose RGBA8 ES3 Pbuffer-capable config for offscreen steps
	 * (NX2PC gfx/guest/libegl_nx2.c:663-674). */
	static const EGLint off_attr[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
		EGL_DEPTH_SIZE, 0,
		EGL_NONE
	};
	EGLint ncfg = 0;
	if (!eglChooseConfig(env->dpy, off_attr, &env->offscreen_cfg, 1, &ncfg) || ncfg < 1) {
		static const EGLint fallback_attr[] = {
			EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
			EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
			EGL_NONE
		};
		if (!eglChooseConfig(env->dpy, fallback_attr, &env->offscreen_cfg, 1, &ncfg) || ncfg < 1) {
			EGLint ee = eglGetError();
			NX2P_ERROR(NX2P_GPU, GPU_PH("INIT"), "eglChooseConfig(offscreen) failed (%#x %s)",
				   (unsigned)ee, gpu_egl_err_str((unsigned)ee));
			nx2p_put_bool(GPU_PH("INIT"), "m8.egl_ok", 0);
			nx2p_put_u64(GPU_PH("INIT"), "m8.egl_init_ns", init_ns, "ns");
			return -1;
		}
	}

	/* Create a temporary ES3 context to query GLES version, renderer, limits,
	 * and GL extensions. */
	struct gpu_offscreen probe_ctx;
	nx2p_begin(&s, NX2P_GPU, GPU_PH("INIT"), "query GLES3 info");
	if (gpu_offscreen_open(env, &probe_ctx, GPU_PH("INIT")) != 0) {
		(void)nx2p_end(&s, 0, (uint64_t)(unsigned)eglGetError(), "offscreen ES3 context failed");
		nx2p_put_bool(GPU_PH("INIT"), "m8.egl_ok", 0);
		nx2p_put_u64(GPU_PH("INIT"), "m8.egl_init_ns", init_ns, "ns");
		return -1;
	}
	const char *gl_ver_raw = (const char *)glGetString(GL_VERSION);
	const char *gl_ren_raw = (const char *)glGetString(GL_RENDERER);
	const char *gl_ven_raw = (const char *)glGetString(GL_VENDOR);
	/* Copy driver-owned strings before destroying probe_ctx: Mesa frees
	 * context-allocated GL_VERSION/GL_RENDERER strings on eglDestroyContext. */
	char gl_ver[160], gl_ren[160], gl_ven[160];
	nx2p_snprintf(gl_ver, sizeof(gl_ver), "%s", gl_ver_raw ? gl_ver_raw : "?");
	nx2p_snprintf(gl_ren, sizeof(gl_ren), "%s", gl_ren_raw ? gl_ren_raw : "?");
	nx2p_snprintf(gl_ven, sizeof(gl_ven), "%s", gl_ven_raw ? gl_ven_raw : "?");
	GLint max_tex = 0;
	glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex);
	int has_oes_egl_image = 0;
	log_gl_extensions(GPU_PH("EXT"), &has_oes_egl_image);
	int q_errs = gpu_check_errors(GPU_PH("INIT"), "step1_query", 1);
	(void)gpu_offscreen_close(env, &probe_ctx, GPU_PH("INIT"));
	(void)nx2p_end(&s, q_errs == 0 && max_tex > 0, (uint64_t)q_errs, "vendor=%s renderer=%s max_tex=%d",
		       gl_ven, gl_ren, (int)max_tex);

	env->has_egl_image = has_img_base && has_tex2d_img && has_oes_egl_image &&
			     env->create_image_khr != NULL && env->destroy_image_khr != NULL &&
			     env->image_target_tex2d != NULL;
	NX2P_INFO(NX2P_GPU, GPU_PH("INIT"),
		  "caps: surfaceless=%d img_base=%d tex2d_img=%d oes_egl_img=%d khr_fence=%d native_fence=%d procs=%d",
		  env->has_surfaceless, has_img_base, has_tex2d_img, has_oes_egl_image, env->has_khr_fence,
		  env->has_native_fence,
		  env->create_image_khr && env->destroy_image_khr && env->image_target_tex2d ? 1 : 0);

	nx2p_put_bool(GPU_PH("INIT"), "m8.egl_ok", 1);
	nx2p_put_u64(GPU_PH("INIT"), "m8.egl_init_ns", init_ns, "ns");
	nx2p_put_str(GPU_PH("INIT"), "m8.egl_version", "%s", egl_ver ? egl_ver : "?");
	nx2p_put_str(GPU_PH("INIT"), "m8.gles_version", "%s", gl_ver);
	nx2p_put_str(GPU_PH("INIT"), "m8.renderer", "%s", gl_ren);
	nx2p_put_u64(GPU_PH("INIT"), "m8.max_texture", max_tex > 0 ? (uint64_t)max_tex : 0ULL, "");
	nx2p_put_bool(GPU_PH("INIT"), "m8.has_egl_image", env->has_egl_image);
	nx2p_put_bool(GPU_PH("INIT"), "m8.has_native_fence", env->has_native_fence);
	(void)gpu_check_errors(GPU_PH("INIT"), "step1_end", 0);
	return 0;
}

static int gpu_step_teardown(struct gpu_env *env)
{
	struct nx2p_step s;
	int ok = 1;
	nx2p_begin(&s, NX2P_GPU, GPU_PH("TEARDOWN"), "eglTerminate + eglReleaseThread");
	/* NX2PC host/horizon/gpu_ouncevk.c:574-600 nx2h_gpu_fini:
	 * 1. Ensure no context/surface remains current on the main thread
	 * 2. eglTerminate(dpy) on the same thread that opened it
	 * 3. Unregister EGL debug callback
	 * 4. eglReleaseThread() */
	if (env->dpy != EGL_NO_DISPLAY) {
		if (eglGetCurrentContext() != EGL_NO_CONTEXT ||
		    eglGetCurrentSurface(EGL_DRAW) != EGL_NO_SURFACE ||
		    eglGetCurrentSurface(EGL_READ) != EGL_NO_SURFACE) {
			if (!eglMakeCurrent(env->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT)) {
				NX2P_WARN(NX2P_GPU, GPU_PH("TEARDOWN"), "final eglMakeCurrent failed (%#x)",
					  (unsigned)eglGetError());
				ok = 0;
			}
		}
		if (env->egl_init_ok) {
			if (!eglTerminate(env->dpy)) {
				EGLint ee = eglGetError();
				NX2P_WARN(NX2P_GPU, GPU_PH("TEARDOWN"), "eglTerminate failed (%#x %s)",
					  (unsigned)ee, gpu_egl_err_str((unsigned)ee));
				ok = 0;
			}
			env->egl_init_ok = 0;
		}
		env->dpy = EGL_NO_DISPLAY;
	}
	if (env->debug_ctrl) {
		env->debug_ctrl(NULL, NULL);
		env->debug_ctrl = NULL;
	}
	if (!eglReleaseThread()) {
		NX2P_WARN(NX2P_GPU, GPU_PH("TEARDOWN"), "eglReleaseThread failed (%#x)", (unsigned)eglGetError());
		ok = 0;
	}
	if (gpu_check_errors(GPU_PH("TEARDOWN"), "step6_end", 0) != 0)
		ok = 0;
	(void)nx2p_end(&s, ok, ok ? 0 : 1, NULL);
	nx2p_put_bool(GPU_PH("TEARDOWN"), "m8.teardown_ok", ok);
	return ok ? 0 : -1;
}

int nx2p_gpu_m8_run(void)
{
	struct gpu_env env;
	nx2p_beat();

	/* Step 1: EGL + GLES3 initialization and extension enumeration. */
	if (gpu_step_init(&env) != 0) {
		(void)gpu_step_teardown(&env);
		return -1;
	}
	nx2p_beat();

	/* Step 2: cross-thread EGLImage sharing. Errors here must NOT prevent
	 * Steps 3 through 6 from executing. */
	if (!nx2p_app_exit_wanted()) {
		gpu_step_image_share(&env);
		nx2p_beat();
	}

	/* Step 3: glReadPixels and glTexSubImage2D baseline comparison. */
	if (!nx2p_app_exit_wanted()) {
		gpu_step_copy_bench(&env);
		nx2p_beat();
	}

	/* Step 4: 1280x720 presentation (window on Switch 2, Pbuffer on PC). */
	if (!nx2p_app_exit_wanted()) {
		gpu_step_present(&env);
		nx2p_beat();
	}

	/* Step 5: 8 concurrent contexts + 20 context create/destroy leak check. */
	if (!nx2p_app_exit_wanted()) {
		gpu_step_contexts(&env);
		nx2p_beat();
	}

	/* Step 6: clean teardown in NX2PC order so consoleInit() can reopen. */
	int td = gpu_step_teardown(&env);
	nx2p_beat();
	return td;
}

int nx2p_gpu_m11_run(void)
{
	struct gpu_env env;
	struct gpu_offscreen root;
	int rc = -1;
	nx2p_beat();
	if (gpu_step_init(&env) == 0) {
		if (gpu_offscreen_open(&env, &root, GPU_PH("SHARE")) == 0) {
			/* a context can only be shared with while it is current nowhere */
			(void)eglMakeCurrent(env.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
			env.share_root = root.ctx;
			if (!nx2p_app_exit_wanted())
				gpu_step_image_share(&env);
			env.share_root = EGL_NO_CONTEXT;
			rc = gpu_offscreen_close(&env, &root, GPU_PH("SHARE"));
		}
	}
	nx2p_beat();
	return gpu_step_teardown(&env) || rc ? -1 : 0;
}

#else /* !NX2_WITH_OUNCEVK_GL && !NX2P_HAVE_EGL */

int nx2p_gpu_m11_run(void) { return nx2p_gpu_m8_run(); }

int nx2p_gpu_m8_run(void)
{
#ifdef NX2_SIM
	const char *why = "static QEMU simulator has no EGL/GLES library";
#elif defined(NX2_SWITCH2)
	const char *why = "built without libouncevk-gl.a";
#else
	const char *why = "host target built without EGL/GLESv2 (NX2P_HAVE_EGL not set)";
#endif
	nx2p_log(NX2P_GPU, NX2P_K, NX2P_STAGE ".GPU", "SKIP", "no graphics here: %s", why);
	return 0;
}

#endif
