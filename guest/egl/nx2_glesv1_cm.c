/* SPDX-License-Identifier: GPL-2.0-or-later
 * Guest OpenGL ES 1.1 CM bridge (libGLESv1_CM_nx2.so) forwarding through libGLESv2_nx2 and nx2_hostcall.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "nx2_os.h"
#include "nx2_egl_abi.h"

#ifndef NX2_EGL_HOST_TEST

__attribute__((visibility("hidden"))) void *nx2_gl1_hostcall;
static void nx2_gl1_noop(void) {}

/* Stateful entrypoints shared with GLES2/3: tail-call directly into libGLESv2_nx2.so's
 * C wrappers (resolved via nx2_gles_get_proc) so GLES 1.1 shares default-FBO redirection,
 * Gralloc EGLImage sync, external texture emulation and error state without self-recursion. */
#define NX2_GL1_STATEFUL_LIST(X) \
	X(glActiveTexture) X(glBindFramebufferOES) X(glBindTexture) \
	X(glCheckFramebufferStatusOES) X(glClear) X(glCopyTexImage2D) \
	X(glCopyTexSubImage2D) X(glDeleteFramebuffersOES) X(glDeleteRenderbuffersOES) \
	X(glDeleteTextures) X(glDiscardFramebufferEXT) X(glDrawArrays) X(glDrawElements) \
	X(glEGLImageTargetRenderbufferStorageOES) X(glEGLImageTargetTexture2DOES) \
	X(glFinish) X(glFlush) X(glFramebufferRenderbufferOES) X(glFramebufferTexture2DOES) \
	X(glGetError) X(glGetFramebufferAttachmentParameterivOES) X(glGetIntegerv) \
	X(glGetString) X(glGetTexParameterfv) X(glGetTexParameteriv) \
	X(glMultiDrawArraysEXT) X(glMultiDrawElementsEXT) X(glReadPixels) \
	X(glRenderbufferStorageOES) X(glTexImage2D) X(glTexParameterf) \
	X(glTexParameterfv) X(glTexParameteri) X(glTexParameteriv) X(glTexSubImage2D)

