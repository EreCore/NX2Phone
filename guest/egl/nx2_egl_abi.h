/* SPDX-License-Identifier: GPL-2.0-or-later
 * Shared EGL/GLES types, constants and internal ABI between libEGL_nx2, libGLESv2_nx2 and libGLESv1_CM_nx2.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_EGL_ABI_H
#define NX2_EGL_ABI_H

#include <stddef.h>
#include <stdint.h>
#include "../../common/nx2p_gfx.h"
#include "nx2_win_abi.h"

/* Host GPU bridge syscalls (host/include/nx2gpu.h) */
#define NX2_SYS_GPU_INFO	0x4e5810L
#define NX2_SYS_GPU_SYM		0x4e5811L

#define NX2_GPU_FLAG_HW_ACCEL	(1u << 0)
#define NX2_GPU_FLAG_VULKAN	(1u << 1)
#define NX2_GPU_FLAG_EGL_GLES	(1u << 2)
#define NX2_GPU_FLAG_OUNCEVK	(1u << 3)

struct nx2_gpu_info {
	uint32_t abi_version;
	uint32_t flags;
	uint32_t api_version;
	uint32_t vendor_id;
	uint32_t device_id;
	uint32_t reserved;
	char backend[32];
	char device_name[128];
	char driver_info[128];
	uint64_t hostcall_entry;
	uint64_t missing_fn;
};

/* Standard EGL 1.5 types */
typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;
typedef int32_t EGLint;
typedef intptr_t EGLAttrib;
typedef uint64_t EGLTime;
typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLSurface;
typedef void *EGLContext;
typedef void *EGLClientBuffer;
typedef void *EGLImage;
typedef void *EGLImageKHR;
typedef void *EGLSync;
typedef void *EGLSyncKHR;
typedef void (*__eglMustCastToProperFunctionPointerType)(void);

/* Standard GLES types */
typedef unsigned int GLenum;
typedef unsigned char GLboolean;
typedef unsigned int GLbitfield;
typedef signed char GLbyte;
typedef short GLshort;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLubyte;
typedef unsigned short GLushort;
typedef unsigned int GLuint;
typedef float GLfloat;
typedef float GLclampf;
typedef int32_t GLfixed;
typedef int32_t GLclampx;
typedef intptr_t GLintptr;
typedef intptr_t GLsizeiptr;
typedef char GLchar;
typedef int64_t GLint64;
typedef uint64_t GLuint64;
typedef struct __GLsync *GLsync;

/* EGL constants */
#ifndef EGL_FALSE
#define EGL_FALSE				0
#endif
#ifndef EGL_TRUE
#define EGL_TRUE				1
#endif
#ifndef EGL_NO_DISPLAY
#define EGL_NO_DISPLAY				((EGLDisplay)0)
#endif
#ifndef EGL_NO_CONTEXT
#define EGL_NO_CONTEXT				((EGLContext)0)
#endif
#ifndef EGL_NO_SURFACE
#define EGL_NO_SURFACE				((EGLSurface)0)
#endif
#ifndef EGL_NO_IMAGE
#define EGL_NO_IMAGE				((EGLImage)0)
#endif
#ifndef EGL_NO_IMAGE_KHR
#define EGL_NO_IMAGE_KHR			((EGLImageKHR)0)
#endif
#ifndef EGL_NO_SYNC
#define EGL_NO_SYNC				((EGLSync)0)
#endif
#ifndef EGL_NO_SYNC_KHR
#define EGL_NO_SYNC_KHR				((EGLSyncKHR)0)
#endif
#ifndef EGL_NO_CONFIG_KHR
#define EGL_NO_CONFIG_KHR			((EGLConfig)0)
#endif
#ifndef EGL_DEFAULT_DISPLAY
#define EGL_DEFAULT_DISPLAY			((void *)0)
#endif
#ifndef EGL_DONT_CARE
#define EGL_DONT_CARE				((EGLint)-1)
#endif
#ifndef EGL_UNKNOWN
#define EGL_UNKNOWN				((EGLint)-1)
#endif
#ifndef EGL_NO_NATIVE_FENCE_FD_ANDROID
#define EGL_NO_NATIVE_FENCE_FD_ANDROID		(-1)
#endif
#ifndef EGL_FOREVER
#define EGL_FOREVER				0xFFFFFFFFFFFFFFFFULL
#endif

#define EGL_SUCCESS				0x3000
#define EGL_NOT_INITIALIZED			0x3001
#define EGL_BAD_ACCESS				0x3002
#define EGL_BAD_ALLOC				0x3003
#define EGL_BAD_ATTRIBUTE			0x3004
#define EGL_BAD_CONFIG				0x3005
#define EGL_BAD_CONTEXT				0x3006
#define EGL_BAD_CURRENT_SURFACE			0x3007
#define EGL_BAD_DISPLAY				0x3008
#define EGL_BAD_MATCH				0x3009
#define EGL_BAD_NATIVE_PIXMAP			0x300A
#define EGL_BAD_NATIVE_WINDOW			0x300B
#define EGL_BAD_PARAMETER			0x300C
#define EGL_BAD_SURFACE				0x300D
#define EGL_CONTEXT_LOST			0x300E

