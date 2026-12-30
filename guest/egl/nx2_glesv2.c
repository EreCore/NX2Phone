/* SPDX-License-Identifier: GPL-2.0-or-later
 * Guest OpenGL ES 2.0/3.2 bridge (libGLESv2_nx2.so) for single-address-space host GPU calls.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "nx2_os.h"
#include "nx2_egl_abi.h"
#include "nx2_glsl_rewrite.h"

#ifdef NX2_EGL_HOST_TEST
#define GL_PUB(fn) drv_##fn
#define EXPORT_SYM
#else
#define GL_PUB(fn) fn
#define EXPORT_SYM __attribute__((visibility("default")))
#endif

/* GLES 2.0 / 3.2 constants (avoid host header ABI skew in freestanding builds) */
#define GL_FALSE					0
#define GL_TRUE						1
#define GL_NO_ERROR					0
#define GL_INVALID_ENUM					0x0500
#define GL_INVALID_VALUE				0x0501
#define GL_INVALID_OPERATION				0x0502
#define GL_OUT_OF_MEMORY				0x0505
#define GL_FRONT_LEFT					0x0400
#define GL_BACK_LEFT					0x0402
#define GL_FRONT					0x0404
#define GL_BACK						0x0405
#define GL_LEFT						0x0406
#define GL_FRONT_AND_BACK				0x0408
#define GL_NONE						0
#define GL_TEXTURE_2D					0x0DE1
#define GL_TEXTURE_EXTERNAL_OES				0x8D65
#define GL_SAMPLER_2D					0x8B5E
#define GL_SAMPLER_EXTERNAL_OES				0x8D66
#define GL_TEXTURE_BINDING_2D				0x8069
#define GL_TEXTURE_BINDING_EXTERNAL_OES			0x8D67
#define GL_REQUIRED_TEXTURE_IMAGE_UNITS_OES		0x8D68
#define GL_ACTIVE_TEXTURE				0x84E0
#define GL_TEXTURE0					0x84C0
#define GL_TEXTURE_MAG_FILTER				0x2800
#define GL_TEXTURE_MIN_FILTER				0x2801
#define GL_TEXTURE_WRAP_S				0x2802
#define GL_TEXTURE_WRAP_T				0x2803
#define GL_NEAREST					0x2600
#define GL_LINEAR					0x2601
#define GL_CLAMP_TO_EDGE				0x812F
#define GL_UNSIGNED_BYTE				0x1401
#define GL_RGBA						0x1908
#define GL_RGBA8					0x8058
#define GL_RGB565					0x8D62
#define GL_RGB10_A2					0x8059
#define GL_R8						0x8229
#define GL_DEPTH_COMPONENT16				0x81A5
#define GL_DEPTH_COMPONENT24				0x81A6
#define GL_DEPTH24_STENCIL8				0x88F0
#define GL_STENCIL_INDEX8				0x8D48
#define GL_COLOR_BUFFER_BIT				0x00004000
#define GL_DEPTH_BUFFER_BIT				0x00000100
#define GL_STENCIL_BUFFER_BIT				0x00000400
#define GL_COLOR					0x1800
#define GL_DEPTH					0x1801
#define GL_STENCIL					0x1802
#define GL_TEXTURE					0x1702
#define GL_RENDERBUFFER					0x8D41
#define GL_RENDERBUFFER_BINDING				0x8CA7
#define GL_FRAMEBUFFER					0x8D40
#define GL_READ_FRAMEBUFFER				0x8CA8
#define GL_DRAW_FRAMEBUFFER				0x8CA9
#define GL_FRAMEBUFFER_BINDING				0x8CA6
#define GL_DRAW_FRAMEBUFFER_BINDING			0x8CA6
#define GL_READ_FRAMEBUFFER_BINDING			0x8CAA
#define GL_COLOR_ATTACHMENT0				0x8CE0
#define GL_DEPTH_ATTACHMENT				0x8D00
#define GL_STENCIL_ATTACHMENT				0x8D20
#define GL_DEPTH_STENCIL_ATTACHMENT			0x821A
#define GL_FRAMEBUFFER_COMPLETE				0x8CD5
#define GL_FRAMEBUFFER_DEFAULT				0x8218
#define GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE		0x8CD0
#define GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME		0x8CD1
#define GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL		0x8CD2
#define GL_DRAW_BUFFER					0x0C01
#define GL_READ_BUFFER					0x0C02
#define GL_DRAW_BUFFER0					0x8825
#define GL_SCISSOR_TEST					0x0C11
#define GL_SCISSOR_BOX					0x0C10
#define GL_VIEWPORT					0x0BA2
#define GL_COLOR_WRITEMASK				0x0C23
#define GL_DEPTH_WRITEMASK				0x0B72
#define GL_STENCIL_WRITEMASK				0x0B98
#define GL_STENCIL_BACK_WRITEMASK			0x8CA5
#define GL_COLOR_CLEAR_VALUE				0x0C22
#define GL_DEPTH_CLEAR_VALUE				0x0B73
#define GL_STENCIL_CLEAR_VALUE				0x0B91
#define GL_PACK_ALIGNMENT				0x0D05
#define GL_UNPACK_ALIGNMENT				0x0CF5
#define GL_PACK_ROW_LENGTH				0x0D02
#define GL_UNPACK_ROW_LENGTH				0x0CF2
#define GL_PIXEL_PACK_BUFFER				0x88EB
#define GL_PIXEL_PACK_BUFFER_BINDING			0x88ED
#define GL_PIXEL_UNPACK_BUFFER				0x88EC
#define GL_PIXEL_UNPACK_BUFFER_BINDING			0x88EF
#define GL_FRAMEBUFFER_SRGB_EXT				0x8DB9
#define GL_VENDOR					0x1F00
#define GL_RENDERER					0x1F01
#define GL_VERSION					0x1F02
#define GL_EXTENSIONS					0x1F03
#define GL_NUM_EXTENSIONS				0x821D
#define GL_SHADER_SOURCE_LENGTH				0x8B88
#define GL_CURRENT_PROGRAM				0x8B8D
#define GL_NUM_PROGRAM_BINARY_FORMATS			0x87FE
#define GL_PROGRAM_BINARY_FORMATS			0x87FF

#define NX2_MAX_TEX_UNITS				64
#define NX2_PARTS_MAX					16

/* ---- AArch64 W^X hostcall passthrough stubs (compiled only for bionic guest .so) ---- */
#ifndef NX2_EGL_HOST_TEST

#define DYN_STUBS	4096
#define DYN_STUB_SIZE	20

__attribute__((visibility("hidden"))) void *nx2_gl_hostcall;
__attribute__((visibility("hidden"))) void *nx2_gl_dyn_slots[DYN_STUBS];
extern const char nx2_gl_dyn_stubs[] __attribute__((visibility("hidden")));

static void nx2_gl_noop_host(void) {}

__asm__(
	".pushsection .text\n"
	".balign 16\n"
	".hidden nx2_gl_dyn_stubs\n"
	"nx2_gl_dyn_stubs:\n"
	".set nx2_gloff, 0\n"
	".rept 4096\n"
	"	adrp x16, nx2_gl_dyn_slots + nx2_gloff\n"
	"	ldr  x16, [x16, :lo12:nx2_gl_dyn_slots + nx2_gloff]\n"
	"	adrp x17, nx2_gl_hostcall\n"
	"	ldr  x17, [x17, :lo12:nx2_gl_hostcall]\n"
	"	br   x17\n"
	".set nx2_gloff, nx2_gloff + 8\n"
	".endr\n"
	".popsection\n"
);

/* Direct pass-through GLES 2.0 / 3.0 / 3.1 / 3.2 symbols that need no guest state tracking. */
#define NX2_GL_PASSTHROUGH_LIST(X) \
	X(glBindAttribLocation) X(glBindBuffer) X(glBindRenderbuffer) X(glBindVertexArray) \
	X(glBlendColor) X(glBlendEquation) X(glBlendEquationSeparate) X(glBlendFunc) \
	X(glBlendFuncSeparate) X(glBufferData) X(glBufferSubData) X(glClearColor) \
	X(glClearDepthf) X(glClearStencil) X(glColorMask) X(glCompileShader) \
	X(glCreateShader) \
	X(glCullFace) X(glDeleteBuffers) X(glDeleteVertexArrays) X(glDepthFunc) \
	X(glDepthMask) X(glDepthRangef) X(glDisable) X(glDisableVertexAttribArray) \
	X(glEnable) X(glEnableVertexAttribArray) X(glFrontFace) X(glGenBuffers) \
	X(glGenFramebuffers) X(glGenRenderbuffers) X(glGenTextures) X(glGenVertexArrays) \
	X(glGetActiveAttrib) X(glGetAttachedShaders) X(glGetAttribLocation) \
	X(glGetBooleanv) X(glGetBufferParameteriv) X(glGetFloatv) X(glGetProgramInfoLog) \
	X(glGetProgramiv) X(glGetRenderbufferParameteriv) X(glGetShaderInfoLog) \
	X(glGetShaderPrecisionFormat) X(glGetUniformLocation) X(glGetUniformfv) \
	X(glGetUniformiv) X(glGetVertexAttribPointerv) X(glGetVertexAttribfv) \
	X(glGetVertexAttribiv) X(glHint) X(glIsBuffer) X(glIsEnabled) X(glIsFramebuffer) \
	X(glIsProgram) X(glIsRenderbuffer) X(glIsShader) X(glIsTexture) X(glLineWidth) \
	X(glPixelStorei) X(glPolygonOffset) X(glReleaseShaderCompiler) X(glSampleCoverage) \
	X(glScissor) X(glShaderBinary) X(glStencilFunc) X(glStencilFuncSeparate) \
	X(glStencilMask) X(glStencilMaskSeparate) X(glStencilOp) X(glStencilOpSeparate) \
	X(glUniform1f) X(glUniform1fv) X(glUniform2f) X(glUniform2fv) X(glUniform2i) \
	X(glUniform2iv) X(glUniform3f) X(glUniform3fv) X(glUniform3i) X(glUniform3iv) \
	X(glUniform4f) X(glUniform4fv) X(glUniform4i) X(glUniform4iv) \
	X(glUniformMatrix2fv) X(glUniformMatrix3fv) X(glUniformMatrix4fv) \
	X(glValidateProgram) X(glVertexAttrib1f) X(glVertexAttrib1fv) X(glVertexAttrib2f) \
	X(glVertexAttrib2fv) X(glVertexAttrib3f) X(glVertexAttrib3fv) X(glVertexAttrib4f) \
	X(glVertexAttrib4fv) X(glVertexAttribPointer) X(glViewport) \
	/* GLES 3.0 core */ \
	X(glBeginQuery) X(glBeginTransformFeedback) X(glBindBufferBase) X(glBindBufferRange) \
	X(glBindSampler) X(glBindTransformFeedback) X(glClientWaitSync) \
	X(glCompressedTexImage3D) X(glCompressedTexSubImage3D) X(glCopyBufferSubData) \
	X(glCopyTexSubImage3D) X(glDeleteQueries) X(glDeleteSamplers) X(glDeleteSync) \
	X(glDeleteTransformFeedbacks) X(glEndQuery) X(glEndTransformFeedback) X(glFenceSync) \
	X(glFlushMappedBufferRange) X(glGenQueries) X(glGenSamplers) X(glGenTransformFeedbacks) \
	X(glGetActiveUniformBlockName) X(glGetActiveUniformBlockiv) X(glGetActiveUniformsiv) \
	X(glGetBufferParameteri64v) X(glGetBufferPointerv) X(glGetFragDataLocation) \
	X(glGetInteger64i_v) X(glGetInteger64v) X(glGetIntegeri_v) X(glGetInternalformativ) \
	X(glGetProgramBinary) X(glGetQueryObjectuiv) X(glGetQueryiv) X(glGetSamplerParameterfv) \
	X(glGetSamplerParameteriv) X(glGetSynciv) X(glGetTransformFeedbackVarying) \
	X(glGetUniformBlockIndex) X(glGetUniformIndices) X(glGetUniformuiv) \
	X(glGetVertexAttribIiv) X(glGetVertexAttribIuiv) X(glIsQuery) X(glIsSampler) \
	X(glIsSync) X(glIsTransformFeedback) X(glIsVertexArray) X(glMapBufferRange) \
	X(glPauseTransformFeedback) X(glProgramBinary) X(glProgramParameteri) \
	X(glRenderbufferStorageMultisample) X(glResumeTransformFeedback) X(glSamplerParameterf) \
	X(glSamplerParameterfv) X(glSamplerParameteri) X(glSamplerParameteriv) \
	X(glTexImage3D) X(glTexStorage3D) X(glTexSubImage3D) \
	X(glTransformFeedbackVaryings) X(glUniform1ui) X(glUniform1uiv) X(glUniform2ui) \
	X(glUniform2uiv) X(glUniform3ui) X(glUniform3uiv) X(glUniform4ui) X(glUniform4uiv) \
	X(glUniformBlockBinding) X(glUniformMatrix2x3fv) X(glUniformMatrix2x4fv) \
	X(glUniformMatrix3x2fv) X(glUniformMatrix3x4fv) X(glUniformMatrix4x2fv) \
	X(glUniformMatrix4x3fv) X(glUnmapBuffer) X(glVertexAttribDivisor) \
	X(glVertexAttribI4i) X(glVertexAttribI4iv) X(glVertexAttribI4ui) X(glVertexAttribI4uiv) \
	X(glVertexAttribIPointer) X(glWaitSync) \
	/* GLES 3.1 / 3.2 core */ \
	X(glActiveShaderProgram) X(glBindProgramPipeline) \
	X(glBindVertexBuffer) X(glBlendBarrier) X(glBlendEquationSeparatei) \
	X(glBlendEquationi) X(glBlendFuncSeparatei) X(glBlendFunci) X(glColorMaski) \
	X(glCreateShaderProgramv) X(glDebugMessageControl) \
	X(glDebugMessageInsert) X(glDeleteProgramPipelines) X(glDisablei) \
	X(glDispatchCompute) X(glDispatchComputeIndirect) X(glEnablei) \
	X(glFramebufferParameteri) X(glGenProgramPipelines) X(glGetBooleani_v) \
	X(glGetDebugMessageLog) X(glGetFramebufferParameteriv) X(glGetGraphicsResetStatus) \
	X(glGetMultisamplefv) X(glGetObjectLabel) X(glGetObjectPtrLabel) X(glGetPointerv) \
	X(glGetProgramInterfaceiv) X(glGetProgramPipelineInfoLog) X(glGetProgramPipelineiv) \
	X(glGetProgramResourceIndex) X(glGetProgramResourceLocation) X(glGetProgramResourceName) \
	X(glGetProgramResourceiv) X(glGetSamplerParameterIiv) X(glGetSamplerParameterIuiv) \
	X(glGetTexParameterIiv) \
	X(glGetTexParameterIuiv) X(glGetnUniformfv) X(glGetnUniformiv) X(glGetnUniformuiv) \
	X(glIsEnabledi) X(glIsProgramPipeline) X(glMemoryBarrier) X(glMemoryBarrierByRegion) \
	X(glMinSampleShading) X(glObjectLabel) X(glObjectPtrLabel) X(glPatchParameteri) \
	X(glPopDebugGroup) X(glPrimitiveBoundingBox) X(glProgramUniform1f) \
	X(glProgramUniform1fv) X(glProgramUniform1i) X(glProgramUniform1iv) \
	X(glProgramUniform1ui) X(glProgramUniform1uiv) X(glProgramUniform2f) \
	X(glProgramUniform2fv) X(glProgramUniform2i) X(glProgramUniform2iv) \
	X(glProgramUniform2ui) X(glProgramUniform2uiv) X(glProgramUniform3f) \
	X(glProgramUniform3fv) X(glProgramUniform3i) X(glProgramUniform3iv) \
	X(glProgramUniform3ui) X(glProgramUniform3uiv) X(glProgramUniform4f) \
	X(glProgramUniform4fv) X(glProgramUniform4i) X(glProgramUniform4iv) \
	X(glProgramUniform4ui) X(glProgramUniform4uiv) X(glProgramUniformMatrix2fv) \
	X(glProgramUniformMatrix2x3fv) X(glProgramUniformMatrix2x4fv) \
	X(glProgramUniformMatrix3fv) X(glProgramUniformMatrix3x2fv) \
	X(glProgramUniformMatrix3x4fv) X(glProgramUniformMatrix4fv) \
	X(glProgramUniformMatrix4x2fv) X(glProgramUniformMatrix4x3fv) X(glPushDebugGroup) \
	X(glReadnPixels) X(glSampleMaski) X(glSamplerParameterIiv) X(glSamplerParameterIuiv) \
	X(glTexBuffer) X(glTexBufferRange) X(glTexParameterIiv) X(glTexParameterIuiv) \
	X(glTexStorage2DMultisample) X(glTexStorage3DMultisample) X(glUseProgramStages) \
	X(glValidateProgramPipeline) X(glVertexAttribBinding) X(glVertexAttribFormat) \
	X(glVertexAttribIFormat) X(glVertexBindingDivisor)

enum {
#define X(name) GLIDX_##name,
	NX2_GL_PASSTHROUGH_LIST(X)
#undef X
	GLIDX_COUNT
};

static const char *const gl_pass_names[GLIDX_COUNT] = {
#define X(name) #name,
	NX2_GL_PASSTHROUGH_LIST(X)
#undef X
};

#define NX2_DEF_STUB(name) \
	__asm__( \
		".pushsection .text\n" \
		".balign 4\n" \
		".global " #name "\n" \
		".type " #name ", %function\n" \
		#name ":\n" \
		"	adrp x16, nx2_gl_slot_" #name "\n" \
		"	ldr  x16, [x16, :lo12:nx2_gl_slot_" #name "]\n" \
		"	adrp x17, nx2_gl_hostcall\n" \
		"	ldr  x17, [x17, :lo12:nx2_gl_hostcall]\n" \
		"	br   x17\n" \
		".size " #name ", . - " #name "\n" \
		".popsection\n" \
		".pushsection .data\n" \
		".balign 8\n" \
		".hidden nx2_gl_slot_" #name "\n" \
		"nx2_gl_slot_" #name ":\n" \
		"	.quad 0\n" \
		".popsection\n" \
	); \
	extern void *nx2_gl_slot_##name __attribute__((visibility("hidden")));

NX2_GL_PASSTHROUGH_LIST(NX2_DEF_STUB)

static void **const gl_pass_slot_ptrs[GLIDX_COUNT] = {
#define X(name) &nx2_gl_slot_##name,
	NX2_GL_PASSTHROUGH_LIST(X)
#undef X
};

static size_t gl_dyn_count;
#else
static struct nx2_host_ops host_ops;
#endif /* !NX2_EGL_HOST_TEST */

static nx2_mutex_t gl_lock = NX2_MUTEX_INIT;
static int gl_inited;
static int gl_available;
static int force_emulate_external;

/* Host buffer bridge function pointers (wrapped via nx2_hostcall on AArch64) */
static void *(*h_buf_image)(uint64_t id);
static void *(*h_buf_share_context)(void);
static GLuint (*h_buf_texture)(uint64_t id);
static int (*h_buf_gpu_begin)(uint64_t id, int write);
static int (*h_buf_gpu_end)(uint64_t id, int write);