/* Fixed-function GLES 1.1 and stateless OES entrypoints: direct W^X nx2_hostcall stubs. */
#define NX2_GL1_PASSTHROUGH_LIST(X) \
	X(glAlphaFunc) X(glAlphaFuncx) X(glAlphaFuncxOES) X(glBindBuffer) \
	X(glBindRenderbufferOES) X(glBindVertexArrayOES) X(glBlendEquationOES) \
	X(glBlendEquationSeparateOES) X(glBlendFunc) X(glBlendFuncSeparateOES) \
	X(glBufferData) X(glBufferSubData) X(glClearColor) X(glClearColorx) \
	X(glClearColorxOES) X(glClearDepthf) X(glClearDepthfOES) X(glClearDepthx) \
	X(glClearDepthxOES) X(glClearStencil) X(glClientActiveTexture) X(glClipPlanef) \
	X(glClipPlanefOES) X(glClipPlanex) X(glClipPlanexOES) X(glColor4f) X(glColor4ub) \
	X(glColor4x) X(glColor4xOES) X(glColorMask) X(glColorPointer) \
	X(glCompressedTexImage2D) X(glCompressedTexSubImage2D) X(glCullFace) \
	X(glCurrentPaletteMatrixOES) X(glDeleteBuffers) X(glDeleteVertexArraysOES) \
	X(glDepthFunc) X(glDepthMask) X(glDepthRangef) X(glDepthRangefOES) X(glDepthRangex) \
	X(glDepthRangexOES) X(glDisable) X(glDisableClientState) X(glDrawTexfOES) \
	X(glDrawTexfvOES) X(glDrawTexiOES) X(glDrawTexivOES) X(glDrawTexsOES) \
	X(glDrawTexsvOES) X(glDrawTexxOES) X(glDrawTexxvOES) X(glEnable) \
	X(glEnableClientState) X(glFogf) X(glFogfv) X(glFogx) X(glFogxOES) X(glFogxv) \
	X(glFogxvOES) X(glFrontFace) X(glFrustumf) X(glFrustumfOES) X(glFrustumx) \
	X(glFrustumxOES) X(glGenBuffers) X(glGenFramebuffersOES) X(glGenRenderbuffersOES) \
	X(glGenTextures) X(glGenVertexArraysOES) X(glGenerateMipmapOES) X(glGetBooleanv) \
	X(glGetBufferParameteriv) X(glGetBufferPointervOES) X(glGetClipPlanef) \
	X(glGetClipPlanefOES) X(glGetClipPlanex) X(glGetClipPlanexOES) X(glGetFixedv) \
	X(glGetFixedvOES) X(glGetFloatv) X(glGetLightfv) X(glGetLightxv) X(glGetLightxvOES) \
	X(glGetMaterialfv) X(glGetMaterialxv) X(glGetMaterialxvOES) X(glGetPointerv) \
	X(glGetRenderbufferParameterivOES) X(glGetTexEnvfv) X(glGetTexEnviv) \
	X(glGetTexEnvxv) X(glGetTexEnvxvOES) X(glGetTexGenfvOES) X(glGetTexGenivOES) \
	X(glGetTexGenxvOES) X(glGetTexParameterxv) X(glGetTexParameterxvOES) X(glHint) \
	X(glIsBuffer) X(glIsEnabled) X(glIsFramebufferOES) X(glIsRenderbufferOES) \
	X(glIsTexture) X(glIsVertexArrayOES) X(glLightModelf) X(glLightModelfv) \
	X(glLightModelx) X(glLightModelxOES) X(glLightModelxv) X(glLightModelxvOES) \
	X(glLightf) X(glLightfv) X(glLightx) X(glLightxOES) X(glLightxv) X(glLightxvOES) \
	X(glLineWidth) X(glLineWidthx) X(glLineWidthxOES) X(glLoadIdentity) \
	X(glLoadMatrixf) X(glLoadMatrixx) X(glLoadMatrixxOES) \
	X(glLoadPaletteFromModelViewMatrixOES) X(glLogicOp) X(glMapBufferOES) \
	X(glMaterialf) X(glMaterialfv) X(glMaterialx) X(glMaterialxOES) X(glMaterialxv) \
	X(glMaterialxvOES) X(glMatrixIndexPointerOES) X(glMatrixMode) X(glMultMatrixf) \
	X(glMultMatrixx) X(glMultMatrixxOES) X(glMultiTexCoord4f) X(glMultiTexCoord4x) \
	X(glMultiTexCoord4xOES) X(glNormal3f) X(glNormal3x) X(glNormal3xOES) \
	X(glNormalPointer) X(glOrthof) X(glOrthofOES) X(glOrthox) X(glOrthoxOES) \
	X(glPixelStorei) X(glPointParameterf) X(glPointParameterfv) X(glPointParameterx) \
	X(glPointParameterxOES) X(glPointParameterxv) X(glPointParameterxvOES) \
	X(glPointSize) X(glPointSizePointerOES) X(glPointSizex) X(glPointSizexOES) \
	X(glPolygonOffset) X(glPolygonOffsetx) X(glPolygonOffsetxOES) X(glPopMatrix) \
	X(glPushMatrix) X(glQueryMatrixxOES) X(glRotatef) X(glRotatex) X(glRotatexOES) \
	X(glSampleCoverage) X(glSampleCoveragex) X(glSampleCoveragexOES) X(glScalef) \
	X(glScalex) X(glScalexOES) X(glScissor) X(glShadeModel) X(glStencilFunc) \
	X(glStencilMask) X(glStencilOp) X(glTexCoordPointer) X(glTexEnvf) X(glTexEnvfv) \
	X(glTexEnvi) X(glTexEnviv) X(glTexEnvx) X(glTexEnvxOES) X(glTexEnvxv) \
	X(glTexEnvxvOES) X(glTexGenfOES) X(glTexGenfvOES) X(glTexGeniOES) \
	X(glTexGenivOES) X(glTexGenxOES) X(glTexGenxvOES) X(glTexParameterx) \
	X(glTexParameterxOES) X(glTexParameterxv) X(glTexParameterxvOES) X(glTranslatef) \
	X(glTranslatex) X(glTranslatexOES) X(glUnmapBufferOES) X(glVertexPointer) \
	X(glViewport) X(glWeightPointerOES)

