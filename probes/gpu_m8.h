/* SPDX-License-Identifier: GPL-2.0-or-later
 * Internal definitions for the M8 GPU measurement probe.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_GPU_M8_H
#define NX2P_GPU_M8_H

#include <stdint.h>

#ifndef NX2P_STAGE
#define NX2P_STAGE "S0"
#endif

#define GPU_PH(x) NX2P_STAGE ".GPU." x
#define GPU_W 1280
#define GPU_H 720

/* Entry points registered in probes/gpu_list.c. */
int nx2p_gpu_m8_run(void);
/* M11: the same exchange of pictures between two threads, but through contexts
 * that share their objects. The console's EGL has no EGLImage (M8). */
int nx2p_gpu_m11_run(void);

#if defined(NX2_WITH_OUNCEVK_GL) || defined(NX2P_HAVE_EGL)
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

struct gpu_offscreen {
	EGLContext ctx;
	EGLSurface pbuf;
};

struct gpu_env {
	EGLDisplay dpy;
	EGLConfig offscreen_cfg;
	EGLint egl_maj;
	EGLint egl_min;
	int has_surfaceless;
	int has_egl_image;
	int has_khr_fence;
	int has_native_fence;
	int egl_init_ok;
	EGLContext share_root;       /* M11: every context shares with this one */
	PFNEGLDEBUGMESSAGECONTROLKHRPROC debug_ctrl;
	PFNEGLCREATEIMAGEKHRPROC create_image_khr;
	PFNEGLDESTROYIMAGEKHRPROC destroy_image_khr;
	PFNEGLCREATESYNCKHRPROC create_sync_khr;
	PFNEGLDESTROYSYNCKHRPROC destroy_sync_khr;
	PFNEGLCLIENTWAITSYNCKHRPROC client_wait_sync_khr;
	PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_target_tex2d;
};

/* Logs any pending EGL and (when has_ctx != 0) GL errors; returns error count. */
int gpu_check_errors(const char *phase, const char *where, int has_ctx);

/* Creates an ES3 context with EGL_NO_CONTEXT share and binds it offscreen
 * (surfaceless if supported, else 1x1 Pbuffer as in libegl_nx2.c:949). */
int gpu_offscreen_open(const struct gpu_env *env, struct gpu_offscreen *out, const char *phase);

/* Unbinds and destroys ctx and optional 1x1 Pbuffer in NX2PC order
 * (gpu_ouncevk.c:815-835, egl_track.h:118-120). */
int gpu_offscreen_close(const struct gpu_env *env, struct gpu_offscreen *off, const char *phase);

/* Compiles a GLES 3.00 shader program and creates a fullscreen quad VAO+VBO. */
GLuint gpu_build_program(const char *phase, const char *vs_src, const char *fs_src);
int gpu_quad_create(GLuint *vao, GLuint *vbo);
void gpu_quad_destroy(GLuint *vao, GLuint *vbo);

/* Creates an RGBA8 2D texture (NEAREST, CLAMP_TO_EDGE, base/max level 0) and
 * optionally attaches it to a newly created FBO when fbo != NULL. */
int gpu_target_create(int w, int h, const void *pixels, GLuint *tex, GLuint *fbo, const char *phase);

/* Step 2: cross-thread unshared-context EGLImage sharing and FBO rendering. */
void gpu_step_image_share(const struct gpu_env *env);

/* Step 3: 60x glReadPixels and 60x glTexSubImage2D at 1280x720 RGBA8. */
void gpu_step_copy_bench(const struct gpu_env *env);

/* Step 4: 180 frames at 1280x720 with moving color bar and eglSwapInterval(1). */
void gpu_step_present(const struct gpu_env *env);

/* Step 5: 8 concurrent threads/contexts + 20 create/destroy leak cycles. */
void gpu_step_contexts(const struct gpu_env *env);
#endif

#endif