/* Internal host GL function pointers (wrapped via nx2_hostcall on AArch64) */
static void (*p_glActiveTexture)(GLenum);
static void (*p_glAttachShader)(GLuint, GLuint);
static void (*p_glBindBuffer)(GLenum, GLuint);
static void (*p_glBindFramebuffer)(GLenum, GLuint);
static void (*p_glBindRenderbuffer)(GLenum, GLuint);
static void (*p_glBindTexture)(GLenum, GLuint);
static void (*p_glBlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
static GLenum (*p_glCheckFramebufferStatus)(GLenum);
static GLboolean (*p_glIsTexture)(GLuint);
static void (*p_glClear)(GLbitfield);
static void (*p_glClearBufferfi)(GLenum, GLint, GLfloat, GLint);
static void (*p_glClearBufferfv)(GLenum, GLint, const GLfloat *);
static void (*p_glClearBufferiv)(GLenum, GLint, const GLint *);
static void (*p_glClearBufferuiv)(GLenum, GLint, const GLuint *);
static void (*p_glClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
static void (*p_glClearDepthf)(GLfloat);
static void (*p_glClearStencil)(GLint);
static void (*p_glColorMask)(GLboolean, GLboolean, GLboolean, GLboolean);
static void (*p_glBindImageTexture)(GLuint, GLuint, GLint, GLboolean, GLint, GLenum, GLenum);
static void (*p_glCompressedTexImage2D)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *);
static void (*p_glCompressedTexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLsizei, const void *);
static void (*p_glCopyImageSubData)(GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum, GLint, GLint, GLint, GLint,
				    GLsizei, GLsizei, GLsizei);
static void (*p_glGenerateMipmap)(GLenum);
static void (*p_glGetTexLevelParameterfv)(GLenum, GLint, GLenum, GLfloat *);
static void (*p_glGetTexLevelParameteriv)(GLenum, GLint, GLenum, GLint *);
static void (*p_glTexStorage2D)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
static void (*p_glCopyTexImage2D)(GLenum, GLint, GLenum, GLint, GLint, GLsizei, GLsizei, GLint);
static void (*p_glCopyTexSubImage2D)(GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei);
static GLuint (*p_glCreateProgram)(void);
static void (*p_glDeleteFramebuffers)(GLsizei, const GLuint *);
static void (*p_glDeleteProgram)(GLuint);
static void (*p_glDeleteRenderbuffers)(GLsizei, const GLuint *);
static void (*p_glDeleteShader)(GLuint);
static void (*p_glDeleteTextures)(GLsizei, const GLuint *);
static void (*p_glDepthMask)(GLboolean);
static void (*p_glDetachShader)(GLuint, GLuint);
static void (*p_glDisable)(GLenum);
static void (*p_glDrawArrays)(GLenum, GLint, GLsizei);
static void (*p_glDrawArraysIndirect)(GLenum, const void *);
static void (*p_glDrawArraysInstanced)(GLenum, GLint, GLsizei, GLsizei);
static void (*p_glDrawBuffers)(GLsizei, const GLenum *);
static void (*p_glDrawElements)(GLenum, GLsizei, GLenum, const void *);
static void (*p_glDrawElementsBaseVertex)(GLenum, GLsizei, GLenum, const void *, GLint);
static void (*p_glDrawElementsIndirect)(GLenum, GLenum, const void *);
static void (*p_glDrawElementsInstanced)(GLenum, GLsizei, GLenum, const void *, GLsizei);
static void (*p_glDrawElementsInstancedBaseVertex)(GLenum, GLsizei, GLenum, const void *, GLsizei, GLint);
static void (*p_glDrawRangeElements)(GLenum, GLuint, GLuint, GLsizei, GLenum, const void *);
static void (*p_glDrawRangeElementsBaseVertex)(GLenum, GLuint, GLuint, GLsizei, GLenum, const void *, GLint);
static void (*p_glEGLImageTargetRenderbufferStorageOES)(GLenum, void *);
static void (*p_glEGLImageTargetTexture2DOES)(GLenum, void *);
static void (*p_glEnable)(GLenum);
static void (*p_glFinish)(void);
static void (*p_glFlush)(void);
static void (*p_glFramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
static void (*p_glFramebufferTexture)(GLenum, GLenum, GLuint, GLint);
static void (*p_glFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
static void (*p_glFramebufferTextureLayer)(GLenum, GLenum, GLuint, GLint, GLint);
static void (*p_glGenFramebuffers)(GLsizei, GLuint *);
static void (*p_glGenRenderbuffers)(GLsizei, GLuint *);
static void (*p_glGenTextures)(GLsizei, GLuint *);
static void (*p_glGetActiveUniform)(GLuint, GLuint, GLsizei, GLsizei *, GLint *, GLenum *, GLchar *);
static void (*p_glGetBooleanv)(GLenum, GLboolean *);
static GLenum (*p_glGetError)(void);
static void (*p_glGetFloatv)(GLenum, GLfloat *);
static void (*p_glGetFramebufferAttachmentParameteriv)(GLenum, GLenum, GLenum, GLint *);
static void (*p_glGetIntegerv)(GLenum, GLint *);
static void (*p_glGetShaderSource)(GLuint, GLsizei, GLsizei *, GLchar *);
static void (*p_glGetShaderiv)(GLuint, GLenum, GLint *);
static const GLubyte *(*p_glGetString)(GLenum);
static const GLubyte *(*p_glGetStringi)(GLenum, GLuint);
static void (*p_glGetTexParameterfv)(GLenum, GLenum, GLfloat *);
static void (*p_glGetTexParameteriv)(GLenum, GLenum, GLint *);
static GLint (*p_glGetUniformLocation)(GLuint, const GLchar *);
static void (*p_glInvalidateFramebuffer)(GLenum, GLsizei, const GLenum *);
static void (*p_glInvalidateSubFramebuffer)(GLenum, GLsizei, const GLenum *, GLint, GLint, GLsizei, GLsizei);
static GLboolean (*p_glIsEnabled)(GLenum);
static void (*p_glLinkProgram)(GLuint);
static void (*p_glMultiDrawArraysEXT)(GLenum, const GLint *, const GLsizei *, GLsizei);
static void (*p_glMultiDrawElementsEXT)(GLenum, const GLsizei *, GLenum, const void *const *, GLsizei);
static void (*p_glPixelStorei)(GLenum, GLint);
static void (*p_glReadBuffer)(GLenum);
static void (*p_glReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
static void (*p_glRenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
static void (*p_glRenderbufferStorageMultisample)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
static void (*p_glScissor)(GLint, GLint, GLsizei, GLsizei);
static void (*p_glShaderSource)(GLuint, GLsizei, const GLchar *const *, const GLint *);
static void (*p_glStencilMaskSeparate)(GLenum, GLuint);
static void (*p_glTexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
static void (*p_glTexParameterf)(GLenum, GLenum, GLfloat);
static void (*p_glTexParameterfv)(GLenum, GLenum, const GLfloat *);
static void (*p_glTexParameteri)(GLenum, GLenum, GLint);
static void (*p_glTexParameteriv)(GLenum, GLenum, const GLint *);
static void (*p_glTexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
static void (*p_glUniform1i)(GLint, GLint);
static void (*p_glUniform1iv)(GLint, GLsizei, const GLint *);
static void (*p_glUseProgram)(GLuint);
static void (*p_glViewport)(GLint, GLint, GLsizei, GLsizei);

/* ---- Single pthread_key_t TLS (no PT_TLS / no TLSDESC) ---- */
struct nx2_gl_ctx;
struct nx2_gl_tls {
	struct nx2_gl_ctx *ctx;
	struct nx2_frame_hooks *frame_hooks;
	int pinned;
};

static nx2_once_t gl_tls_once = NX2_ONCE_INIT;
static nx2_tls_key_t gl_tls_key;
static int gl_tls_ready;

static void gl_tls_dtor(void *ptr)
{
	free(ptr);
}

static void gl_tls_init_key(void)
{
	if (nx2_tls_create(&gl_tls_key, gl_tls_dtor) == 0)
		gl_tls_ready = 1;
}

static struct nx2_gl_tls *gl_get_tls(int create)
{
	nx2_once(&gl_tls_once, gl_tls_init_key);
	if (!gl_tls_ready)
		return NULL;
	struct nx2_gl_tls *t = (struct nx2_gl_tls *)nx2_tls_get(gl_tls_key);
	if (!t && create) {
		t = calloc(1, sizeof(*t));
		if (t && nx2_tls_set(gl_tls_key, t) != 0) {
			free(t);
			return NULL;
		}
	}
	return t;
}

static struct nx2_gl_ctx *gl_cur_ctx(void)
{
	struct nx2_gl_tls *t = gl_get_tls(0);
	return t ? t->ctx : NULL;
}

/* ---- Host symbol & wrapper helpers ---- */
#ifdef NX2_EGL_HOST_TEST
void nx2_gles_set_host_ops(const struct nx2_host_ops *ops)
{
	nx2_mutex_lock(&gl_lock);
	if (ops)
		host_ops = *ops;
	else
		memset(&host_ops, 0, sizeof(host_ops));
	gl_inited = 0;
	gl_available = 0;
	nx2_mutex_unlock(&gl_lock);
}
#endif

EXPORT_SYM void nx2_gles_pin_thread(void)
{
#ifndef NX2_EGL_HOST_TEST
	struct nx2_gl_tls *t = gl_get_tls(1);
	if (!t || t->pinned)
		return;
	struct nx2_gpu_info gi;
	memset(&gi, 0, sizeof(gi));
	if (syscall(NX2_SYS_GPU_INFO, &gi) == 0)
		t->pinned = 1;
#endif
}

EXPORT_SYM void *nx2_gles_host_sym(const char *name)
{
	if (!name || !*name)
		return NULL;
#ifdef NX2_EGL_HOST_TEST
	return host_ops.get_sym ? host_ops.get_sym(name) : NULL;
#else
	return (void *)(uintptr_t)syscall(NX2_SYS_GPU_SYM, name);
#endif
}

#ifndef NX2_EGL_HOST_TEST
static void *wrap_host_fn_locked(void *host_fn)
{
	if (!host_fn)
		return NULL;
	for (size_t i = 0; i < gl_dyn_count; i++) {
		if (nx2_gl_dyn_slots[i] == host_fn)
			return (void *)(nx2_gl_dyn_stubs + i * DYN_STUB_SIZE);
	}
	if (gl_dyn_count >= DYN_STUBS)
		return NULL;
	size_t idx = gl_dyn_count++;
	nx2_gl_dyn_slots[idx] = host_fn;
	return (void *)(nx2_gl_dyn_stubs + idx * DYN_STUB_SIZE);
}
#endif

EXPORT_SYM void *nx2_gles_wrap_host_fn(void *host_fn)
{
	if (!host_fn)
		return NULL;
#ifdef NX2_EGL_HOST_TEST
	return host_fn;
#else
	nx2_mutex_lock(&gl_lock);
	void *r = wrap_host_fn_locked(host_fn);
	nx2_mutex_unlock(&gl_lock);
	return r;
#endif
}

static void *resolve_host_locked(const char *name)
{
	void *hf = nx2_gles_host_sym(name);
	if (!hf)
		return NULL;
#ifdef NX2_EGL_HOST_TEST
	return hf;
#else
	return wrap_host_fn_locked(hf);
#endif
}

static void load_internal_gl_locked(void)
{
#define LOAD(fn) p_##fn = resolve_host_locked(#fn)
	LOAD(glActiveTexture);
	LOAD(glAttachShader);
	LOAD(glBindBuffer);
	LOAD(glBindFramebuffer);
	LOAD(glBindRenderbuffer);
	LOAD(glBindTexture);
	LOAD(glBlitFramebuffer);
	LOAD(glCheckFramebufferStatus);
	LOAD(glClear);
	LOAD(glClearBufferfi);
	LOAD(glClearBufferfv);
	LOAD(glClearBufferiv);
	LOAD(glClearBufferuiv);
	LOAD(glClearColor);
	LOAD(glClearDepthf);
	LOAD(glClearStencil);
	LOAD(glColorMask);
	LOAD(glBindImageTexture);
	LOAD(glCompressedTexImage2D);
	LOAD(glCompressedTexSubImage2D);
	LOAD(glCopyImageSubData);
	LOAD(glGenerateMipmap);
	LOAD(glGetTexLevelParameterfv);
	LOAD(glGetTexLevelParameteriv);
	LOAD(glTexStorage2D);
	LOAD(glCopyTexImage2D);
	LOAD(glCopyTexSubImage2D);
	LOAD(glCreateProgram);
	LOAD(glDeleteFramebuffers);
	LOAD(glDeleteProgram);
	LOAD(glDeleteRenderbuffers);
	LOAD(glDeleteShader);
	LOAD(glDeleteTextures);
	LOAD(glDepthMask);
	LOAD(glDetachShader);
	LOAD(glDisable);
	LOAD(glDrawArrays);
	LOAD(glDrawArraysIndirect);
	LOAD(glDrawArraysInstanced);
	LOAD(glDrawBuffers);
	LOAD(glDrawElements);
	LOAD(glDrawElementsBaseVertex);
	LOAD(glDrawElementsIndirect);
	LOAD(glDrawElementsInstanced);
	LOAD(glDrawElementsInstancedBaseVertex);
	LOAD(glDrawRangeElements);
	LOAD(glDrawRangeElementsBaseVertex);
	LOAD(glEGLImageTargetRenderbufferStorageOES);
	LOAD(glEGLImageTargetTexture2DOES);
	LOAD(glEnable);
	LOAD(glFinish);
	LOAD(glFlush);
	LOAD(glFramebufferRenderbuffer);
	LOAD(glFramebufferTexture);
	LOAD(glFramebufferTexture2D);
	LOAD(glFramebufferTextureLayer);
	LOAD(glGenFramebuffers);
	LOAD(glGenRenderbuffers);
	LOAD(glGenTextures);
	LOAD(glGetActiveUniform);
	LOAD(glGetBooleanv);
	LOAD(glGetError);
	LOAD(glGetFloatv);
	LOAD(glGetFramebufferAttachmentParameteriv);
	LOAD(glGetIntegerv);
	LOAD(glGetShaderSource);
	LOAD(glGetShaderiv);
	LOAD(glGetString);
	LOAD(glGetStringi);
	LOAD(glGetTexParameterfv);
	LOAD(glGetTexParameteriv);
	LOAD(glGetUniformLocation);
	LOAD(glInvalidateFramebuffer);
	LOAD(glInvalidateSubFramebuffer);
	LOAD(glIsEnabled);
	LOAD(glIsTexture);
	LOAD(glLinkProgram);
	LOAD(glMultiDrawArraysEXT);
	LOAD(glMultiDrawElementsEXT);
	LOAD(glPixelStorei);
	LOAD(glReadBuffer);
	LOAD(glReadPixels);
	LOAD(glRenderbufferStorage);
	LOAD(glRenderbufferStorageMultisample);
	LOAD(glScissor);
	LOAD(glShaderSource);
	LOAD(glStencilMaskSeparate);
	LOAD(glTexImage2D);
	LOAD(glTexParameterf);
	LOAD(glTexParameterfv);
	LOAD(glTexParameteri);
	LOAD(glTexParameteriv);
	LOAD(glTexSubImage2D);
	LOAD(glUniform1i);
	LOAD(glUniform1iv);
	LOAD(glUseProgram);
	LOAD(glViewport);
#undef LOAD

#ifndef NX2_EGL_HOST_TEST
	h_buf_image = resolve_host_locked("nx2h_buf_image");
	if (!h_buf_image)
		h_buf_image = resolve_host_locked("nx2gpu_buf_image");
	h_buf_share_context = resolve_host_locked("nx2h_buf_share_context");
	h_buf_texture = resolve_host_locked("nx2h_buf_texture");
	h_buf_gpu_begin = resolve_host_locked("nx2h_buf_gpu_begin");
	if (!h_buf_gpu_begin)
		h_buf_gpu_begin = resolve_host_locked("nx2gpu_buf_gpu_begin");
	h_buf_gpu_end = resolve_host_locked("nx2h_buf_gpu_end");
	if (!h_buf_gpu_end)
		h_buf_gpu_end = resolve_host_locked("nx2gpu_buf_gpu_end");
#else
	h_buf_image = host_ops.buf_image;
	h_buf_share_context = host_ops.buf_share_context;
	h_buf_texture = host_ops.buf_texture;
	h_buf_gpu_begin = host_ops.buf_gpu_begin;
	h_buf_gpu_end = host_ops.buf_gpu_end;
#endif
}

EXPORT_SYM int nx2_gles_bridge_init(void)
{
	nx2_mutex_lock(&gl_lock);
	if (gl_inited) {
		int ok = gl_available;
		nx2_mutex_unlock(&gl_lock);
		return ok ? 0 : -1;
	}
	gl_inited = 1;
#ifndef NX2_EGL_HOST_TEST
	struct nx2_gpu_info gi;
	memset(&gi, 0, sizeof(gi));
	if (syscall(NX2_SYS_GPU_INFO, &gi) != 0 || !(gi.flags & NX2_GPU_FLAG_EGL_GLES) || !gi.hostcall_entry) {
		nx2_mutex_unlock(&gl_lock);
		return -1;
	}
	nx2_gl_hostcall = (void *)(uintptr_t)gi.hostcall_entry;
	for (int i = 0; i < GLIDX_COUNT; i++) {
		void *hf = nx2_gles_host_sym(gl_pass_names[i]);
		*gl_pass_slot_ptrs[i] = hf ? hf : (void *)nx2_gl_noop_host;
	}
#endif
	load_internal_gl_locked();
	gl_available = (p_glGetString != NULL && p_glGetIntegerv != NULL &&
			p_glBindFramebuffer != NULL && p_glFinish != NULL && p_glGetError != NULL);
	nx2_mutex_unlock(&gl_lock);
	return gl_available ? 0 : -1;
}

#ifndef NX2_EGL_HOST_TEST
__attribute__((constructor))
static void nx2_gles_ctor(void)
{
	(void)nx2_gles_bridge_init();
}
#endif

EXPORT_SYM void *nx2_gles_buf_image(uint64_t id)
{
	return h_buf_image ? h_buf_image(id) : NULL;
}

/* A host without EGLImage: all contexts belong to the group of its own one, and
 * where the program names a texture made from an image, the driver names the
 * buffer's texture instead (host_tex). Set by the first context of the process. */
static void *share_root;

EXPORT_SYM void *nx2_gles_share_root(void)
{
	void *r = __atomic_load_n(&share_root, __ATOMIC_ACQUIRE);
	if (!r && h_buf_share_context && h_buf_texture) {
		r = h_buf_share_context();
		__atomic_store_n(&share_root, r, __ATOMIC_RELEASE);
	}
	return r;
}

static size_t put_number(char *at, long long v)
{
	char d[24];
	size_t n = 0, m = 0;
	unsigned long long u = v < 0 ? 0ULL - (unsigned long long)v : (unsigned long long)v;
	do {
		d[n++] = (char)('0' + u % 10);
		u /= 10;
	} while (u);
	if (v < 0)
		at[m++] = '-';
	while (n)
		at[m++] = d[--n];
	return m;
}

EXPORT_SYM void nx2_gles_complain(const char *what, long long number, long code)
{
	static int lines;
	char b[240] = "nx2-gl: ";
	size_t n = 8, k = strlen(what);
	if (__atomic_fetch_add(&lines, 1, __ATOMIC_RELAXED) >= 40)
		return;
	k = k < 140 ? k : 140;
	memcpy(b + n, what, k);
	n += k;
	b[n++] = ' ';
	n += put_number(b + n, number);
	memcpy(b + n, ", code ", 7);
	n += 7;
	n += put_number(b + n, code);
	b[n++] = '\n';
	(void)syscall(64 /* write */, 2, b, n);
}

static int shares(void)
{
	return __atomic_load_n(&share_root, __ATOMIC_ACQUIRE) != NULL;
}

EXPORT_SYM int nx2_gles_buf_gpu_begin(uint64_t id, int write)
{
	return h_buf_gpu_begin ? h_buf_gpu_begin(id, write) : -NX2_EINVAL;
}

EXPORT_SYM int nx2_gles_buf_gpu_end(uint64_t id, int write)
{
	return h_buf_gpu_end ? h_buf_gpu_end(id, write) : -NX2_EINVAL;
}

EXPORT_SYM int nx2_gles_buf_info_fd(int fd, struct nx2p_gfx_buffer *out)
{
	if (fd < 0 || !out)
		return -NX2_EINVAL;
#ifdef NX2_EGL_HOST_TEST
	if (host_ops.buf_info_fd)
		return host_ops.buf_info_fd(fd, out);
#endif
	memset(out, 0, sizeof(*out));
	return ioctl(fd, NX2P_BUF_INFO, out) == 0 ? 0 : -1;
}

EXPORT_SYM int nx2_gles_buf_dup_fd(int fd)
{
	if (fd < 0)
		return -1;
#ifdef NX2_EGL_HOST_TEST
	if (host_ops.buf_dup_fd)
		return host_ops.buf_dup_fd(fd);
#endif
	return dup(fd);
}

EXPORT_SYM void nx2_gles_buf_close_fd(int fd)
{
	if (fd < 0)
		return;
#ifdef NX2_EGL_HOST_TEST
	if (host_ops.buf_close_fd) {
		host_ops.buf_close_fd(fd);
		return;
	}
#endif
	close(fd);
}

/* ---- Context, Share-Group, Gralloc Image Sibling, and Shader/Program State ---- */
struct nx2_gl_img_obj {
	struct nx2_gl_img_obj *next;
	GLuint id;
	int is_rb;
	GLuint host;	/* shares(): the buffer's texture that stands in for id */
	struct nx2_egl_image *image;
};

struct nx2_gl_garbage {
	struct nx2_gl_garbage *next;
	GLuint fbo;
	GLuint resolve_fbo;
	GLuint dst_fbo;
	GLuint color_rb;
	GLuint ds_rb;
	GLuint depth_rb;
	GLuint stencil_rb;
	GLuint resolve_tex;
	GLuint dst_tex;
};

struct nx2_gl_shader_rec {
	struct nx2_gl_shader_rec *next;
	GLuint id;
	int deleted;	/* by the program, but still attached somewhere */
	char *orig_src;
	size_t orig_len;
	char **ext_uniforms;
	size_t ext_uniform_count;
};

struct nx2_gl_ext_unif {
	char *name;
	GLint loc;
	GLint unit;
};

struct nx2_gl_prog_rec {
	struct nx2_gl_prog_rec *next;
	GLuint id;
	int deleted;	/* by the program, but still in use */
	GLuint *attached;
	size_t attached_count;
	struct nx2_gl_ext_unif *unifs;
	size_t unif_count;
};

struct nx2_gl_group {
	uint64_t serial;
	unsigned contexts;
	struct nx2_gl_img_obj *img_objs;
	struct nx2_gl_garbage *shared_garbage;
	struct nx2_gl_shader_rec *shaders;
	struct nx2_gl_prog_rec *programs;
};

struct nx2_tex_unit {
	GLuint tex_2d;
	GLuint tex_ext;
	int last_was_ext;
};

struct nx2_gl_ctx {
	struct nx2_gl_ctx *next;
	struct nx2_gl_group *group;
	void *handle;
	uint64_t serial;
	unsigned users;
	int destroyed;
	int initialized;
	int es_major;
	int es3;
	int ever_had_surface;
	int dst_fbo_ok;
	int host_has_ext_oes;
	int host_has_ext_essl3;
	int host_has_srgb_ctrl;
	GLuint draw_default_fbo;
	GLuint read_default_fbo;
	uint32_t default_w;
	uint32_t default_h;
	uint64_t active_write_buf_id;
	GLenum pending_error;
	unsigned active_unit;
	struct nx2_tex_unit units[NX2_MAX_TEX_UNITS];
	GLuint cur_program;
	struct nx2_gl_garbage *fbo_garbage;
	char **ext_list;
	size_t ext_count;
	char *ext_str;
	uint8_t *scratch;
	size_t scratch_cap;
};

static nx2_mutex_t state_lock = NX2_MUTEX_INIT;
static struct nx2_gl_ctx *gl_contexts;
static struct nx2_egl_image *gl_images;
static uint64_t gl_serial_gen;

static void image_unref_locked(struct nx2_egl_image *img)
{
	if (!img || --img->refs > 0)
		return;
	if (img->kind == NX2_IMG_KIND_GRALLOC) {
		if (img->dup_fd >= 0) {
			nx2_gles_buf_close_fd(img->dup_fd);
			img->dup_fd = -1;
		}
		if (img->nbuf && img->nbuf->common.decRef)
			img->nbuf->common.decRef(&img->nbuf->common);
	} else if (img->kind == NX2_IMG_KIND_HOST && img->host_destroy && img->host_image) {
		(void)img->host_destroy(img->host_dpy, img->host_image);
	}
	img->magic = 0;
	free(img);
}

EXPORT_SYM void nx2_gles_image_publish(struct nx2_egl_image *img)
{
	if (!img)
		return;
	nx2_mutex_lock(&state_lock);
	img->refs = 1;
	img->next = gl_images;
	gl_images = img;
	nx2_mutex_unlock(&state_lock);
}

EXPORT_SYM int nx2_gles_image_destroy(void *img_ptr)
{
	nx2_mutex_lock(&state_lock);
	struct nx2_egl_image **it = &gl_images;
	while (*it && *it != img_ptr)
		it = &(*it)->next;
	struct nx2_egl_image *img = *it;
	if (img) {
		*it = img->next;
		img->next = NULL;
		image_unref_locked(img);
	}
	nx2_mutex_unlock(&state_lock);
	return img ? 0 : -1;
}

static struct nx2_gl_ctx *find_ctx_locked(void *handle)
{
	for (struct nx2_gl_ctx *c = gl_contexts; c; c = c->next) {
		if (!c->destroyed && c->handle == handle)
			return c;
	}
	return NULL;
}

static void free_shader_rec(struct nx2_gl_shader_rec *r)
{
	if (!r)
		return;
	free(r->orig_src);
	for (size_t i = 0; i < r->ext_uniform_count; i++)
		free(r->ext_uniforms[i]);
	free(r->ext_uniforms);
	free(r);
}

static void free_prog_unifs(struct nx2_gl_prog_rec *p)
{
	for (size_t i = 0; i < p->unif_count; i++)
		free(p->unifs[i].name);
	free(p->unifs);
	p->unifs = NULL;
	p->unif_count = 0;
}

static void free_prog_rec(struct nx2_gl_prog_rec *p)
{
	if (!p)
		return;
	free(p->attached);
	free_prog_unifs(p);
	free(p);
}

static void free_garbage_list(struct nx2_gl_garbage **list)
{
	while (*list) {
		struct nx2_gl_garbage *g = *list;
		*list = g->next;
		free(g);
	}
}

static void collect_ctx_locked(struct nx2_gl_ctx *c)
{
	if (!c || !c->destroyed || c->users > 0)
		return;
	struct nx2_gl_ctx **it = &gl_contexts;
	while (*it && *it != c)
		it = &(*it)->next;
	if (*it == c)
		*it = c->next;
	free_garbage_list(&c->fbo_garbage);
	if (--c->group->contexts == 0) {
		while (c->group->img_objs) {
			struct nx2_gl_img_obj *o = c->group->img_objs;
			c->group->img_objs = o->next;
			image_unref_locked(o->image);
			free(o);
		}
		while (c->group->shaders) {
			struct nx2_gl_shader_rec *s = c->group->shaders;
			c->group->shaders = s->next;
			free_shader_rec(s);
		}
		while (c->group->programs) {
			struct nx2_gl_prog_rec *p = c->group->programs;
			c->group->programs = p->next;
			free_prog_rec(p);
		}
		free_garbage_list(&c->group->shared_garbage);
		free(c->group);
	}
	for (size_t i = 0; i < c->ext_count; i++)
		free(c->ext_list[i]);
	free(c->ext_list);
	free(c->ext_str);
	free(c->scratch);
	free(c);
}

EXPORT_SYM int nx2_gles_register_context(void *host_ctx, void *share_ctx, int es_major)
{
	struct nx2_gl_ctx *c = calloc(1, sizeof(*c));
	if (!c)
		return -1;
	nx2_mutex_lock(&state_lock);
	struct nx2_gl_ctx *parent = share_ctx ? find_ctx_locked(share_ctx) : NULL;
	if (share_ctx && !parent) {
		nx2_mutex_unlock(&state_lock);
		free(c);
		return -1;
	}
	c->group = parent ? parent->group : calloc(1, sizeof(*c->group));
	if (!c->group || c->group->contexts == UINT_MAX) {
		nx2_mutex_unlock(&state_lock);
		free(c);
		return -1;
	}
	if (!c->group->serial)
		c->group->serial = ++gl_serial_gen;
	c->serial = ++gl_serial_gen;
	c->group->contexts++;
	c->handle = host_ctx;
	c->es_major = es_major > 0 ? es_major : 2;
	c->next = gl_contexts;
	gl_contexts = c;
	nx2_mutex_unlock(&state_lock);
	return 0;
}

EXPORT_SYM void nx2_gles_destroy_context(void *host_ctx)
{
	nx2_mutex_lock(&state_lock);
	struct nx2_gl_ctx *c = find_ctx_locked(host_ctx);
	if (c) {
		c->destroyed = 1;
		collect_ctx_locked(c);
	}
	nx2_mutex_unlock(&state_lock);
}

/* Build deduplicated extension table so glGetString(GL_EXTENSIONS), GL_NUM_EXTENSIONS
 * and glGetStringi(GL_EXTENSIONS, i) always agree and never claim unsupported features. */
static int ext_list_has(char *const *list, size_t n, const char *name, size_t len)
{
	for (size_t i = 0; i < n; i++) {
		if (strlen(list[i]) == len && memcmp(list[i], name, len) == 0)
			return 1;
	}
	return 0;
}

static int ext_list_add(struct nx2_gl_ctx *c, const char *name, size_t len)
{
	if (!len)
		return 0;
	/* Never claim protected textures (no DRM/TrustZone in NX2Phone). */
	if (len == 25 && memcmp(name, "GL_EXT_protected_textures", 25) == 0)
		return 0;
	if (ext_list_has(c->ext_list, c->ext_count, name, len))
		return 0;
	char **arr = realloc(c->ext_list, (c->ext_count + 1) * sizeof(*arr));
	if (!arr)
		return -1;
	c->ext_list = arr;
	char *copy = malloc(len + 1);
	if (!copy)
		return -1;
	memcpy(copy, name, len);
	copy[len] = '\0';
	c->ext_list[c->ext_count++] = copy;
	return 0;
}

static void init_ctx_extensions(struct nx2_gl_ctx *c)
{
	const char *ver = p_glGetString ? (const char *)p_glGetString(GL_VERSION) : NULL;
	c->es3 = (c->es_major >= 3) || (ver && strncmp(ver, "OpenGL ES 3.", 12) == 0);

	if (c->es3 && p_glGetStringi && p_glGetIntegerv) {
		GLint n = 0;
		p_glGetIntegerv(GL_NUM_EXTENSIONS, &n);
		for (GLint i = 0; i < n; i++) {
			const char *e = (const char *)p_glGetStringi(GL_EXTENSIONS, (GLuint)i);
			if (!e || !*e)
				continue;
			size_t el = strlen(e);
			if (!strcmp(e, "GL_OES_EGL_image_external"))
				c->host_has_ext_oes = 1;
			else if (!strcmp(e, "GL_OES_EGL_image_external_essl3"))
				c->host_has_ext_essl3 = 1;
			else if (!strcmp(e, "GL_EXT_sRGB_write_control"))
				c->host_has_srgb_ctrl = 1;
			(void)ext_list_add(c, e, el);
		}
	} else if (p_glGetString) {
		const char *exts = (const char *)p_glGetString(GL_EXTENSIONS);
		while (exts && *exts) {
			while (*exts == ' ')
				exts++;
			const char *s = exts;
			while (*exts && *exts != ' ')
				exts++;
			size_t el = (size_t)(exts - s);
			if (!el)
				break;
			if (el == 25 && memcmp(s, "GL_OES_EGL_image_external", 25) == 0)
				c->host_has_ext_oes = 1;
			else if (el == 31 && memcmp(s, "GL_OES_EGL_image_external_essl3", 31) == 0)
				c->host_has_ext_essl3 = 1;
			else if (el == 25 && memcmp(s, "GL_EXT_sRGB_write_control", 25) == 0)
				c->host_has_srgb_ctrl = 1;
			(void)ext_list_add(c, s, el);
		}
	}

	/* Extensions implemented directly by this driver regardless of host support. */
	static const char *const added_es2[] = {
		"GL_OES_EGL_image",
		"GL_OES_EGL_image_external",
		"GL_EXT_discard_framebuffer",
	};
	for (size_t i = 0; i < sizeof(added_es2) / sizeof(added_es2[0]); i++)
		(void)ext_list_add(c, added_es2[i], strlen(added_es2[i]));
	if (c->es3) {
		const char *essl3 = "GL_OES_EGL_image_external_essl3";
		(void)ext_list_add(c, essl3, strlen(essl3));
	}

	size_t total = 1;
	for (size_t i = 0; i < c->ext_count; i++)
		total += strlen(c->ext_list[i]) + 1;
	c->ext_str = malloc(total);
	if (c->ext_str) {
		size_t pos = 0;
		for (size_t i = 0; i < c->ext_count; i++) {
			size_t n = strlen(c->ext_list[i]);
			if (i > 0)
				c->ext_str[pos++] = ' ';
			memcpy(c->ext_str + pos, c->ext_list[i], n);
			pos += n;
		}
		c->ext_str[pos] = '\0';
	}
}

static void delete_garbage_fbo_objs(struct nx2_gl_garbage *g)
{
	if (!p_glDeleteFramebuffers)
		return;
	if (g->fbo)
		p_glDeleteFramebuffers(1, &g->fbo);
	if (g->resolve_fbo)
		p_glDeleteFramebuffers(1, &g->resolve_fbo);
	if (g->dst_fbo)
		p_glDeleteFramebuffers(1, &g->dst_fbo);
}

static void delete_garbage_shared_objs(struct nx2_gl_garbage *g)
{
	if (p_glDeleteRenderbuffers) {
		if (g->color_rb)
			p_glDeleteRenderbuffers(1, &g->color_rb);
		if (g->ds_rb)
			p_glDeleteRenderbuffers(1, &g->ds_rb);
		if (g->depth_rb)
			p_glDeleteRenderbuffers(1, &g->depth_rb);
		if (g->stencil_rb)
			p_glDeleteRenderbuffers(1, &g->stencil_rb);
	}
	if (p_glDeleteTextures) {
		if (g->resolve_tex)
			p_glDeleteTextures(1, &g->resolve_tex);
		if (g->dst_tex)
			p_glDeleteTextures(1, &g->dst_tex);
	}
}

EXPORT_SYM void nx2_gles_make_current(void *host_ctx)
{
	struct nx2_gl_tls *tls = gl_get_tls(host_ctx != NULL);
	struct nx2_gl_garbage *fbos = NULL, *shared = NULL;

	nx2_mutex_lock(&state_lock);
	if (tls && tls->ctx) {
		tls->ctx->users--;
		collect_ctx_locked(tls->ctx);
		tls->ctx = NULL;
	}
	struct nx2_gl_ctx *c = host_ctx ? find_ctx_locked(host_ctx) : NULL;
	if (c && tls) {
		c->users++;
		tls->ctx = c;
		fbos = c->fbo_garbage;
		shared = c->group->shared_garbage;
		c->fbo_garbage = NULL;
		c->group->shared_garbage = NULL;
	}
	nx2_mutex_unlock(&state_lock);

	if (c && !c->initialized) {
		c->initialized = 1;
		init_ctx_extensions(c);
	}
	for (struct nx2_gl_garbage *g = fbos; g; g = g->next)
		delete_garbage_fbo_objs(g);
	for (struct nx2_gl_garbage *g = shared; g; g = g->next)
		delete_garbage_shared_objs(g);
	free_garbage_list(&fbos);
	free_garbage_list(&shared);
}

EXPORT_SYM struct nx2_gl_owner nx2_gles_current_owner(void)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (!c)
		return (struct nx2_gl_owner){ 0, 0 };
	return (struct nx2_gl_owner){ c->serial, c->group->serial };
}

/* ---- Error and binding helpers ---- */
static void save_error(struct nx2_gl_ctx *c, GLenum err)
{
	if (c && err != GL_NO_ERROR && !c->pending_error)
		c->pending_error = err;
}

static GLuint gl_binding(GLenum pname)
{
	GLint v = 0;
	if (p_glGetIntegerv)
		p_glGetIntegerv(pname, &v);
	return (GLuint)v;
}

static int use_emulated_external(const struct nx2_gl_ctx *c)
{
	if (!c)
		return 0;
	if (shares() || __atomic_load_n(&force_emulate_external, __ATOMIC_RELAXED))
		return 1;
	if (!c->host_has_ext_oes)
		return 1;
	if (c->es3 && !c->host_has_ext_essl3)
		return 1;
	return 0;
}

EXPORT_SYM void nx2_gles_set_force_emulate_external(int on)
{
	__atomic_store_n(&force_emulate_external, on ? 1 : 0, __ATOMIC_RELAXED);
}

EXPORT_SYM int nx2_gles_get_force_emulate_external(void)
{
	return __atomic_load_n(&force_emulate_external, __ATOMIC_RELAXED);
}

/* ---- Internal GL state save/restore for FBO creation, resize and swap blit ---- */
struct nx2_saved_gl {
	GLuint draw_fb;
	GLuint read_fb;
	GLuint tex_2d;
	GLuint rb;
	GLuint active_tex;
	GLboolean scissor_on;
	GLboolean srgb_on;
	int have_srgb;
	int have_rb;
};

static void internal_gl_begin(struct nx2_gl_ctx *c, struct nx2_saved_gl *s, int save_rb)
{
	memset(s, 0, sizeof(*s));
	if (p_glGetError)
		save_error(c, p_glGetError());
	s->draw_fb = gl_binding(GL_DRAW_FRAMEBUFFER_BINDING);
	if (c->es3)
		s->read_fb = gl_binding(GL_READ_FRAMEBUFFER_BINDING);
	else
		s->read_fb = s->draw_fb;
	s->active_tex = gl_binding(GL_ACTIVE_TEXTURE);
	s->tex_2d = gl_binding(GL_TEXTURE_BINDING_2D);
	if (save_rb) {
		s->have_rb = 1;
		s->rb = gl_binding(GL_RENDERBUFFER_BINDING);
	}
	s->scissor_on = p_glIsEnabled ? p_glIsEnabled(GL_SCISSOR_TEST) : GL_FALSE;
	if (c->host_has_srgb_ctrl && p_glIsEnabled) {
		s->have_srgb = 1;
		s->srgb_on = p_glIsEnabled(GL_FRAMEBUFFER_SRGB_EXT);
		if (s->srgb_on && p_glDisable)
			p_glDisable(GL_FRAMEBUFFER_SRGB_EXT);
	}
	if (s->scissor_on && p_glDisable)
		p_glDisable(GL_SCISSOR_TEST);
}

static void internal_gl_end(struct nx2_gl_ctx *c, const struct nx2_saved_gl *s)
{
	if (p_glActiveTexture && s->active_tex)
		p_glActiveTexture(s->active_tex);
	if (p_glBindTexture)
		p_glBindTexture(GL_TEXTURE_2D, s->tex_2d);
	if (s->have_rb && p_glBindRenderbuffer)
		p_glBindRenderbuffer(GL_RENDERBUFFER, s->rb);
	if (c->es3) {
		if (p_glBindFramebuffer) {
			p_glBindFramebuffer(GL_READ_FRAMEBUFFER, s->read_fb);
			p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s->draw_fb);
		}
	} else if (p_glBindFramebuffer) {
		p_glBindFramebuffer(GL_FRAMEBUFFER, s->draw_fb);
	}
	if (s->scissor_on && p_glEnable)
		p_glEnable(GL_SCISSOR_TEST);
	if (s->have_srgb && s->srgb_on && p_glEnable)
		p_glEnable(GL_FRAMEBUFFER_SRGB_EXT);
	/* Consume any internal GL error so app error state stays pristine. */
	if (p_glGetError)
		(void)p_glGetError();
}

static GLenum pick_color_format(const struct nx2_fb_cfg *cfg, int es3)
{
	if (!es3)
		return GL_RGBA8;
	if (cfg->red_bits == 5 && cfg->green_bits == 6 && cfg->blue_bits == 5)
		return GL_RGB565;
	if (cfg->red_bits == 10 && cfg->green_bits == 10 && cfg->blue_bits == 10)
		return GL_RGB10_A2;
	if (cfg->red_bits == 8 && cfg->green_bits == 0 && cfg->blue_bits == 0 && cfg->alpha_bits == 0)
		return GL_R8;
	return GL_RGBA8;
}

static int alloc_rb_storage(GLuint rb, GLenum fmt, uint32_t w, uint32_t h, uint32_t samples, int es3)
{
	p_glBindRenderbuffer(GL_RENDERBUFFER, rb);
	if (p_glGetError)
		(void)p_glGetError();
	if (samples > 1 && es3 && p_glRenderbufferStorageMultisample)
		p_glRenderbufferStorageMultisample(GL_RENDERBUFFER, (GLsizei)samples, fmt, (GLsizei)w, (GLsizei)h);
	else
		p_glRenderbufferStorage(GL_RENDERBUFFER, fmt, (GLsizei)w, (GLsizei)h);
	return (p_glGetError && p_glGetError() != GL_NO_ERROR) ? -1 : 0;
}

static void clear_surface_fbo_locked(struct nx2_gl_ctx *c, const struct nx2_surface_fb *fb)
{
	if (!p_glClear || !p_glClearColor || !p_glColorMask || !p_glGetBooleanv || !p_glGetFloatv)
		return;
	GLboolean cmask[4] = { 1, 1, 1, 1 };
	GLboolean dmask = 1;
	GLint smask_f = 0xff, smask_b = 0xff, sclear = 0;
	GLfloat cclear[4] = { 0 };
	GLfloat dclear = 1.0f;

	p_glGetBooleanv(GL_COLOR_WRITEMASK, cmask);
	p_glGetFloatv(GL_COLOR_CLEAR_VALUE, cclear);
	p_glGetBooleanv(GL_DEPTH_WRITEMASK, &dmask);
	p_glGetFloatv(GL_DEPTH_CLEAR_VALUE, &dclear);
	p_glGetIntegerv(GL_STENCIL_WRITEMASK, &smask_f);
	p_glGetIntegerv(GL_STENCIL_BACK_WRITEMASK, &smask_b);
	p_glGetIntegerv(GL_STENCIL_CLEAR_VALUE, &sclear);

	GLenum target = c->es3 ? GL_DRAW_FRAMEBUFFER : GL_FRAMEBUFFER;
	p_glBindFramebuffer(target, fb->fbo);
	p_glColorMask(1, 1, 1, 1);
	p_glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	GLbitfield bits = GL_COLOR_BUFFER_BIT;
	if (fb->ds_rb || fb->depth_rb) {
		if (p_glDepthMask)
			p_glDepthMask(1);
		if (p_glClearDepthf)
			p_glClearDepthf(1.0f);
		bits |= GL_DEPTH_BUFFER_BIT;
	}
	if (fb->ds_rb || fb->stencil_rb) {
		if (p_glStencilMaskSeparate)
			p_glStencilMaskSeparate(GL_FRONT_AND_BACK, 0xFFFFFFFFu);
		if (p_glClearStencil)
			p_glClearStencil(0);
		bits |= GL_STENCIL_BUFFER_BIT;
	}
	p_glClear(bits);

	p_glClearColor(cclear[0], cclear[1], cclear[2], cclear[3]);
	p_glColorMask(cmask[0], cmask[1], cmask[2], cmask[3]);
	if (p_glDepthMask)
		p_glDepthMask(dmask);
	if (p_glClearDepthf)
		p_glClearDepthf(dclear);
	if (p_glStencilMaskSeparate) {
		p_glStencilMaskSeparate(GL_FRONT, (GLuint)smask_f);
		p_glStencilMaskSeparate(GL_BACK, (GLuint)smask_b);
	}
	if (p_glClearStencil)
		p_glClearStencil(sclear);
}

static void destroy_surface_fb_now(const struct nx2_surface_fb *fb)
{
	struct nx2_gl_garbage g = {
		.fbo = fb->fbo,
		.resolve_fbo = fb->resolve_fbo,
		.dst_fbo = fb->dst_fbo,
		.color_rb = fb->color_rb,
		.ds_rb = fb->ds_rb,
		.depth_rb = fb->depth_rb,
		.stencil_rb = fb->stencil_rb,
		.resolve_tex = fb->resolve_tex,
		.dst_tex = fb->dst_tex,
	};
	delete_garbage_fbo_objs(&g);
	delete_garbage_shared_objs(&g);
}

EXPORT_SYM int nx2_gles_create_surface_fbo(uint32_t w, uint32_t h, const struct nx2_fb_cfg *cfg,
					   struct nx2_surface_fb *out)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (!c || !cfg || !out || !p_glGenFramebuffers || !p_glGenRenderbuffers || !p_glGenTextures ||
	    !p_glBindFramebuffer || !p_glBindRenderbuffer || !p_glRenderbufferStorage ||
	    !p_glFramebufferRenderbuffer || !p_glFramebufferTexture2D)
		return -1;
	if (!w) w = 1;
	if (!h) h = 1;
	if ((uint64_t)w * h > (uint64_t)INT_MAX / 4)
		return -1;

	memset(out, 0, sizeof(*out));
	out->cfg = *cfg;
	out->width = w;
	out->height = h;
	if (!c->es3 || !p_glRenderbufferStorageMultisample)
		out->cfg.samples = 0;

	struct nx2_saved_gl saved;
	internal_gl_begin(c, &saved, 1);

	p_glGenFramebuffers(1, &out->fbo);
	p_glGenRenderbuffers(1, &out->color_rb);
	if (!out->fbo || !out->color_rb)
		goto fail;

	GLenum color_fmt = pick_color_format(&out->cfg, c->es3);
	if (alloc_rb_storage(out->color_rb, color_fmt, w, h, out->cfg.samples, c->es3) != 0) {
		if (color_fmt != GL_RGBA8 ||
		    alloc_rb_storage(out->color_rb, GL_RGBA8, w, h, out->cfg.samples, c->es3) != 0)
			goto fail;
	}

	p_glBindFramebuffer(GL_FRAMEBUFFER, out->fbo);
	p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, out->color_rb);

	/* Allocate depth and/or stencil renderbuffers matching the chosen EGLConfig. */
	if (out->cfg.depth_bits > 0 && out->cfg.stencil_bits > 0) {
		p_glGenRenderbuffers(1, &out->ds_rb);
		if (!out->ds_rb || alloc_rb_storage(out->ds_rb, GL_DEPTH24_STENCIL8, w, h, out->cfg.samples, c->es3) != 0)
			goto fail;
		if (c->es3) {
			p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
						    GL_RENDERBUFFER, out->ds_rb);
		} else {
			p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, out->ds_rb);
			p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, out->ds_rb);
		}
	} else if (out->cfg.depth_bits > 0) {
		p_glGenRenderbuffers(1, &out->depth_rb);
		GLenum dfmt = (c->es3 && out->cfg.depth_bits > 16) ? GL_DEPTH_COMPONENT24 : GL_DEPTH_COMPONENT16;
		if (!out->depth_rb)
			goto fail;
		if (alloc_rb_storage(out->depth_rb, dfmt, w, h, out->cfg.samples, c->es3) != 0 &&
		    (dfmt == GL_DEPTH_COMPONENT16 ||
		     alloc_rb_storage(out->depth_rb, GL_DEPTH_COMPONENT16, w, h, out->cfg.samples, c->es3) != 0))
			goto fail;
		p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, out->depth_rb);
	} else if (out->cfg.stencil_bits > 0) {
		p_glGenRenderbuffers(1, &out->stencil_rb);
		if (!out->stencil_rb ||
		    alloc_rb_storage(out->stencil_rb, GL_STENCIL_INDEX8, w, h, out->cfg.samples, c->es3) != 0)
			goto fail;
		p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, out->stencil_rb);
	}

	if (p_glCheckFramebufferStatus && p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
		goto fail;

	/* MSAA needs a single-sampled intermediate FBO because GLES 3.0 forbids combining
	 * multisample resolve with vertical inversion in one glBlitFramebuffer call. */
	if (out->cfg.samples > 1) {
		p_glGenFramebuffers(1, &out->resolve_fbo);
		p_glGenTextures(1, &out->resolve_tex);
		if (!out->resolve_fbo || !out->resolve_tex)
			goto fail;
		p_glBindTexture(GL_TEXTURE_2D, out->resolve_tex);
		p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		if (p_glTexParameteri) {
			p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
			p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
			p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		}
		p_glBindFramebuffer(GL_FRAMEBUFFER, out->resolve_fbo);
		p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, out->resolve_tex, 0);
		if (p_glCheckFramebufferStatus && p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
			goto fail;
	}

	/* Destination FBO/texture reused on eglSwapBuffers to target the dequeued Gralloc EGLImage. */
	p_glGenFramebuffers(1, &out->dst_fbo);
	p_glGenTextures(1, &out->dst_tex);
	if (!out->dst_fbo || !out->dst_tex)
		goto fail;
	p_glBindTexture(GL_TEXTURE_2D, out->dst_tex);
	if (p_glTexParameteri) {
		p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}

	clear_surface_fbo_locked(c, out);
	internal_gl_end(c, &saved);
	return 0;

fail:
	destroy_surface_fb_now(out);
	memset(out, 0, sizeof(*out));
	internal_gl_end(c, &saved);
	return -1;
}