enum {
#define X(name) GL1S_##name,
	NX2_GL1_STATEFUL_LIST(X)
#undef X
	GL1S_COUNT
};

static const char *const gl1_stateful_names[GL1S_COUNT] = {
#define X(name) #name,
	NX2_GL1_STATEFUL_LIST(X)
#undef X
};

#define NX2_GL1_GUEST_STUB(name) \
	__asm__( \
		".pushsection .text\n" \
		".balign 4\n" \
		".global " #name "\n" \
		".type " #name ", %function\n" \
		#name ":\n" \
		"	adrp x16, nx2_gl1_gslot_" #name "\n" \
		"	ldr  x16, [x16, :lo12:nx2_gl1_gslot_" #name "]\n" \
		"	br   x16\n" \
		".size " #name ", . - " #name "\n" \
		".popsection\n" \
		".pushsection .data\n" \
		".balign 8\n" \
		".hidden nx2_gl1_gslot_" #name "\n" \
		"nx2_gl1_gslot_" #name ":\n" \
		"	.quad nx2_gl1_noop\n" \
		".popsection\n" \
	); \
	extern void *nx2_gl1_gslot_##name __attribute__((visibility("hidden")));

NX2_GL1_STATEFUL_LIST(NX2_GL1_GUEST_STUB)

static void **const gl1_stateful_slots[GL1S_COUNT] = {
#define X(name) &nx2_gl1_gslot_##name,
	NX2_GL1_STATEFUL_LIST(X)
#undef X
};

enum {
#define X(name) GL1P_##name,
	NX2_GL1_PASSTHROUGH_LIST(X)
#undef X
	GL1P_COUNT
};

static const char *const gl1_pass_names[GL1P_COUNT] = {
#define X(name) #name,
	NX2_GL1_PASSTHROUGH_LIST(X)
#undef X
};

#define NX2_GL1_HOST_STUB(name) \
	__asm__( \
		".pushsection .text\n" \
		".balign 4\n" \
		".global " #name "\n" \
		".type " #name ", %function\n" \
		#name ":\n" \
		"	adrp x16, nx2_gl1_hslot_" #name "\n" \
		"	ldr  x16, [x16, :lo12:nx2_gl1_hslot_" #name "]\n" \
		"	adrp x17, nx2_gl1_hostcall\n" \
		"	ldr  x17, [x17, :lo12:nx2_gl1_hostcall]\n" \
		"	br   x17\n" \
		".size " #name ", . - " #name "\n" \
		".popsection\n" \
		".pushsection .data\n" \
		".balign 8\n" \
		".hidden nx2_gl1_hslot_" #name "\n" \
		"nx2_gl1_hslot_" #name ":\n" \
		"	.quad 0\n" \
		".popsection\n" \
	); \
	extern void *nx2_gl1_hslot_##name __attribute__((visibility("hidden")));

NX2_GL1_PASSTHROUGH_LIST(NX2_GL1_HOST_STUB)

static void **const gl1_pass_slots[GL1P_COUNT] = {
#define X(name) &nx2_gl1_hslot_##name,
	NX2_GL1_PASSTHROUGH_LIST(X)
#undef X
};

__attribute__((constructor))
static void nx2_gl1_ctor(void)
{
	if (nx2_gles_bridge_init() != 0)
		return;
	struct nx2_gpu_info gi;
	memset(&gi, 0, sizeof(gi));
	if (syscall(NX2_SYS_GPU_INFO, &gi) != 0 || !gi.hostcall_entry)
		return;
	nx2_gl1_hostcall = (void *)(uintptr_t)gi.hostcall_entry;
	for (int i = 0; i < GL1S_COUNT; i++) {
		void *fn = nx2_gles_get_proc(gl1_stateful_names[i]);
		*gl1_stateful_slots[i] = fn ? fn : (void *)nx2_gl1_noop;
	}
	for (int i = 0; i < GL1P_COUNT; i++) {
		void *hf = nx2_gles_host_sym(gl1_pass_names[i]);
		*gl1_pass_slots[i] = hf ? hf : (void *)nx2_gl1_noop;
	}
}

#endif /* !NX2_EGL_HOST_TEST */