#define EGL_BUFFER_SIZE				0x3020
#define EGL_ALPHA_SIZE				0x3021
#define EGL_BLUE_SIZE				0x3022
#define EGL_GREEN_SIZE				0x3023
#define EGL_RED_SIZE				0x3024
#define EGL_DEPTH_SIZE				0x3025
#define EGL_STENCIL_SIZE			0x3026
#define EGL_CONFIG_CAVEAT			0x3027
#define EGL_CONFIG_ID				0x3028
#define EGL_NATIVE_RENDERABLE			0x302D
#define EGL_NATIVE_VISUAL_ID			0x302E
#define EGL_NATIVE_VISUAL_TYPE			0x302F
#define EGL_SAMPLES				0x3031
#define EGL_SAMPLE_BUFFERS			0x3032
#define EGL_SURFACE_TYPE			0x3033
#define EGL_NONE				0x3038
#define EGL_RENDERABLE_TYPE			0x3040
#define EGL_CONFORMANT				0x3042
#define EGL_COLOR_COMPONENT_TYPE_EXT		0x3339
#define EGL_COLOR_COMPONENT_TYPE_FIXED_EXT	0x333A

#define EGL_PBUFFER_BIT				0x0001
#define EGL_PIXMAP_BIT				0x0002
#define EGL_WINDOW_BIT				0x0004
#define EGL_SWAP_BEHAVIOR_PRESERVED_BIT		0x0400

#define EGL_OPENGL_ES_BIT			0x0001
#define EGL_OPENGL_ES2_BIT			0x0004
#define EGL_OPENGL_BIT				0x0008
#ifndef EGL_OPENGL_ES3_BIT
#define EGL_OPENGL_ES3_BIT			0x0040
#endif

#define EGL_VENDOR				0x3053
#define EGL_VERSION				0x3054
#define EGL_EXTENSIONS				0x3055
#define EGL_HEIGHT				0x3056
#define EGL_WIDTH				0x3057
#define EGL_DRAW				0x3059
#define EGL_READ				0x305A
#define EGL_CORE_NATIVE_ENGINE			0x305B
#define EGL_BACK_BUFFER				0x3084
#define EGL_SINGLE_BUFFER			0x3085
#define EGL_RENDER_BUFFER			0x3086
#define EGL_CLIENT_APIS				0x308D
#define EGL_SWAP_BEHAVIOR			0x3093
#define EGL_BUFFER_PRESERVED			0x3094
#define EGL_BUFFER_DESTROYED			0x3095
#define EGL_CONTEXT_CLIENT_VERSION		0x3098
#define EGL_CONTEXT_MAJOR_VERSION		0x3098
#define EGL_CONTEXT_MINOR_VERSION		0x30FB
#define EGL_OPENGL_ES_API			0x30A0
#define EGL_OPENGL_API				0x30A2
#define EGL_HORIZONTAL_RESOLUTION		0x3090
#define EGL_VERTICAL_RESOLUTION			0x3091
#define EGL_PIXEL_ASPECT_RATIO			0x3092
#define EGL_DISPLAY_SCALING			10000

#define EGL_GL_TEXTURE_2D_KHR			0x30B1
#define EGL_GL_RENDERBUFFER_KHR			0x30B9
#define EGL_IMAGE_PRESERVED_KHR			0x30D2
#define EGL_GL_COLORSPACE_KHR			0x309D
#define EGL_GL_COLORSPACE_SRGB_KHR		0x3089
#define EGL_GL_COLORSPACE_LINEAR_KHR		0x308A

#define EGL_SYNC_PRIOR_COMMANDS_COMPLETE	0x30F0
#define EGL_SYNC_STATUS				0x30F1
#define EGL_SIGNALED				0x30F2
#define EGL_UNSIGNALED				0x30F3
#define EGL_SYNC_FLUSH_COMMANDS_BIT		0x0001
#define EGL_TIMEOUT_EXPIRED			0x30F5
#define EGL_CONDITION_SATISFIED			0x30F6
#define EGL_SYNC_TYPE				0x30F7
#define EGL_SYNC_CONDITION			0x30F8
#define EGL_SYNC_FENCE				0x30F9
#define EGL_SYNC_REUSABLE_KHR			0x30FA

#define EGL_BUFFER_AGE_EXT			0x313D
#define EGL_NATIVE_BUFFER_ANDROID		0x3140
#define EGL_PLATFORM_ANDROID_KHR		0x3141
#define EGL_RECORDABLE_ANDROID			0x3142
#define EGL_SYNC_NATIVE_FENCE_ANDROID		0x3144
#define EGL_SYNC_NATIVE_FENCE_FD_ANDROID	0x3145
#define EGL_SYNC_NATIVE_FENCE_SIGNALED_ANDROID	0x3146
#define EGL_FRAMEBUFFER_TARGET_ANDROID		0x3147
#define EGL_PLATFORM_SURFACELESS_MESA		0x31DD
#define EGL_PROTECTED_CONTENT_EXT		0x32C0
#define EGL_CONTEXT_OPENGL_NO_ERROR_KHR		0x31B3