EXPORT_SYM int nx2_gles_resize_surface_fbo(struct nx2_surface_fb *fb, uint32_t w, uint32_t h)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (!c || !fb || !fb->fbo || !fb->color_rb)
		return -1;
	if (!w) w = 1;
	if (!h) h = 1;
	if ((uint64_t)w * h > (uint64_t)INT_MAX / 4)
		return -1;

	struct nx2_saved_gl saved;
	internal_gl_begin(c, &saved, 1);

	GLenum color_fmt = pick_color_format(&fb->cfg, c->es3);
	if (alloc_rb_storage(fb->color_rb, color_fmt, w, h, fb->cfg.samples, c->es3) != 0)
		goto fail;
	if (fb->ds_rb && alloc_rb_storage(fb->ds_rb, GL_DEPTH24_STENCIL8, w, h, fb->cfg.samples, c->es3) != 0)
		goto fail;
	if (fb->depth_rb) {
		GLenum dfmt = (c->es3 && fb->cfg.depth_bits > 16) ? GL_DEPTH_COMPONENT24 : GL_DEPTH_COMPONENT16;
		if (alloc_rb_storage(fb->depth_rb, dfmt, w, h, fb->cfg.samples, c->es3) != 0 &&
		    alloc_rb_storage(fb->depth_rb, GL_DEPTH_COMPONENT16, w, h, fb->cfg.samples, c->es3) != 0)
			goto fail;
	}
	if (fb->stencil_rb && alloc_rb_storage(fb->stencil_rb, GL_STENCIL_INDEX8, w, h, fb->cfg.samples, c->es3) != 0)
		goto fail;
	if (fb->resolve_tex) {
		p_glBindTexture(GL_TEXTURE_2D, fb->resolve_tex);
		p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		if (p_glGetError && p_glGetError() != GL_NO_ERROR)
			goto fail;
	}

	p_glBindFramebuffer(GL_FRAMEBUFFER, fb->fbo);
	if (p_glCheckFramebufferStatus && p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
		goto fail;

	fb->width = w;
	fb->height = h;
	clear_surface_fbo_locked(c, fb);
	internal_gl_end(c, &saved);
	return 0;

fail:
	internal_gl_end(c, &saved);
	return -1;
}

EXPORT_SYM void nx2_gles_drop_surface_fbo(struct nx2_gl_owner owner, const struct nx2_surface_fb *fb)
{
	if (!fb || !fb->fbo)
		return;
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (c && c->serial == owner.context) {
		destroy_surface_fb_now(fb);
		return;
	}
	/* Defer deletion until the owning context (for FBO names) or any context
	 * in its share group (for renderbuffer/texture names) becomes current again. */
	struct nx2_gl_garbage *fg = calloc(1, sizeof(*fg));
	struct nx2_gl_garbage *sg = calloc(1, sizeof(*sg));
	if (fg) {
		fg->fbo = fb->fbo;
		fg->resolve_fbo = fb->resolve_fbo;
		fg->dst_fbo = fb->dst_fbo;
	}
	if (sg) {
		sg->color_rb = fb->color_rb;
		sg->ds_rb = fb->ds_rb;
		sg->depth_rb = fb->depth_rb;
		sg->stencil_rb = fb->stencil_rb;
		sg->resolve_tex = fb->resolve_tex;
		sg->dst_tex = fb->dst_tex;
	}
	nx2_mutex_lock(&state_lock);
	for (struct nx2_gl_ctx *it = gl_contexts; it; it = it->next) {
		if (fg && it->serial == owner.context) {
			fg->next = it->fbo_garbage;
			it->fbo_garbage = fg;
			fg = NULL;
		}
		if (sg && it->group->serial == owner.group) {
			sg->next = it->group->shared_garbage;
			it->group->shared_garbage = sg;
			sg = NULL;
		}
	}
	nx2_mutex_unlock(&state_lock);
	free(fg);
	free(sg);
}

EXPORT_SYM void nx2_gles_set_default_fbos(uint32_t draw_fbo, uint32_t read_fbo, uint32_t draw_w, uint32_t draw_h,
					  struct nx2_frame_hooks *hooks)
{
	struct nx2_gl_tls *tls = gl_get_tls(1);
	struct nx2_gl_ctx *c = tls ? tls->ctx : NULL;
	if (tls)
		tls->frame_hooks = hooks;
	if (!c)
		return;

	GLuint old_draw = c->draw_default_fbo;
	GLuint old_read = c->read_default_fbo;
	c->draw_default_fbo = draw_fbo;
	c->read_default_fbo = read_fbo;
	c->default_w = draw_w;
	c->default_h = draw_h;

	if (c->es3) {
		if (gl_binding(GL_DRAW_FRAMEBUFFER_BINDING) == old_draw)
			p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw_fbo);
		if (gl_binding(GL_READ_FRAMEBUFFER_BINDING) == old_read)
			p_glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
	} else {
		if (gl_binding(GL_FRAMEBUFFER_BINDING) == old_draw)
			p_glBindFramebuffer(GL_FRAMEBUFFER, draw_fbo);
	}

	/* Per EGL 1.5 spec 3.7.3: the very first time a context is made current to a
	 * surface, viewport and scissor default to the draw surface's dimensions. */
	if (draw_fbo && !c->ever_had_surface && draw_w && draw_h) {
		c->ever_had_surface = 1;
		if (p_glViewport)
			p_glViewport(0, 0, (GLsizei)draw_w, (GLsizei)draw_h);
		if (p_glScissor)
			p_glScissor(0, 0, (GLsizei)draw_w, (GLsizei)draw_h);
	}
}

/* Present bottom-up default FBO into top-down Gralloc buffer texture via one GPU Y-flip blit. */
EXPORT_SYM int nx2_gles_present_to_buf(const struct nx2_surface_fb *fb, uint64_t buf_id,
				       uint32_t dst_w, uint32_t dst_h)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (!c || !fb || !fb->fbo || !fb->dst_fbo || !fb->dst_tex || !buf_id)
		return -1;
	if ((!shares() && !p_glEGLImageTargetTexture2DOES) || !p_glFramebufferTexture2D)
		return -1;

	int brc = nx2_gles_buf_gpu_begin(buf_id, 1);
	if (brc != 0) {
		nx2_gles_complain("window picture: the host refuses buffer", (long long)buf_id, brc);
		return -1;
	}
	GLuint dst_tex = shares() ? h_buf_texture(buf_id) : fb->dst_tex;
	void *host_img = shares() ? NULL : nx2_gles_buf_image(buf_id);
	if (!dst_tex || (!shares() && !host_img)) {
		nx2_gles_complain("window picture: no texture for buffer", (long long)buf_id, shares());
		(void)nx2_gles_buf_gpu_end(buf_id, 1);
		return -1;
	}

	struct nx2_saved_gl saved;
	internal_gl_begin(c, &saved, 0);

	int rc = -1;
	p_glBindTexture(GL_TEXTURE_2D, dst_tex);
	if (host_img) {
		p_glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, host_img);
		if (p_glGetError && p_glGetError() != GL_NO_ERROR)
			goto out;
	}

	uint32_t bw = fb->width < dst_w ? fb->width : dst_w;
	uint32_t bh = fb->height < dst_h ? fb->height : dst_h;
	if (!bw || !bh)
		goto out;

	if (c->es3 && p_glBlitFramebuffer) {
		p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fb->dst_fbo);
		p_glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst_tex, 0);
		if ((!shares() || !c->dst_fbo_ok) && p_glCheckFramebufferStatus) {
			if (p_glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
				goto detach_out;
			c->dst_fbo_ok = 1;
		}

		const GLenum att0 = GL_COLOR_ATTACHMENT0;
		p_glBindFramebuffer(GL_READ_FRAMEBUFFER, fb->fbo);
		GLuint prev_read_buf = gl_binding(GL_READ_BUFFER);
		if (prev_read_buf != GL_COLOR_ATTACHMENT0 && p_glReadBuffer)
			p_glReadBuffer(GL_COLOR_ATTACHMENT0);

		if (fb->cfg.samples > 1 && fb->resolve_fbo) {
			/* Step 1: resolve MSAA with identical bounds (GLES 3.0 requirement). */
			p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fb->resolve_fbo);
			if (p_glDrawBuffers)
				p_glDrawBuffers(1, &att0);
			p_glBlitFramebuffer(0, 0, (GLint)fb->width, (GLint)fb->height,
					    0, 0, (GLint)fb->width, (GLint)fb->height,
					    GL_COLOR_BUFFER_BIT, GL_NEAREST);
			if (prev_read_buf != GL_COLOR_ATTACHMENT0 && p_glReadBuffer)
				p_glReadBuffer(prev_read_buf);
			/* Step 2: Y-flip resolved texture into top-down Gralloc EGLImage FBO. */
			p_glBindFramebuffer(GL_READ_FRAMEBUFFER, fb->resolve_fbo);
			if (p_glReadBuffer)
				p_glReadBuffer(GL_COLOR_ATTACHMENT0);
			p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fb->dst_fbo);
			if (p_glDrawBuffers)
				p_glDrawBuffers(1, &att0);
			p_glBlitFramebuffer(0, 0, (GLint)bw, (GLint)bh,
					    0, (GLint)bh, (GLint)bw, 0,
					    GL_COLOR_BUFFER_BIT, GL_NEAREST);
		} else {
			/* Single GPU-only Y-flip blit directly from default_fbo into Gralloc texture. */
			if (p_glDrawBuffers)
				p_glDrawBuffers(1, &att0);
			p_glBlitFramebuffer(0, 0, (GLint)bw, (GLint)bh,
					    0, (GLint)bh, (GLint)bw, 0,
					    GL_COLOR_BUFFER_BIT, GL_NEAREST);
			if (prev_read_buf != GL_COLOR_ATTACHMENT0 && p_glReadBuffer)
				p_glReadBuffer(prev_read_buf);
		}
		rc = (p_glGetError && p_glGetError() != GL_NO_ERROR) ? -1 : 0;