/* Internal shared structures between libEGL_nx2 and libGLESv2_nx2 */
#define NX2_EGL_IMG_MAGIC	0x4e5832494d473330ULL

struct nx2_gl_owner {
	uint64_t context;
	uint64_t group;
};

struct nx2_fb_cfg {
	uint32_t red_bits;
	uint32_t green_bits;
	uint32_t blue_bits;
	uint32_t alpha_bits;
	uint32_t depth_bits;
	uint32_t stencil_bits;
	uint32_t samples;
};

struct nx2_surface_fb {
	uint32_t fbo;
	uint32_t color_rb;
	uint32_t ds_rb;
	uint32_t depth_rb;
	uint32_t stencil_rb;
	uint32_t resolve_fbo;
	uint32_t resolve_tex;
	uint32_t dst_fbo;
	uint32_t dst_tex;
	uint32_t width;
	uint32_t height;
	struct nx2_fb_cfg cfg;
};

struct nx2_frame_hooks {
	int active;
	void *userdata;
	void (*begin_frame)(void *userdata);
};

enum {
	NX2_IMG_KIND_GRALLOC = 1,
	NX2_IMG_KIND_HOST = 2,
};

struct nx2_egl_image {
	uint64_t magic;
	int kind;
	uint64_t buf_id;
	int dup_fd;
	uint32_t width;
	uint32_t height;
	uint32_t format;
	struct nx2_native_buffer *nbuf;
	void *host_image;
	void *host_dpy;
	EGLBoolean (*host_destroy)(void *host_dpy, void *host_image);
	struct nx2_egl_image *next;
	unsigned refs;
};

/* Host-test injection hooks (used only when NX2_EGL_HOST_TEST is defined) */
#ifdef NX2_EGL_HOST_TEST
struct nx2_host_ops {
	void *(*get_sym)(const char *name);
	void *(*buf_image)(uint64_t id);
	void *(*buf_share_context)(void);
	unsigned (*buf_texture)(uint64_t id);
	int (*buf_gpu_begin)(uint64_t id, int write);
	int (*buf_gpu_end)(uint64_t id, int write);
	int (*buf_info_fd)(int fd, struct nx2p_gfx_buffer *out);
	int (*buf_dup_fd)(int fd);
	void (*buf_close_fd)(int fd);
};
void nx2_gles_set_host_ops(const struct nx2_host_ops *ops);
void nx2_egl_test_reset(void);
void nx2_gles_test_reset(void);
#endif

/* Internal cross-DSO API exported by libGLESv2_nx2.so */
int nx2_gles_bridge_init(void);
void nx2_gles_pin_thread(void);
void *nx2_gles_host_sym(const char *name);
void *nx2_gles_wrap_host_fn(void *host_fn);
void *nx2_gles_get_proc(const char *name);

void *nx2_gles_buf_image(uint64_t id);
void *nx2_gles_share_root(void);
/* What went wrong, on the standard error output: a program often only sees a
 * black picture. At most 40 lines for each process. */
void nx2_gles_complain(const char *what, long long number, long code);
int nx2_gles_buf_gpu_begin(uint64_t id, int write);
int nx2_gles_buf_gpu_end(uint64_t id, int write);
int nx2_gles_buf_info_fd(int fd, struct nx2p_gfx_buffer *out);
int nx2_gles_buf_dup_fd(int fd);
void nx2_gles_buf_close_fd(int fd);

int nx2_gles_register_context(void *host_ctx, void *share_ctx, int es_major);
void nx2_gles_destroy_context(void *host_ctx);
void nx2_gles_make_current(void *host_ctx);
struct nx2_gl_owner nx2_gles_current_owner(void);

int nx2_gles_create_surface_fbo(uint32_t w, uint32_t h, const struct nx2_fb_cfg *cfg, struct nx2_surface_fb *out);
int nx2_gles_resize_surface_fbo(struct nx2_surface_fb *fb, uint32_t w, uint32_t h);
void nx2_gles_drop_surface_fbo(struct nx2_gl_owner owner, const struct nx2_surface_fb *fb);
void nx2_gles_set_default_fbos(uint32_t draw_fbo, uint32_t read_fbo, uint32_t draw_w, uint32_t draw_h,
			       struct nx2_frame_hooks *hooks);
int nx2_gles_present_to_buf(const struct nx2_surface_fb *fb, uint64_t buf_id, uint32_t dst_w, uint32_t dst_h);
void nx2_gles_flush_gralloc_writes(void);
void nx2_gles_finish_gpu(void);
void nx2_gles_flush_gpu(void);

void nx2_gles_image_publish(struct nx2_egl_image *img);
int nx2_gles_image_destroy(void *img_ptr);

void nx2_gles_set_force_emulate_external(int on);
int nx2_gles_get_force_emulate_external(void);

#endif