detach_out:
		p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fb->dst_fbo);
		p_glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
	} else if (p_glReadPixels && p_glTexSubImage2D && p_glPixelStorei) {
		/* ES 2.0 fallback without glBlitFramebuffer: readback, flip rows, upload. */
		size_t row_bytes = (size_t)bw * 4;
		size_t total = row_bytes * bh;
		if (total > c->scratch_cap) {
			uint8_t *nb = realloc(c->scratch, total);
			if (!nb)
				goto out;
			c->scratch = nb;
			c->scratch_cap = total;
		}
		GLint pack_align = (GLint)gl_binding(GL_PACK_ALIGNMENT);
		GLint unpack_align = (GLint)gl_binding(GL_UNPACK_ALIGNMENT);
		p_glPixelStorei(GL_PACK_ALIGNMENT, 4);
		p_glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
		p_glBindFramebuffer(GL_FRAMEBUFFER, fb->fbo);
		p_glReadPixels(0, 0, (GLsizei)bw, (GLsizei)bh, GL_RGBA, GL_UNSIGNED_BYTE, c->scratch);
		for (uint32_t y = 0; y < bh / 2; y++) {
			uint8_t *a = c->scratch + (size_t)y * row_bytes;
			uint8_t *b = c->scratch + (size_t)(bh - 1 - y) * row_bytes;
			for (size_t x = 0; x < row_bytes; x++) {
				uint8_t tmp = a[x];
				a[x] = b[x];
				b[x] = tmp;
			}
		}
		p_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei)bw, (GLsizei)bh, GL_RGBA, GL_UNSIGNED_BYTE,
				  c->scratch);
		p_glPixelStorei(GL_PACK_ALIGNMENT, pack_align);
		p_glPixelStorei(GL_UNPACK_ALIGNMENT, unpack_align);
		rc = (p_glGetError && p_glGetError() != GL_NO_ERROR) ? -1 : 0;
	}

out:
	internal_gl_end(c, &saved);
	/* In shared-context mode nx2_gles_buf_gpu_end() immediately captures a GLsync
	 * fence + glFlush() and consumers (SurfaceFlinger / presenter) wait on it via
	 * glClientWaitSync(), avoiding synchronous per-frame GPU drains on game threads. */
	if (rc == 0 && !shares() && p_glFinish)
		p_glFinish();
	if (rc)
		nx2_gles_complain("window picture: drawing failed into buffer", (long long)buf_id, rc);
	/* ends what was begun, for writing; a failed drawing leaves whatever is there */
	(void)nx2_gles_buf_gpu_end(buf_id, 1);
	return rc;
}

/* ---- Gralloc user-FBO write tracking ---- */
static struct nx2_gl_img_obj **find_img_obj_locked(struct nx2_gl_group *g, int is_rb, GLuint id)
{
	struct nx2_gl_img_obj **it = &g->img_objs;
	while (*it && ((*it)->id != id || (*it)->is_rb != is_rb))
		it = &(*it)->next;
	return it;
}

static void forget_img_objs(int is_rb, GLsizei n, const GLuint *names)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (!c || !names || n <= 0)
		return;
	nx2_mutex_lock(&state_lock);
	for (GLsizei i = 0; i < n; i++) {
		struct nx2_gl_img_obj **link = find_img_obj_locked(c->group, is_rb, names[i]);
		if (*link) {
			struct nx2_gl_img_obj *o = *link;
			*link = o->next;
			image_unref_locked(o->image);
			free(o);
		}
	}
	nx2_mutex_unlock(&state_lock);
}

/* What the host calls a texture of the program. */
static GLuint host_tex(struct nx2_gl_ctx *c, GLuint id)
{
	if (!id || !c || !shares() || !__atomic_load_n(&c->group->img_objs, __ATOMIC_RELAXED))
		return id;
	nx2_mutex_lock(&state_lock);
	const struct nx2_gl_img_obj *o = *find_img_obj_locked(c->group, 0, id);
	GLuint h = o && o->host ? o->host : id;
	nx2_mutex_unlock(&state_lock);
	return h;
}

static struct nx2_gl_img_obj *find_by_host_locked(struct nx2_gl_group *g, GLuint host)
{
	struct nx2_gl_img_obj *o = g->img_objs;
	while (o && (!o->host || o->host != host))
		o = o->next;
	return o;
}

/* And the other way round, for what the program asks about. */
static GLuint guest_tex(struct nx2_gl_ctx *c, GLuint host)
{
	if (!host || !c || !shares())
		return host;
	nx2_mutex_lock(&state_lock);
	const struct nx2_gl_img_obj *o = find_by_host_locked(c->group, host);
	GLuint id = o && !o->is_rb ? o->id : host;
	nx2_mutex_unlock(&state_lock);
	return id;
}

static GLuint shown_tex(const struct nx2_tex_unit *u)
{
	return u->last_was_ext ? u->tex_ext : u->tex_2d;
}

/* Something else stands behind this texture now: every unit that has it follows. */
static void refresh_units(struct nx2_gl_ctx *c, GLuint id)
{
	int moved = 0;
	if (!c || !id || !shares() || !p_glActiveTexture || !p_glBindTexture)
		return;
	for (unsigned u = 0; u < NX2_MAX_TEX_UNITS; u++) {
		if (shown_tex(&c->units[u]) != id)
			continue;
		p_glActiveTexture(GL_TEXTURE0 + u);
		p_glBindTexture(GL_TEXTURE_2D, host_tex(c, id));
		moved = 1;
	}
	if (moved)
		p_glActiveTexture(GL_TEXTURE0 + c->active_unit);
}

/* A call about GL_TEXTURE_2D while the unit has its external texture on the host. */
static void show_2d(struct nx2_gl_ctx *c)
{
	if (!c || !use_emulated_external(c) || !c->units[c->active_unit].last_was_ext || !p_glBindTexture)
		return;
	c->units[c->active_unit].last_was_ext = 0;
	p_glBindTexture(GL_TEXTURE_2D, host_tex(c, c->units[c->active_unit].tex_2d));
}

/* The program gives its 2D texture storage of its own: the buffer is not meant any more. */
static void own_storage(struct nx2_gl_ctx *c, GLenum target)
{
	if (!c || target != GL_TEXTURE_2D)
		return;
	nx2_gles_flush_gralloc_writes();
	show_2d(c);
	GLuint id = use_emulated_external(c) ? c->units[c->active_unit].tex_2d
					     : gl_binding(GL_TEXTURE_BINDING_2D);
	forget_img_objs(0, 1, &id);
	refresh_units(c, id);
}

static uint64_t current_draw_fbo_gralloc_id(struct nx2_gl_ctx *c)
{
	if (!c || !p_glGetFramebufferAttachmentParameteriv)
		return 0;
	nx2_mutex_lock(&state_lock);
	int has_any = (c->group->img_objs != NULL);
	nx2_mutex_unlock(&state_lock);
	if (!has_any)
		return 0;

	GLuint fbo = gl_binding(GL_DRAW_FRAMEBUFFER_BINDING);
	if (!fbo || fbo == c->draw_default_fbo)
		return 0;

	GLenum target = c->es3 ? GL_DRAW_FRAMEBUFFER : GL_FRAMEBUFFER;
	GLint type = 0, name = 0, level = 0;
	p_glGetFramebufferAttachmentParameteriv(target, GL_COLOR_ATTACHMENT0,
						GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
	if (type != GL_TEXTURE && type != GL_RENDERBUFFER)
		return 0;
	p_glGetFramebufferAttachmentParameteriv(target, GL_COLOR_ATTACHMENT0,
						GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name);
	if (type == GL_TEXTURE) {
		p_glGetFramebufferAttachmentParameteriv(target, GL_COLOR_ATTACHMENT0,
							GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL, &level);
		if (level != 0)
			return 0;
	}

	uint64_t buf_id = 0;
	nx2_mutex_lock(&state_lock);
	struct nx2_gl_img_obj *o = shares() ? find_by_host_locked(c->group, (GLuint)name)
					    : *find_img_obj_locked(c->group, type == GL_RENDERBUFFER, (GLuint)name);
	if (o && o->image && o->image->kind == NX2_IMG_KIND_GRALLOC)
		buf_id = o->image->buf_id;
	nx2_mutex_unlock(&state_lock);
	return buf_id;
}

EXPORT_SYM void nx2_gles_flush_gralloc_writes(void)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (!c || !c->active_write_buf_id)
		return;
	if (p_glFlush)
		p_glFlush();
	(void)nx2_gles_buf_gpu_end(c->active_write_buf_id, 1);
	c->active_write_buf_id = 0;
}

EXPORT_SYM void nx2_gles_finish_gpu(void)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (p_glFinish)
		p_glFinish();
	if (c && c->active_write_buf_id) {
		(void)nx2_gles_buf_gpu_end(c->active_write_buf_id, 1);
		c->active_write_buf_id = 0;
	}
}

EXPORT_SYM void nx2_gles_flush_gpu(void)
{
	if (p_glFlush)
		p_glFlush();
	nx2_gles_flush_gralloc_writes();
}

/* ---- External sampler unit sync around draws (emulated external mode) ---- */
struct nx2_ext_draw_guard {
	int active;
	unsigned saved_unit;
	unsigned count;
	unsigned units[NX2_MAX_TEX_UNITS];
	GLuint restore_tex[NX2_MAX_TEX_UNITS];
};

static struct nx2_gl_prog_rec *find_prog_locked(struct nx2_gl_group *g, GLuint id)
{
	for (struct nx2_gl_prog_rec *p = g->programs; p; p = p->next) {
		if (p->id == id)
			return p;
	}
	return NULL;
}

static void before_draw_common(struct nx2_ext_draw_guard *guard, int writes_color)
{
	guard->active = 0;
	struct nx2_gl_tls *tls = gl_get_tls(0);
	struct nx2_gl_ctx *c = tls ? tls->ctx : NULL;
	if (!c)
		return;

	/* Lazy dequeue/resize on the first draw targeting default FBO 0 of a frame. */
	if (tls->frame_hooks && !tls->frame_hooks->active && c->draw_default_fbo &&
	    gl_binding(GL_DRAW_FRAMEBUFFER_BINDING) == c->draw_default_fbo) {
		tls->frame_hooks->active = 1;
		if (tls->frame_hooks->begin_frame)
			tls->frame_hooks->begin_frame(tls->frame_hooks->userdata);
	}

	if (writes_color) {
		uint64_t gid = current_draw_fbo_gralloc_id(c);
		if (gid && gid != c->active_write_buf_id) {
			if (c->active_write_buf_id)
				nx2_gles_flush_gralloc_writes();
			int rc = nx2_gles_buf_gpu_begin(gid, 1);
			if (rc == 0)
				c->active_write_buf_id = gid;
			else
				nx2_gles_complain("drawing: the host refuses buffer", (long long)gid, rc);
		}
	}

	if (!use_emulated_external(c) || !p_glActiveTexture || !p_glBindTexture)
		return;

	/* Synchronize host GL_TEXTURE_2D slots so samplerExternalOES uniforms see tex_ext
	 * and regular sampler2D uniforms see tex_2d even when both targets share a unit. */
	uint64_t ext_unit_mask = 0;
	if (c->cur_program) {
		nx2_mutex_lock(&state_lock);
		struct nx2_gl_prog_rec *pr = find_prog_locked(c->group, c->cur_program);
		if (pr) {
			for (size_t i = 0; i < pr->unif_count; i++) {
				GLint u = pr->unifs[i].unit;
				if (pr->unifs[i].loc >= 0 && u >= 0 && u < NX2_MAX_TEX_UNITS)
					ext_unit_mask |= (1ULL << (unsigned)u);
			}
		}
		nx2_mutex_unlock(&state_lock);
	}

	guard->saved_unit = c->active_unit;
	guard->count = 0;
	for (unsigned uu = 0; uu < NX2_MAX_TEX_UNITS; uu++) {
		int want_ext = (ext_unit_mask & (1ULL << uu)) != 0;
		if (want_ext && !c->units[uu].last_was_ext && c->units[uu].tex_ext != c->units[uu].tex_2d) {
			guard->units[guard->count] = uu;
			guard->restore_tex[guard->count] = host_tex(c, c->units[uu].tex_2d);
			guard->count++;
		} else if (!want_ext && c->units[uu].last_was_ext && c->units[uu].tex_2d != c->units[uu].tex_ext) {
			guard->units[guard->count] = uu;
			guard->restore_tex[guard->count] = host_tex(c, c->units[uu].tex_ext);
			guard->count++;
		}
	}

	if (guard->count > 0) {
		guard->active = 1;
		for (unsigned k = 0; k < guard->count; k++) {
			unsigned uu = guard->units[k];
			int want_ext = (ext_unit_mask & (1ULL << uu)) != 0;
			p_glActiveTexture(GL_TEXTURE0 + uu);
			p_glBindTexture(GL_TEXTURE_2D, host_tex(c, want_ext ? c->units[uu].tex_ext : c->units[uu].tex_2d));
		}
		p_glActiveTexture(GL_TEXTURE0 + guard->saved_unit);
	}
}

static void after_draw_common(const struct nx2_ext_draw_guard *guard)
{
	if (!guard->active)
		return;
	for (unsigned k = 0; k < guard->count; k++) {
		p_glActiveTexture(GL_TEXTURE0 + guard->units[k]);
		p_glBindTexture(GL_TEXTURE_2D, guard->restore_tex[k]);
	}
	p_glActiveTexture(GL_TEXTURE0 + guard->saved_unit);
}

/* ---- Default framebuffer target translation ---- */
static int on_window_fbo(struct nx2_gl_ctx *c, GLenum target)
{
	if (!c)
		return 0;
	if (target == GL_READ_FRAMEBUFFER)
		return c->read_default_fbo && gl_binding(GL_READ_FRAMEBUFFER_BINDING) == c->read_default_fbo;
	return c->draw_default_fbo && gl_binding(GL_DRAW_FRAMEBUFFER_BINDING) == c->draw_default_fbo;
}

static GLenum map_default_attachment(GLenum name)
{
	switch (name) {
	case GL_FRONT_LEFT:
	case GL_BACK_LEFT:
	case GL_FRONT:
	case GL_BACK:
	case GL_LEFT:
	case GL_FRONT_AND_BACK:
	case GL_COLOR:
		return GL_COLOR_ATTACHMENT0;
	case GL_DEPTH:
		return GL_DEPTH_ATTACHMENT;
	case GL_STENCIL:
		return GL_STENCIL_ATTACHMENT;
	default:
		return name;
	}
}

static const GLenum *map_default_attachments(struct nx2_gl_ctx *c, GLenum target, GLsizei n,
					     const GLenum *names, GLenum out[NX2_PARTS_MAX])
{
	if (!names || n <= 0 || n > NX2_PARTS_MAX || !on_window_fbo(c, target))
		return names;
	for (GLsizei i = 0; i < n; i++)
		out[i] = map_default_attachment(names[i]);
	return out;
}

/* ---- Intercepted GLES 2.0 / 3.2 entrypoints ---- */
EXPORT_SYM GLenum GL_PUB(glGetError)(void)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (c && c->pending_error != GL_NO_ERROR) {
		GLenum e = c->pending_error;
		c->pending_error = GL_NO_ERROR;
		return e;
	}
	return p_glGetError ? p_glGetError() : GL_NO_ERROR;
}

EXPORT_SYM void GL_PUB(glBindFramebuffer)(GLenum target, GLuint framebuffer)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (c && c->active_write_buf_id && target != GL_READ_FRAMEBUFFER) {
		GLuint next = framebuffer ? framebuffer : c->draw_default_fbo;
		if (gl_binding(GL_DRAW_FRAMEBUFFER_BINDING) != next)
			nx2_gles_flush_gralloc_writes();
	}
	if (!p_glBindFramebuffer)
		return;
	if (!framebuffer && c) {
		if (target == GL_FRAMEBUFFER && c->es3 && c->draw_default_fbo != c->read_default_fbo) {
			p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, c->draw_default_fbo);
			p_glBindFramebuffer(GL_READ_FRAMEBUFFER, c->read_default_fbo);
			return;
		}
		GLuint real = (target == GL_READ_FRAMEBUFFER) ? c->read_default_fbo : c->draw_default_fbo;
		p_glBindFramebuffer(target, real);
		return;
	}
	p_glBindFramebuffer(target, framebuffer);
}

EXPORT_SYM void GL_PUB(glDeleteFramebuffers)(GLsizei n, const GLuint *framebuffers)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (c && c->active_write_buf_id)
		nx2_gles_flush_gralloc_writes();
	if (!p_glDeleteFramebuffers || n <= 0 || !framebuffers)
		return;

	/* Never allow an application to delete our internal default FBO handles. */
	if (c && (c->draw_default_fbo || c->read_default_fbo)) {
		for (GLsizei i = 0; i < n; i++) {
			GLuint id = framebuffers[i];
			if (id && id != c->draw_default_fbo && id != c->read_default_fbo)
				p_glDeleteFramebuffers(1, &id);
		}
		/* Deleting the currently bound FBO reverts binding to 0 per GLES spec -> restore default_fbo. */
		if (c->draw_default_fbo && gl_binding(GL_DRAW_FRAMEBUFFER_BINDING) == 0)
			p_glBindFramebuffer(c->es3 ? GL_DRAW_FRAMEBUFFER : GL_FRAMEBUFFER, c->draw_default_fbo);
		if (c->es3 && c->read_default_fbo && gl_binding(GL_READ_FRAMEBUFFER_BINDING) == 0)
			p_glBindFramebuffer(GL_READ_FRAMEBUFFER, c->read_default_fbo);
		return;
	}
	p_glDeleteFramebuffers(n, framebuffers);
}

EXPORT_SYM void GL_PUB(glGetIntegerv)(GLenum pname, GLint *data)
{
	if (!data)
		return;
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (pname == GL_NUM_EXTENSIONS && c && c->ext_list) {
		*data = (GLint)c->ext_count;
		return;
	}
	if (pname == GL_TEXTURE_BINDING_EXTERNAL_OES && c && use_emulated_external(c)) {
		*data = (GLint)c->units[c->active_unit].tex_ext;
		return;
	}
	if (pname == GL_NUM_PROGRAM_BINARY_FORMATS && c && use_emulated_external(c)) {
		*data = 0;	/* a program from a binary would not know its external samplers */
		return;
	}
	if (pname == GL_PROGRAM_BINARY_FORMATS && c && use_emulated_external(c))
		return;
	if (pname == GL_REQUIRED_TEXTURE_IMAGE_UNITS_OES && c && use_emulated_external(c)) {
		*data = 1;
		return;
	}
	if (pname == GL_TEXTURE_BINDING_2D && c && use_emulated_external(c)) {
		*data = (GLint)c->units[c->active_unit].tex_2d;
		return;
	}
	if (p_glGetIntegerv)
		p_glGetIntegerv(pname, data);
	if (!c)
		return;
	if (pname == GL_DRAW_FRAMEBUFFER_BINDING && c->draw_default_fbo && (GLuint)(*data) == c->draw_default_fbo)
		*data = 0;
	else if (pname == GL_READ_FRAMEBUFFER_BINDING && c->read_default_fbo && (GLuint)(*data) == c->read_default_fbo)
		*data = 0;
	else if ((pname == GL_DRAW_BUFFER || pname == GL_DRAW_BUFFER0) &&
		 (GLenum)(*data) == GL_COLOR_ATTACHMENT0 && on_window_fbo(c, GL_DRAW_FRAMEBUFFER))
		*data = GL_BACK;
	else if (pname == GL_READ_BUFFER && (GLenum)(*data) == GL_COLOR_ATTACHMENT0 &&
		 on_window_fbo(c, GL_READ_FRAMEBUFFER))
		*data = GL_BACK;
}

EXPORT_SYM void GL_PUB(glDrawBuffers)(GLsizei n, const GLenum *bufs)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	GLenum tmp[NX2_PARTS_MAX];
	if (!p_glDrawBuffers)
		return;
	if (n > 0 && c && c->active_write_buf_id)
		nx2_gles_flush_gralloc_writes();
	p_glDrawBuffers(n, map_default_attachments(c, GL_DRAW_FRAMEBUFFER, n, bufs, tmp));
}

EXPORT_SYM void GL_PUB(glReadBuffer)(GLenum src)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (!p_glReadBuffer)
		return;
	p_glReadBuffer(on_window_fbo(c, GL_READ_FRAMEBUFFER) ? map_default_attachment(src) : src);
}

EXPORT_SYM void GL_PUB(glInvalidateFramebuffer)(GLenum target, GLsizei numAttachments, const GLenum *attachments)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	GLenum tmp[NX2_PARTS_MAX];
	if (!p_glInvalidateFramebuffer)
		return;
	p_glInvalidateFramebuffer(target, numAttachments,
				  map_default_attachments(c, target, numAttachments, attachments, tmp));
}

EXPORT_SYM void GL_PUB(glInvalidateSubFramebuffer)(GLenum target, GLsizei numAttachments, const GLenum *attachments,
						   GLint x, GLint y, GLsizei width, GLsizei height)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	GLenum tmp[NX2_PARTS_MAX];
	if (!p_glInvalidateSubFramebuffer)
		return;
	p_glInvalidateSubFramebuffer(target, numAttachments,
				     map_default_attachments(c, target, numAttachments, attachments, tmp),
				     x, y, width, height);
}

EXPORT_SYM void GL_PUB(glDiscardFramebufferEXT)(GLenum target, GLsizei numAttachments, const GLenum *attachments)
{
	GL_PUB(glInvalidateFramebuffer)(target, numAttachments, attachments);
}

EXPORT_SYM void GL_PUB(glGetFramebufferAttachmentParameteriv)(GLenum target, GLenum attachment,
							      GLenum pname, GLint *params)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (!p_glGetFramebufferAttachmentParameteriv)
		return;
	if (params && on_window_fbo(c, target)) {
		GLenum mapped = map_default_attachment(attachment);
		GLint kind = GL_NONE;
		p_glGetFramebufferAttachmentParameteriv(target, mapped,
							GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &kind);
		if (pname == GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE) {
			*params = (kind != GL_NONE) ? GL_FRAMEBUFFER_DEFAULT : GL_NONE;
			return;
		}
		if (kind == GL_NONE) {
			*params = 0;
			return;
		}
		p_glGetFramebufferAttachmentParameteriv(target, mapped, pname, params);
		return;
	}
	p_glGetFramebufferAttachmentParameteriv(target, attachment, pname, params);
	if (params && pname == GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME && shares())
		*params = (GLint)guest_tex(c, (GLuint)*params);
}

EXPORT_SYM GLenum GL_PUB(glCheckFramebufferStatus)(GLenum target)
{
	return p_glCheckFramebufferStatus ? p_glCheckFramebufferStatus(target) : 0;
}

EXPORT_SYM void GL_PUB(glFramebufferTexture2D)(GLenum target, GLenum attachment, GLenum textarget,
					       GLuint texture, GLint level)
{
	if (attachment == GL_COLOR_ATTACHMENT0)
		nx2_gles_flush_gralloc_writes();
	if (p_glFramebufferTexture2D)
		p_glFramebufferTexture2D(target, attachment, textarget, host_tex(gl_cur_ctx(), texture), level);
}

EXPORT_SYM void GL_PUB(glFramebufferRenderbuffer)(GLenum target, GLenum attachment, GLenum rbtarget,
						  GLuint renderbuffer)
{
	if (attachment == GL_COLOR_ATTACHMENT0)
		nx2_gles_flush_gralloc_writes();
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (c && renderbuffer && shares() && p_glFramebufferTexture2D) {
		/* a renderbuffer made from an image is the buffer's texture as well */
		nx2_mutex_lock(&state_lock);
		const struct nx2_gl_img_obj *o = *find_img_obj_locked(c->group, 1, renderbuffer);
		GLuint host = o ? o->host : 0;
		nx2_mutex_unlock(&state_lock);
		if (host) {
			p_glFramebufferTexture2D(target, attachment, GL_TEXTURE_2D, host, 0);
			return;
		}
	}
	if (p_glFramebufferRenderbuffer)
		p_glFramebufferRenderbuffer(target, attachment, rbtarget, renderbuffer);
}

EXPORT_SYM void GL_PUB(glFramebufferTexture)(GLenum target, GLenum attachment, GLuint texture, GLint level)
{
	if (attachment == GL_COLOR_ATTACHMENT0)
		nx2_gles_flush_gralloc_writes();
	if (p_glFramebufferTexture)
		p_glFramebufferTexture(target, attachment, host_tex(gl_cur_ctx(), texture), level);
}

EXPORT_SYM void GL_PUB(glFramebufferTextureLayer)(GLenum target, GLenum attachment, GLuint texture,
						  GLint level, GLint layer)
{
	if (attachment == GL_COLOR_ATTACHMENT0)
		nx2_gles_flush_gralloc_writes();
	if (p_glFramebufferTextureLayer)
		p_glFramebufferTextureLayer(target, attachment, host_tex(gl_cur_ctx(), texture), level, layer);
}

/* ---- Texture & External OES management ---- */
EXPORT_SYM void GL_PUB(glActiveTexture)(GLenum texture)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (c && texture >= GL_TEXTURE0 && texture < GL_TEXTURE0 + NX2_MAX_TEX_UNITS)
		c->active_unit = (unsigned)(texture - GL_TEXTURE0);
	if (p_glActiveTexture)
		p_glActiveTexture(texture);
}

EXPORT_SYM void GL_PUB(glBindTexture)(GLenum target, GLuint texture)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (c && use_emulated_external(c)) {
		if (target == GL_TEXTURE_2D) {
			c->units[c->active_unit].tex_2d = texture;
			c->units[c->active_unit].last_was_ext = 0;
			if (p_glBindTexture)
				p_glBindTexture(GL_TEXTURE_2D, host_tex(c, texture));
			return;
		}
		if (target == GL_TEXTURE_EXTERNAL_OES) {
			c->units[c->active_unit].tex_ext = texture;
			c->units[c->active_unit].last_was_ext = 1;
			int fresh = texture && p_glIsTexture && !p_glIsTexture(texture);
			if (p_glBindTexture)
				p_glBindTexture(GL_TEXTURE_2D, host_tex(c, texture));
			if (fresh && p_glTexParameteri) {
				/* OES_EGL_image_external: this is how such a texture begins */
				p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
				p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
				p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
			}
			return;
		}
	}
	if (p_glBindTexture)
		p_glBindTexture(target, texture);
}

static GLenum begin_ext_tex_op(struct nx2_gl_ctx *c, GLenum target, int *restored_2d)
{
	*restored_2d = 0;
	if (target == GL_TEXTURE_2D)
		show_2d(c);
	if (!c || !use_emulated_external(c) || target != GL_TEXTURE_EXTERNAL_OES)
		return target;
	if (!c->units[c->active_unit].last_was_ext && p_glBindTexture) {
		p_glBindTexture(GL_TEXTURE_2D, host_tex(c, c->units[c->active_unit].tex_ext));
		*restored_2d = 1;
	}
	return GL_TEXTURE_2D;
}

static void end_ext_tex_op(struct nx2_gl_ctx *c, int restored_2d)
{
	if (restored_2d && c && p_glBindTexture)
		p_glBindTexture(GL_TEXTURE_2D, host_tex(c, c->units[c->active_unit].tex_2d));
}

/* The program's own texture if the buffer's stands in for it on this unit, else 0.
 * Filters are the texture's: the stand-in shows them, the own one keeps them. */
static GLuint own_behind(struct nx2_gl_ctx *c, GLenum target)
{
	if (!c || !shares() || (target != GL_TEXTURE_2D && target != GL_TEXTURE_EXTERNAL_OES))
		return 0;
	GLuint id = target == GL_TEXTURE_2D ? c->units[c->active_unit].tex_2d : c->units[c->active_unit].tex_ext;
	return host_tex(c, id) != id ? id : 0;
}

EXPORT_SYM void GL_PUB(glTexParameteri)(GLenum target, GLenum pname, GLint param)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	int restore = 0;
	GLenum t = begin_ext_tex_op(c, target, &restore);
	GLuint own = own_behind(c, target);
	if (p_glTexParameteri)
		p_glTexParameteri(t, pname, param);
	if (own && p_glTexParameteri) {
		p_glBindTexture(t, own);
		p_glTexParameteri(t, pname, param);
		p_glBindTexture(t, host_tex(c, own));
	}
	end_ext_tex_op(c, restore);
}

EXPORT_SYM void GL_PUB(glTexParameterf)(GLenum target, GLenum pname, GLfloat param)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	int restore = 0;
	GLenum t = begin_ext_tex_op(c, target, &restore);
	GLuint own = own_behind(c, target);
	if (p_glTexParameterf)
		p_glTexParameterf(t, pname, param);
	if (own && p_glTexParameterf) {
		p_glBindTexture(t, own);
		p_glTexParameterf(t, pname, param);
		p_glBindTexture(t, host_tex(c, own));
	}
	end_ext_tex_op(c, restore);
}

EXPORT_SYM void GL_PUB(glTexParameteriv)(GLenum target, GLenum pname, const GLint *params)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	int restore = 0;
	GLenum t = begin_ext_tex_op(c, target, &restore);
	GLuint own = own_behind(c, target);
	if (p_glTexParameteriv)
		p_glTexParameteriv(t, pname, params);
	if (own && p_glTexParameteriv) {
		p_glBindTexture(t, own);
		p_glTexParameteriv(t, pname, params);
		p_glBindTexture(t, host_tex(c, own));
	}
	end_ext_tex_op(c, restore);
}

EXPORT_SYM void GL_PUB(glTexParameterfv)(GLenum target, GLenum pname, const GLfloat *params)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	int restore = 0;
	GLenum t = begin_ext_tex_op(c, target, &restore);
	GLuint own = own_behind(c, target);
	if (p_glTexParameterfv)
		p_glTexParameterfv(t, pname, params);
	if (own && p_glTexParameterfv) {
		p_glBindTexture(t, own);
		p_glTexParameterfv(t, pname, params);
		p_glBindTexture(t, host_tex(c, own));
	}
	end_ext_tex_op(c, restore);
}

EXPORT_SYM void GL_PUB(glGetTexParameteriv)(GLenum target, GLenum pname, GLint *params)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	int restore = 0;
	GLenum t = begin_ext_tex_op(c, target, &restore);
	GLuint own = own_behind(c, target);
	if (own)
		p_glBindTexture(t, own);
	if (p_glGetTexParameteriv)
		p_glGetTexParameteriv(t, pname, params);
	if (own)
		p_glBindTexture(t, host_tex(c, own));
	end_ext_tex_op(c, restore);
}

EXPORT_SYM void GL_PUB(glGetTexParameterfv)(GLenum target, GLenum pname, GLfloat *params)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	int restore = 0;
	GLenum t = begin_ext_tex_op(c, target, &restore);
	GLuint own = own_behind(c, target);
	if (own)
		p_glBindTexture(t, own);
	if (p_glGetTexParameterfv)
		p_glGetTexParameterfv(t, pname, params);
	if (own)
		p_glBindTexture(t, host_tex(c, own));
	end_ext_tex_op(c, restore);
}

EXPORT_SYM void GL_PUB(glDeleteTextures)(GLsizei n, const GLuint *textures)
{
	nx2_gles_flush_gralloc_writes();
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (c && textures && n > 0) {
		int moved = 0;
		for (GLsizei i = 0; i < n; i++) {
			if (!textures[i])
				continue;
			for (unsigned u = 0; u < NX2_MAX_TEX_UNITS; u++) {
				/* the host unbinds only what it deletes, not what stood in for it */
				if (shares() && shown_tex(&c->units[u]) == textures[i] && p_glActiveTexture && p_glBindTexture) {
					p_glActiveTexture(GL_TEXTURE0 + u);
					p_glBindTexture(GL_TEXTURE_2D, 0);
					moved = 1;
				}
				if (c->units[u].tex_2d == textures[i])
					c->units[u].tex_2d = 0;
				if (c->units[u].tex_ext == textures[i])
					c->units[u].tex_ext = 0;
			}
		}
		if (moved)
			p_glActiveTexture(GL_TEXTURE0 + c->active_unit);
	}
	forget_img_objs(0, n, textures);
	if (p_glDeleteTextures)
		p_glDeleteTextures(n, textures);
}

EXPORT_SYM void GL_PUB(glDeleteRenderbuffers)(GLsizei n, const GLuint *renderbuffers)
{
	nx2_gles_flush_gralloc_writes();
	forget_img_objs(1, n, renderbuffers);
	if (p_glDeleteRenderbuffers)
		p_glDeleteRenderbuffers(n, renderbuffers);
}

EXPORT_SYM void GL_PUB(glTexImage2D)(GLenum target, GLint level, GLint internalformat, GLsizei width,
				     GLsizei height, GLint border, GLenum format, GLenum type, const void *pixels)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (level == 0)
		own_storage(c, target);
	else if (target == GL_TEXTURE_2D)
		show_2d(c);
	if (p_glTexImage2D)
		p_glTexImage2D(target, level, internalformat, width, height, border, format, type, pixels);
}

/* The buffer behind the bound 2D texture, 0: none. */
static uint64_t bound_2d_gralloc_id(struct nx2_gl_ctx *c)
{
	uint64_t gid = 0;
	if (!c)
		return 0;
	GLuint id = use_emulated_external(c) ? c->units[c->active_unit].tex_2d
					     : gl_binding(GL_TEXTURE_BINDING_2D);
	nx2_mutex_lock(&state_lock);
	const struct nx2_gl_img_obj *o = *find_img_obj_locked(c->group, 0, id);
	if (o && o->image && o->image->kind == NX2_IMG_KIND_GRALLOC)
		gid = o->image->buf_id;
	nx2_mutex_unlock(&state_lock);
	return gid;
}

EXPORT_SYM void GL_PUB(glTexSubImage2D)(GLenum target, GLint level, GLint xoffset, GLint yoffset,
					GLsizei width, GLsizei height, GLenum format, GLenum type,
					const void *pixels)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	uint64_t gid = 0;
	int began = 0;
	if (target == GL_TEXTURE_2D) {
		show_2d(c);
		gid = level == 0 ? bound_2d_gralloc_id(c) : 0;
	}
	if (gid && c->active_write_buf_id)
		nx2_gles_flush_gralloc_writes();
	if (gid)
		began = nx2_gles_buf_gpu_begin(gid, 1) == 0;
	if (p_glTexSubImage2D)
		p_glTexSubImage2D(target, level, xoffset, yoffset, width, height, format, type, pixels);
	if (began)
		(void)nx2_gles_buf_gpu_end(gid, 1);
}

EXPORT_SYM void GL_PUB(glTexStorage2D)(GLenum target, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height)
{
	own_storage(gl_cur_ctx(), target);
	if (p_glTexStorage2D)
		p_glTexStorage2D(target, levels, internalformat, width, height);
}

EXPORT_SYM void GL_PUB(glCompressedTexImage2D)(GLenum target, GLint level, GLenum internalformat, GLsizei width,
					       GLsizei height, GLint border, GLsizei imageSize, const void *data)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (level == 0)
		own_storage(c, target);
	else if (target == GL_TEXTURE_2D)
		show_2d(c);
	if (p_glCompressedTexImage2D)
		p_glCompressedTexImage2D(target, level, internalformat, width, height, border, imageSize, data);
}

EXPORT_SYM void GL_PUB(glCompressedTexSubImage2D)(GLenum target, GLint level, GLint xoffset, GLint yoffset,
						  GLsizei width, GLsizei height, GLenum format, GLsizei imageSize,
						  const void *data)
{
	if (target == GL_TEXTURE_2D)
		show_2d(gl_cur_ctx());
	if (p_glCompressedTexSubImage2D)
		p_glCompressedTexSubImage2D(target, level, xoffset, yoffset, width, height, format, imageSize, data);
}

EXPORT_SYM void GL_PUB(glGenerateMipmap)(GLenum target)
{
	if (target == GL_TEXTURE_2D)
		show_2d(gl_cur_ctx());
	if (p_glGenerateMipmap)
		p_glGenerateMipmap(target);
}

EXPORT_SYM void GL_PUB(glGetTexLevelParameteriv)(GLenum target, GLint level, GLenum pname, GLint *params)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	int restore = 0;
	GLenum t = begin_ext_tex_op(c, target, &restore);
	if (p_glGetTexLevelParameteriv)
		p_glGetTexLevelParameteriv(t, level, pname, params);
	end_ext_tex_op(c, restore);
}

EXPORT_SYM void GL_PUB(glGetTexLevelParameterfv)(GLenum target, GLint level, GLenum pname, GLfloat *params)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	int restore = 0;
	GLenum t = begin_ext_tex_op(c, target, &restore);
	if (p_glGetTexLevelParameterfv)
		p_glGetTexLevelParameterfv(t, level, pname, params);
	end_ext_tex_op(c, restore);
}

EXPORT_SYM void GL_PUB(glBindImageTexture)(GLuint unit, GLuint texture, GLint level, GLboolean layered, GLint layer,
					   GLenum access, GLenum format)
{
	if (p_glBindImageTexture)
		p_glBindImageTexture(unit, host_tex(gl_cur_ctx(), texture), level, layered, layer, access, format);
}

EXPORT_SYM void GL_PUB(glCopyImageSubData)(GLuint srcName, GLenum srcTarget, GLint srcLevel, GLint srcX, GLint srcY,
					   GLint srcZ, GLuint dstName, GLenum dstTarget, GLint dstLevel, GLint dstX,
					   GLint dstY, GLint dstZ, GLsizei w, GLsizei h, GLsizei depth)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (!p_glCopyImageSubData)
		return;
	p_glCopyImageSubData(srcTarget == GL_RENDERBUFFER ? srcName : host_tex(c, srcName), srcTarget, srcLevel, srcX, srcY, srcZ,
			     dstTarget == GL_RENDERBUFFER ? dstName : host_tex(c, dstName), dstTarget, dstLevel, dstX, dstY, dstZ,
			     w, h, depth);
}

EXPORT_SYM void GL_PUB(glRenderbufferStorage)(GLenum target, GLenum internalformat, GLsizei width, GLsizei height)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (c && target == GL_RENDERBUFFER) {
		nx2_gles_flush_gralloc_writes();
		GLuint id = gl_binding(GL_RENDERBUFFER_BINDING);
		forget_img_objs(1, 1, &id);
	}
	if (p_glRenderbufferStorage)
		p_glRenderbufferStorage(target, internalformat, width, height);
}

/* ---- EGLImage target binding (GL_TEXTURE_2D, GL_TEXTURE_EXTERNAL_OES, GL_RENDERBUFFER) ---- */
static void bind_egl_image_target(GLenum target, void *image_ptr, int is_rb)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (!c)
		return;
	nx2_gles_flush_gralloc_writes();

	int restore_2d = 0;
	GLenum real_target = target;
	GLuint obj_id = 0;
	if (is_rb) {
		obj_id = gl_binding(GL_RENDERBUFFER_BINDING);
	} else if (use_emulated_external(c)) {
		if (target == GL_TEXTURE_EXTERNAL_OES) {
			obj_id = c->units[c->active_unit].tex_ext;
			real_target = begin_ext_tex_op(c, target, &restore_2d);
		} else {
			obj_id = c->units[c->active_unit].tex_2d;
			show_2d(c);
		}
	} else {
		obj_id = gl_binding(target == GL_TEXTURE_EXTERNAL_OES ? GL_TEXTURE_BINDING_EXTERNAL_OES
								      : GL_TEXTURE_BINDING_2D);
	}

	nx2_mutex_lock(&state_lock);
	struct nx2_egl_image *img = gl_images;
	while (img && img != image_ptr)
		img = img->next;
	if (!obj_id || !img || img->magic != NX2_EGL_IMG_MAGIC) {
		nx2_mutex_unlock(&state_lock);
		end_ext_tex_op(c, restore_2d);
		save_error(c, GL_INVALID_OPERATION);
		return;
	}
	img->refs++;
	nx2_mutex_unlock(&state_lock);

	void *host_img = NULL;
	GLuint host = 0;
	int began = 0;
	if (shares()) {
		if (img->kind != NX2_IMG_KIND_GRALLOC || nx2_gles_buf_gpu_begin(img->buf_id, 0) != 0)
			goto fail;
		began = 1;
		host = h_buf_texture(img->buf_id);
		if (!host)
			goto fail;
	} else if (img->kind == NX2_IMG_KIND_GRALLOC) {
		if (nx2_gles_buf_gpu_begin(img->buf_id, 0) != 0)
			goto fail;
		began = 1;
		host_img = nx2_gles_buf_image(img->buf_id);
	} else {
		host_img = img->host_image;
	}
	if (!host_img && !host)
		goto fail;

	if (is_rb && host) {
		;	/* glFramebufferRenderbuffer() takes the texture */
	} else if (is_rb) {
		if (!p_glEGLImageTargetRenderbufferStorageOES)
			goto fail;
		p_glEGLImageTargetRenderbufferStorageOES(GL_RENDERBUFFER, host_img);
	} else {
		if (host) {
			static const GLenum kept[] = { GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T };
			GLint v[sizeof(kept) / sizeof(*kept)] = { 0 };
			p_glBindTexture(GL_TEXTURE_2D, obj_id);
			for (size_t i = 0; i < sizeof(kept) / sizeof(*kept); i++)
				p_glGetTexParameteriv(GL_TEXTURE_2D, kept[i], &v[i]);
			p_glBindTexture(GL_TEXTURE_2D, host);
			for (size_t i = 0; i < sizeof(kept) / sizeof(*kept); i++)
				p_glTexParameteri(GL_TEXTURE_2D, kept[i], v[i]);
		} else {
			if (!p_glEGLImageTargetTexture2DOES)
				goto fail;
			p_glEGLImageTargetTexture2DOES(real_target, host_img);
		}
	}

	if (began)
		(void)nx2_gles_buf_gpu_end(img->buf_id, 0);
	end_ext_tex_op(c, restore_2d);

	/* Record sibling binding so later FBO writes and glTexSubImage2D sync the Gralloc buffer. */
	struct nx2_gl_img_obj *node = calloc(1, sizeof(*node));
	nx2_mutex_lock(&state_lock);
	struct nx2_gl_img_obj **link = find_img_obj_locked(c->group, is_rb, obj_id);
	if (*link) {
		struct nx2_gl_img_obj *old = *link;
		*link = old->next;
		image_unref_locked(old->image);
		free(old);
	}
	if (node) {
		node->id = obj_id;
		node->is_rb = is_rb;
		node->host = host;
		node->image = img; /* transfers our ref */
		node->next = *link;
		*link = node;
	} else {
		image_unref_locked(img);
		save_error(c, GL_OUT_OF_MEMORY);
	}
	nx2_mutex_unlock(&state_lock);
	if (!is_rb)
		refresh_units(c, obj_id);
	return;

fail:
	nx2_gles_complain(began ? "import: no texture for buffer" : "import: the host refuses buffer", (long long)img->buf_id, shares());
	if (began)
		(void)nx2_gles_buf_gpu_end(img->buf_id, 0);
	end_ext_tex_op(c, restore_2d);
	nx2_mutex_lock(&state_lock);
	image_unref_locked(img);
	nx2_mutex_unlock(&state_lock);
	save_error(c, GL_INVALID_OPERATION);
}

EXPORT_SYM void GL_PUB(glEGLImageTargetTexture2DOES)(GLenum target, void *image)
{
	if (target == GL_TEXTURE_2D || target == GL_TEXTURE_EXTERNAL_OES) {
		bind_egl_image_target(target, image, 0);
	} else {
		save_error(gl_cur_ctx(), GL_INVALID_ENUM);
	}
}

EXPORT_SYM void GL_PUB(glEGLImageTargetRenderbufferStorageOES)(GLenum target, void *image)
{
	if (target == GL_RENDERBUFFER) {
		bind_egl_image_target(target, image, 1);
	} else {
		save_error(gl_cur_ctx(), GL_INVALID_ENUM);
	}
}

/* ---- Shader & Program tracking for samplerExternalOES emulation ---- */
static struct nx2_gl_shader_rec **find_shader_link_locked(struct nx2_gl_group *g, GLuint id)
{
	struct nx2_gl_shader_rec **it = &g->shaders;
	while (*it && (*it)->id != id)
		it = &(*it)->next;
	return it;
}

static struct nx2_gl_prog_rec **find_prog_link_locked(struct nx2_gl_group *g, GLuint id)
{
	struct nx2_gl_prog_rec **it = &g->programs;
	while (*it && (*it)->id != id)
		it = &(*it)->next;
	return it;
}

static void drop_program_locked(struct nx2_gl_group *g, GLuint program);

/* A deleted shader stays what it is as long as a program has it. */
static void drop_deleted_shaders_locked(struct nx2_gl_group *g)
{
	struct nx2_gl_shader_rec **it = &g->shaders;
	while (*it) {
		struct nx2_gl_shader_rec *s = *it;
		int used = !s->deleted;
		for (const struct nx2_gl_prog_rec *p = g->programs; p && !used; p = p->next)
			for (size_t i = 0; i < p->attached_count && !used; i++)
				used = p->attached[i] == s->id;
		if (used) {
			it = &s->next;
			continue;
		}
		*it = s->next;
		free_shader_rec(s);
	}
}

EXPORT_SYM void GL_PUB(glShaderSource)(GLuint shader, GLsizei count, const GLchar *const *string,
				       const GLint *length)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (!p_glShaderSource)
		return;
	if (!c || !use_emulated_external(c) || count <= 0 || !string) {
		p_glShaderSource(shader, count, string, length);
		return;
	}

	char *orig = NULL;
	size_t orig_len = 0;
	if (nx2_glsl_concat((int)count, string, length, &orig, &orig_len) != 0) {
		p_glShaderSource(shader, count, string, length);
		return;
	}

	struct nx2_glsl_result rw;
	if (nx2_glsl_rewrite_external(orig, orig_len, &rw) != 0) {
		free(orig);
		save_error(c, GL_OUT_OF_MEMORY);
		return;
	}

	/* Update shader record in share group. */
	nx2_mutex_lock(&state_lock);
	struct nx2_gl_shader_rec **link = find_shader_link_locked(c->group, shader);
	if (*link) {
		struct nx2_gl_shader_rec *old = *link;
		*link = old->next;
		free_shader_rec(old);
	}
	if (rw.modified) {
		struct nx2_gl_shader_rec *rec = calloc(1, sizeof(*rec));
		if (rec) {
			rec->id = shader;
			rec->orig_src = orig;
			rec->orig_len = orig_len;
			rec->ext_uniforms = rw.ext_uniforms;
			rec->ext_uniform_count = rw.ext_uniform_count;
			rec->next = c->group->shaders;
			c->group->shaders = rec;
			orig = NULL;
			rw.ext_uniforms = NULL;
			rw.ext_uniform_count = 0;
		}
	}
	nx2_mutex_unlock(&state_lock);

	if (rw.modified && rw.source) {
		const GLchar *ptrs[1] = { rw.source };
		GLint lens[1] = { (GLint)rw.length };
		p_glShaderSource(shader, 1, ptrs, lens);
	} else {
		p_glShaderSource(shader, count, string, length);
	}

	free(orig);
	nx2_glsl_result_free(&rw);
}

EXPORT_SYM void GL_PUB(glGetShaderSource)(GLuint shader, GLsizei bufSize, GLsizei *length, GLchar *source)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (c) {
		nx2_mutex_lock(&state_lock);
		struct nx2_gl_shader_rec *rec = *find_shader_link_locked(c->group, shader);
		if (rec && rec->orig_src) {
			size_t copy_len = 0;
			if (bufSize > 0 && source) {
				copy_len = rec->orig_len < (size_t)(bufSize - 1) ? rec->orig_len : (size_t)(bufSize - 1);
				memcpy(source, rec->orig_src, copy_len);
				source[copy_len] = '\0';
			}
			if (length)
				*length = (GLsizei)copy_len;
			nx2_mutex_unlock(&state_lock);
			return;
		}
		nx2_mutex_unlock(&state_lock);
	}
	if (p_glGetShaderSource)
		p_glGetShaderSource(shader, bufSize, length, source);
}

EXPORT_SYM void GL_PUB(glGetShaderiv)(GLuint shader, GLenum pname, GLint *params)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (c && params && pname == GL_SHADER_SOURCE_LENGTH) {
		nx2_mutex_lock(&state_lock);
		struct nx2_gl_shader_rec *rec = *find_shader_link_locked(c->group, shader);
		if (rec && rec->orig_src) {
			*params = (GLint)(rec->orig_len + 1);
			nx2_mutex_unlock(&state_lock);
			return;
		}
		nx2_mutex_unlock(&state_lock);
	}
	if (p_glGetShaderiv)
		p_glGetShaderiv(shader, pname, params);
}

EXPORT_SYM void GL_PUB(glDeleteShader)(GLuint shader)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (c && shader) {
		nx2_mutex_lock(&state_lock);
		struct nx2_gl_shader_rec *rec = *find_shader_link_locked(c->group, shader);
		if (rec) {
			rec->deleted = 1;
			drop_deleted_shaders_locked(c->group);
		}
		nx2_mutex_unlock(&state_lock);
	}
	if (p_glDeleteShader)
		p_glDeleteShader(shader);
}

EXPORT_SYM GLuint GL_PUB(glCreateProgram)(void)
{
	return p_glCreateProgram ? p_glCreateProgram() : 0;
}

EXPORT_SYM void GL_PUB(glAttachShader)(GLuint program, GLuint shader)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (c && program && shader) {
		nx2_mutex_lock(&state_lock);
		struct nx2_gl_prog_rec *p = *find_prog_link_locked(c->group, program);
		if (!p) {
			p = calloc(1, sizeof(*p));
			if (p) {
				p->id = program;
				p->next = c->group->programs;
				c->group->programs = p;
			}
		}
		if (p) {
			int exists = 0;
			for (size_t i = 0; i < p->attached_count; i++) {
				if (p->attached[i] == shader) {
					exists = 1;
					break;
				}
			}
			if (!exists) {
				GLuint *na = realloc(p->attached, (p->attached_count + 1) * sizeof(*na));
				if (na) {
					p->attached = na;
					p->attached[p->attached_count++] = shader;
				}
			}
		}
		nx2_mutex_unlock(&state_lock);
	}
	if (p_glAttachShader)
		p_glAttachShader(program, shader);
}

EXPORT_SYM void GL_PUB(glDetachShader)(GLuint program, GLuint shader)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (c && program && shader) {
		nx2_mutex_lock(&state_lock);
		struct nx2_gl_prog_rec *p = *find_prog_link_locked(c->group, program);
		if (p) {
			for (size_t i = 0; i < p->attached_count; i++) {
				if (p->attached[i] == shader) {
					p->attached[i] = p->attached[--p->attached_count];
					break;
				}
			}
			drop_deleted_shaders_locked(c->group);
		}
		nx2_mutex_unlock(&state_lock);
	}
	if (p_glDetachShader)
		p_glDetachShader(program, shader);
}

EXPORT_SYM void GL_PUB(glLinkProgram)(GLuint program)
{
	if (p_glLinkProgram)
		p_glLinkProgram(program);

	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (!c || !program || !p_glGetUniformLocation)
		return;

	/* Collect all rewritten samplerExternalOES uniform names from attached shaders. */
	char **names = NULL;
	size_t ncount = 0;
	nx2_mutex_lock(&state_lock);
	struct nx2_gl_prog_rec *p = *find_prog_link_locked(c->group, program);
	if (p) {
		free_prog_unifs(p);
		for (size_t i = 0; i < p->attached_count; i++) {
			struct nx2_gl_shader_rec *s = *find_shader_link_locked(c->group, p->attached[i]);
			if (!s)
				continue;
			for (size_t k = 0; k < s->ext_uniform_count; k++) {
				const char *nm = s->ext_uniforms[k];
				int dup = 0;
				for (size_t j = 0; j < ncount; j++) {
					if (strcmp(names[j], nm) == 0) {
						dup = 1;
						break;
					}
				}
				if (!dup) {
					char **nn = realloc(names, (ncount + 1) * sizeof(*nn));
					if (nn) {
						names = nn;
						size_t nl = strlen(nm);
						char *cp = malloc(nl + 1);
						if (cp) {
							memcpy(cp, nm, nl + 1);
							names[ncount++] = cp;
						}
					}
				}
			}
		}
	}
	nx2_mutex_unlock(&state_lock);

	if (ncount == 0) {
		free(names);
		return;
	}

	struct nx2_gl_ext_unif *unifs = calloc(ncount, sizeof(*unifs));
	if (!unifs) {
		for (size_t i = 0; i < ncount; i++)
			free(names[i]);
		free(names);
		return;
	}
	for (size_t i = 0; i < ncount; i++) {
		unifs[i].name = names[i];
		unifs[i].loc = p_glGetUniformLocation(program, names[i]);
		unifs[i].unit = 0;
	}
	free(names);

	nx2_mutex_lock(&state_lock);
	p = *find_prog_link_locked(c->group, program);
	if (p) {
		free_prog_unifs(p);
		p->unifs = unifs;
		p->unif_count = ncount;
		unifs = NULL;
	}
	nx2_mutex_unlock(&state_lock);

	if (unifs) {
		for (size_t i = 0; i < ncount; i++)
			free(unifs[i].name);
		free(unifs);
	}
}

EXPORT_SYM void GL_PUB(glUseProgram)(GLuint program)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	GLuint old = c ? c->cur_program : 0;
	if (c)
		c->cur_program = program;
	if (old && old != program) {
		nx2_mutex_lock(&state_lock);
		const struct nx2_gl_prog_rec *p = *find_prog_link_locked(c->group, old);
		if (p && p->deleted)
			drop_program_locked(c->group, old);
		nx2_mutex_unlock(&state_lock);
	}
	if (p_glUseProgram)
		p_glUseProgram(program);
}

static void drop_program_locked(struct nx2_gl_group *g, GLuint program)
{
	struct nx2_gl_prog_rec **link = find_prog_link_locked(g, program);
	if (*link) {
		struct nx2_gl_prog_rec *old = *link;
		*link = old->next;
		free_prog_rec(old);
		drop_deleted_shaders_locked(g);
	}
}

EXPORT_SYM void GL_PUB(glDeleteProgram)(GLuint program)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (c && program) {
		nx2_mutex_lock(&state_lock);
		if (c->cur_program == program) {	/* ends when another one is used */
			struct nx2_gl_prog_rec *p = *find_prog_link_locked(c->group, program);
			if (p)
				p->deleted = 1;
		} else {
			drop_program_locked(c->group, program);
		}
		nx2_mutex_unlock(&state_lock);
	}
	if (p_glDeleteProgram)
		p_glDeleteProgram(program);
}

static void record_ext_uniform_unit(struct nx2_gl_ctx *c, GLint loc, GLint unit)
{
	if (!c || !c->cur_program || loc < 0)
		return;
	nx2_mutex_lock(&state_lock);
	struct nx2_gl_prog_rec *p = find_prog_locked(c->group, c->cur_program);
	if (p) {
		for (size_t i = 0; i < p->unif_count; i++) {
			if (p->unifs[i].loc == loc) {
				p->unifs[i].unit = unit;
				break;
			}
		}
	}
	nx2_mutex_unlock(&state_lock);
}

EXPORT_SYM void GL_PUB(glUniform1i)(GLint location, GLint v0)
{
	record_ext_uniform_unit(gl_cur_ctx(), location, v0);
	if (p_glUniform1i)
		p_glUniform1i(location, v0);
}

EXPORT_SYM void GL_PUB(glUniform1iv)(GLint location, GLsizei count, const GLint *value)
{
	if (count > 0 && value)
		record_ext_uniform_unit(gl_cur_ctx(), location, value[0]);
	if (p_glUniform1iv)
		p_glUniform1iv(location, count, value);
}

EXPORT_SYM void GL_PUB(glGetActiveUniform)(GLuint program, GLuint index, GLsizei bufSize, GLsizei *length,
					   GLint *size, GLenum *type, GLchar *name)
{
	if (!p_glGetActiveUniform)
		return;
	char tmp[256];
	GLchar *out_name = name ? name : tmp;
	GLsizei out_sz = name ? bufSize : (GLsizei)sizeof(tmp);
	GLsizei len = 0;
	p_glGetActiveUniform(program, index, out_sz, &len, size, type, out_name);
	if (length)
		*length = len;
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (c && type && *type == GL_SAMPLER_2D && out_sz > 0) {
		/* Strip trailing "[0]" suffix for array uniforms when matching base name. */
		size_t nlen = (size_t)len;
		if (nlen >= 3 && out_name[nlen - 3] == '[' && out_name[nlen - 2] == '0' && out_name[nlen - 1] == ']')
			nlen -= 3;
		nx2_mutex_lock(&state_lock);
		struct nx2_gl_prog_rec *p = find_prog_locked(c->group, program);
		if (p) {
			for (size_t i = 0; i < p->unif_count; i++) {
				if (strlen(p->unifs[i].name) == nlen &&
				    memcmp(p->unifs[i].name, out_name, nlen) == 0) {
					*type = GL_SAMPLER_EXTERNAL_OES;
					break;
				}
			}
		}
		nx2_mutex_unlock(&state_lock);
	}
}

/* ---- Draw / Clear / Blit / Read / Flush / Finish entrypoints ---- */
EXPORT_SYM void GL_PUB(glClear)(GLbitfield mask)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, (mask & GL_COLOR_BUFFER_BIT) != 0);
	if (p_glClear)
		p_glClear(mask);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glClearBufferiv)(GLenum buffer, GLint drawbuffer, const GLint *value)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, buffer == GL_COLOR && drawbuffer == 0);
	if (p_glClearBufferiv)
		p_glClearBufferiv(buffer, drawbuffer, value);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glClearBufferuiv)(GLenum buffer, GLint drawbuffer, const GLuint *value)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, buffer == GL_COLOR && drawbuffer == 0);
	if (p_glClearBufferuiv)
		p_glClearBufferuiv(buffer, drawbuffer, value);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glClearBufferfv)(GLenum buffer, GLint drawbuffer, const GLfloat *value)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, buffer == GL_COLOR && drawbuffer == 0);
	if (p_glClearBufferfv)
		p_glClearBufferfv(buffer, drawbuffer, value);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glClearBufferfi)(GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, 0);
	if (p_glClearBufferfi)
		p_glClearBufferfi(buffer, drawbuffer, depth, stencil);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glDrawArrays)(GLenum mode, GLint first, GLsizei count)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, 1);
	if (p_glDrawArrays)
		p_glDrawArrays(mode, first, count);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glDrawElements)(GLenum mode, GLsizei count, GLenum type, const void *indices)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, 1);
	if (p_glDrawElements)
		p_glDrawElements(mode, count, type, indices);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glDrawRangeElements)(GLenum mode, GLuint start, GLuint end, GLsizei count,
					    GLenum type, const void *indices)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, 1);
	if (p_glDrawRangeElements)
		p_glDrawRangeElements(mode, start, end, count, type, indices);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glDrawArraysInstanced)(GLenum mode, GLint first, GLsizei count, GLsizei instancecount)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, 1);
	if (p_glDrawArraysInstanced)
		p_glDrawArraysInstanced(mode, first, count, instancecount);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glDrawElementsInstanced)(GLenum mode, GLsizei count, GLenum type, const void *indices,
						GLsizei instancecount)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, 1);
	if (p_glDrawElementsInstanced)
		p_glDrawElementsInstanced(mode, count, type, indices, instancecount);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glDrawElementsBaseVertex)(GLenum mode, GLsizei count, GLenum type, const void *indices,
						 GLint basevertex)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, 1);
	if (p_glDrawElementsBaseVertex)
		p_glDrawElementsBaseVertex(mode, count, type, indices, basevertex);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glDrawRangeElementsBaseVertex)(GLenum mode, GLuint start, GLuint end, GLsizei count,
						      GLenum type, const void *indices, GLint basevertex)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, 1);
	if (p_glDrawRangeElementsBaseVertex)
		p_glDrawRangeElementsBaseVertex(mode, start, end, count, type, indices, basevertex);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glDrawElementsInstancedBaseVertex)(GLenum mode, GLsizei count, GLenum type,
							  const void *indices, GLsizei instancecount,
							  GLint basevertex)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, 1);
	if (p_glDrawElementsInstancedBaseVertex)
		p_glDrawElementsInstancedBaseVertex(mode, count, type, indices, instancecount, basevertex);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glDrawArraysIndirect)(GLenum mode, const void *indirect)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, 1);
	if (p_glDrawArraysIndirect)
		p_glDrawArraysIndirect(mode, indirect);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glDrawElementsIndirect)(GLenum mode, GLenum type, const void *indirect)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, 1);
	if (p_glDrawElementsIndirect)
		p_glDrawElementsIndirect(mode, type, indirect);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glMultiDrawArraysEXT)(GLenum mode, const GLint *first, const GLsizei *count,
					     GLsizei primcount)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, 1);
	if (p_glMultiDrawArraysEXT)
		p_glMultiDrawArraysEXT(mode, first, count, primcount);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glMultiDrawElementsEXT)(GLenum mode, const GLsizei *count, GLenum type,
					       const void *const *indices, GLsizei primcount)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, 1);
	if (p_glMultiDrawElementsEXT)
		p_glMultiDrawElementsEXT(mode, count, type, indices, primcount);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glBlitFramebuffer)(GLint srcX0, GLint srcY0, GLint srcX1, GLint srcY1,
					  GLint dstX0, GLint dstY0, GLint dstX1, GLint dstY1,
					  GLbitfield mask, GLenum filter)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, (mask & GL_COLOR_BUFFER_BIT) != 0);
	if (p_glBlitFramebuffer)
		p_glBlitFramebuffer(srcX0, srcY0, srcX1, srcY1, dstX0, dstY0, dstX1, dstY1, mask, filter);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glReadPixels)(GLint x, GLint y, GLsizei width, GLsizei height,
				     GLenum format, GLenum type, void *pixels)
{
	struct nx2_ext_draw_guard g;
	before_draw_common(&g, 0);
	if (p_glReadPixels)
		p_glReadPixels(x, y, width, height, format, type, pixels);
	after_draw_common(&g);
}

/* The units may just have been set up for a program's samplers; a copy goes to the 2D texture. */
static void bind_2d_for_copy(struct nx2_gl_ctx *c, GLenum target)
{
	if (target != GL_TEXTURE_2D || !c || !use_emulated_external(c) || !p_glBindTexture)
		return;
	show_2d(c);
	p_glBindTexture(GL_TEXTURE_2D, host_tex(c, c->units[c->active_unit].tex_2d));
}

EXPORT_SYM void GL_PUB(glCopyTexImage2D)(GLenum target, GLint level, GLenum internalformat,
					 GLint x, GLint y, GLsizei width, GLsizei height, GLint border)
{
	struct nx2_ext_draw_guard g;
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (level == 0)
		own_storage(c, target);
	before_draw_common(&g, 0);
	bind_2d_for_copy(c, target);
	if (p_glCopyTexImage2D)
		p_glCopyTexImage2D(target, level, internalformat, x, y, width, height, border);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glCopyTexSubImage2D)(GLenum target, GLint level, GLint xoffset, GLint yoffset,
					    GLint x, GLint y, GLsizei width, GLsizei height)
{
	struct nx2_ext_draw_guard g;
	struct nx2_gl_ctx *c = gl_cur_ctx();
	uint64_t gid = target == GL_TEXTURE_2D && level == 0 ? bound_2d_gralloc_id(c) : 0;
	before_draw_common(&g, 0);
	bind_2d_for_copy(c, target);
	if (gid && c->active_write_buf_id)
		nx2_gles_flush_gralloc_writes();
	int began = gid && nx2_gles_buf_gpu_begin(gid, 1) == 0;
	if (p_glCopyTexSubImage2D)
		p_glCopyTexSubImage2D(target, level, xoffset, yoffset, x, y, width, height);
	if (began)
		(void)nx2_gles_buf_gpu_end(gid, 1);
	after_draw_common(&g);
}

EXPORT_SYM void GL_PUB(glFlush)(void)
{
	nx2_gles_flush_gpu();
}

EXPORT_SYM void GL_PUB(glFinish)(void)
{
	nx2_gles_finish_gpu();
}

EXPORT_SYM const GLubyte *GL_PUB(glGetString)(GLenum name)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (name == GL_EXTENSIONS && c && c->ext_str)
		return (const GLubyte *)c->ext_str;
	return p_glGetString ? p_glGetString(name) : NULL;
}

EXPORT_SYM const GLubyte *GL_PUB(glGetStringi)(GLenum name, GLuint index)
{
	struct nx2_gl_ctx *c = gl_cur_ctx();
	if (name == GL_EXTENSIONS && c && c->ext_list) {
		if (index < c->ext_count)
			return (const GLubyte *)c->ext_list[index];
		save_error(c, GL_INVALID_VALUE);
		return NULL;
	}
	return p_glGetStringi ? p_glGetStringi(name, index) : NULL;
}

/* Host->guest callbacks cannot run safely inside nx2_hostcall because the host thread's
 * TPIDR_EL0 and stack belong to the Horizon runtime, not bionic guest TLS. */
EXPORT_SYM void GL_PUB(glDebugMessageCallback)(const void *callback, const void *userParam)
{
	(void)callback;
	(void)userParam;
}

EXPORT_SYM void GL_PUB(glDebugMessageCallbackKHR)(const void *callback, const void *userParam)
{
	(void)callback;
	(void)userParam;
}

/* ---- Extension/proc lookup used by libEGL_nx2's eglGetProcAddress ---- */
EXPORT_SYM void *nx2_gles_get_proc(const char *name)
{
	if (!name || !*name)
		return NULL;
	if (nx2_gles_bridge_init() != 0)
		return NULL;

#define MATCH(s, fn) if (strcmp(name, s) == 0) return (void *)(uintptr_t)GL_PUB(fn)
	MATCH("glGetError", glGetError);
	MATCH("glBindFramebuffer", glBindFramebuffer);
	MATCH("glBindFramebufferOES", glBindFramebuffer);
	MATCH("glBindFramebufferEXT", glBindFramebuffer);
	MATCH("glDeleteFramebuffers", glDeleteFramebuffers);
	MATCH("glDeleteFramebuffersOES", glDeleteFramebuffers);
	MATCH("glDeleteFramebuffersEXT", glDeleteFramebuffers);
	MATCH("glGetIntegerv", glGetIntegerv);
	MATCH("glDrawBuffers", glDrawBuffers);
	MATCH("glDrawBuffersEXT", glDrawBuffers);
	MATCH("glDrawBuffersNV", glDrawBuffers);
	MATCH("glReadBuffer", glReadBuffer);
	MATCH("glReadBufferNV", glReadBuffer);
	MATCH("glInvalidateFramebuffer", glInvalidateFramebuffer);
	MATCH("glInvalidateSubFramebuffer", glInvalidateSubFramebuffer);
	MATCH("glDiscardFramebufferEXT", glDiscardFramebufferEXT);
	MATCH("glGetFramebufferAttachmentParameteriv", glGetFramebufferAttachmentParameteriv);
	MATCH("glGetFramebufferAttachmentParameterivOES", glGetFramebufferAttachmentParameteriv);
	MATCH("glGetFramebufferAttachmentParameterivEXT", glGetFramebufferAttachmentParameteriv);
	MATCH("glCheckFramebufferStatus", glCheckFramebufferStatus);
	MATCH("glCheckFramebufferStatusOES", glCheckFramebufferStatus);
	MATCH("glFramebufferTexture2D", glFramebufferTexture2D);
	MATCH("glFramebufferTexture2DOES", glFramebufferTexture2D);
	MATCH("glFramebufferTexture2DEXT", glFramebufferTexture2D);
	MATCH("glFramebufferRenderbuffer", glFramebufferRenderbuffer);
	MATCH("glFramebufferRenderbufferOES", glFramebufferRenderbuffer);
	MATCH("glFramebufferRenderbufferEXT", glFramebufferRenderbuffer);
	MATCH("glFramebufferTexture", glFramebufferTexture);
	MATCH("glFramebufferTextureEXT", glFramebufferTexture);
	MATCH("glFramebufferTextureLayer", glFramebufferTextureLayer);
	MATCH("glActiveTexture", glActiveTexture);
	MATCH("glBindTexture", glBindTexture);
	MATCH("glTexParameteri", glTexParameteri);
	MATCH("glTexParameterf", glTexParameterf);
	MATCH("glTexParameteriv", glTexParameteriv);
	MATCH("glTexParameterfv", glTexParameterfv);
	MATCH("glGetTexParameteriv", glGetTexParameteriv);
	MATCH("glGetTexParameterfv", glGetTexParameterfv);
	MATCH("glDeleteTextures", glDeleteTextures);
	MATCH("glDeleteRenderbuffers", glDeleteRenderbuffers);
	MATCH("glDeleteRenderbuffersOES", glDeleteRenderbuffers);
	MATCH("glTexImage2D", glTexImage2D);
	MATCH("glTexSubImage2D", glTexSubImage2D);
	MATCH("glTexStorage2D", glTexStorage2D);
	MATCH("glTexStorage2DEXT", glTexStorage2D);
	MATCH("glCompressedTexImage2D", glCompressedTexImage2D);
	MATCH("glCompressedTexSubImage2D", glCompressedTexSubImage2D);
	MATCH("glGenerateMipmap", glGenerateMipmap);
	MATCH("glGenerateMipmapOES", glGenerateMipmap);
	MATCH("glGetTexLevelParameteriv", glGetTexLevelParameteriv);
	MATCH("glGetTexLevelParameterfv", glGetTexLevelParameterfv);
	MATCH("glBindImageTexture", glBindImageTexture);
	MATCH("glCopyImageSubData", glCopyImageSubData);
	MATCH("glCopyImageSubDataEXT", glCopyImageSubData);
	MATCH("glCopyImageSubDataOES", glCopyImageSubData);
	MATCH("glRenderbufferStorage", glRenderbufferStorage);
	MATCH("glRenderbufferStorageOES", glRenderbufferStorage);
	MATCH("glEGLImageTargetTexture2DOES", glEGLImageTargetTexture2DOES);
	MATCH("glEGLImageTargetRenderbufferStorageOES", glEGLImageTargetRenderbufferStorageOES);
	MATCH("glShaderSource", glShaderSource);
	MATCH("glGetShaderSource", glGetShaderSource);
	MATCH("glGetShaderiv", glGetShaderiv);
	MATCH("glDeleteShader", glDeleteShader);
	MATCH("glCreateProgram", glCreateProgram);
	MATCH("glAttachShader", glAttachShader);
	MATCH("glDetachShader", glDetachShader);
	MATCH("glLinkProgram", glLinkProgram);
	MATCH("glUseProgram", glUseProgram);
	MATCH("glDeleteProgram", glDeleteProgram);
	MATCH("glUniform1i", glUniform1i);
	MATCH("glUniform1iv", glUniform1iv);
	MATCH("glGetActiveUniform", glGetActiveUniform);
	MATCH("glClear", glClear);
	MATCH("glClearBufferiv", glClearBufferiv);
	MATCH("glClearBufferuiv", glClearBufferuiv);
	MATCH("glClearBufferfv", glClearBufferfv);
	MATCH("glClearBufferfi", glClearBufferfi);
	MATCH("glDrawArrays", glDrawArrays);
	MATCH("glDrawElements", glDrawElements);
	MATCH("glDrawRangeElements", glDrawRangeElements);
	MATCH("glDrawArraysInstanced", glDrawArraysInstanced);
	MATCH("glDrawArraysInstancedEXT", glDrawArraysInstanced);
	MATCH("glDrawElementsInstanced", glDrawElementsInstanced);
	MATCH("glDrawElementsInstancedEXT", glDrawElementsInstanced);
	MATCH("glDrawElementsBaseVertex", glDrawElementsBaseVertex);
	MATCH("glDrawElementsBaseVertexEXT", glDrawElementsBaseVertex);
	MATCH("glDrawElementsBaseVertexOES", glDrawElementsBaseVertex);
	MATCH("glDrawRangeElementsBaseVertex", glDrawRangeElementsBaseVertex);
	MATCH("glDrawRangeElementsBaseVertexEXT", glDrawRangeElementsBaseVertex);
	MATCH("glDrawRangeElementsBaseVertexOES", glDrawRangeElementsBaseVertex);
	MATCH("glDrawElementsInstancedBaseVertex", glDrawElementsInstancedBaseVertex);
	MATCH("glDrawElementsInstancedBaseVertexEXT", glDrawElementsInstancedBaseVertex);
	MATCH("glDrawElementsInstancedBaseVertexOES", glDrawElementsInstancedBaseVertex);
	MATCH("glDrawArraysIndirect", glDrawArraysIndirect);
	MATCH("glDrawElementsIndirect", glDrawElementsIndirect);
	MATCH("glMultiDrawArraysEXT", glMultiDrawArraysEXT);
	MATCH("glMultiDrawElementsEXT", glMultiDrawElementsEXT);
	MATCH("glBlitFramebuffer", glBlitFramebuffer);
	MATCH("glReadPixels", glReadPixels);
	MATCH("glCopyTexImage2D", glCopyTexImage2D);
	MATCH("glCopyTexSubImage2D", glCopyTexSubImage2D);
	MATCH("glFlush", glFlush);
	MATCH("glFinish", glFinish);
	MATCH("glGetString", glGetString);
	MATCH("glGetStringi", glGetStringi);
	MATCH("glDebugMessageCallback", glDebugMessageCallback);
	MATCH("glDebugMessageCallbackKHR", glDebugMessageCallbackKHR);
	MATCH("glDebugMessageCallbackARB", glDebugMessageCallback);
#undef MATCH

	void *hf = nx2_gles_host_sym(name);
	return hf ? nx2_gles_wrap_host_fn(hf) : NULL;
}

#ifdef NX2_EGL_HOST_TEST
void nx2_gles_test_reset(void)
{
	nx2_mutex_lock(&state_lock);
	while (gl_contexts) {
		struct nx2_gl_ctx *c = gl_contexts;
		c->destroyed = 1;
		c->users = 0;
		collect_ctx_locked(c);
	}
	while (gl_images) {
		struct nx2_egl_image *img = gl_images;
		gl_images = img->next;
		img->refs = 1;
		image_unref_locked(img);
	}
	nx2_mutex_unlock(&state_lock);
	struct nx2_gl_tls *t = gl_get_tls(0);
	if (t) {
		t->ctx = NULL;
		t->frame_hooks = NULL;
	}
	force_emulate_external = 0;
}
#endif
