/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host GPU bridge for Nintendo Switch 2 (Horizon OS / NVIDIA T239 Ampere).
 *
 * Bridges guest Linux Vulkan (via libvulkan_nx2.so ICD + nx2_hostcall) directly
 * to OunceVK (libouncevk.a / libouncevk-gl.a — Mesa NVK 26.2.2 for T239) in
 * the shared process address space with zero IPC or copy overhead.
 *
 * When NX2_WITH_OUNCEVK is not enabled (e.g. minimal bring-up probe NROs) or
 * NX2_GPU=sw is requested, cleanly reports unavailable so guest rendering
 * falls back to Multi-Core LLVMpipe / Softpipe.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "nx2gpu.h"
#include "nx2diag.h"
#include "nx2host.h"
#include "../../gfx/guest/nx2_vk_policy.h"

#ifdef NX2_WITH_OUNCEVK
#include <switch.h>
#include <vulkan/vulkan.h>
#include <ouncevk/profile.h>
#ifdef NX2_WITH_OUNCEVK_GL
#include <switch2/services/gsv.h>
#include "frame_registration.h"
#include "../common/gpu_egl.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#endif

typedef void (*vk_fn_t)(void);
extern VKAPI_ATTR VkResult VKAPI_CALL vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *pSupportedVersion);
extern VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance instance, const char *pName);
extern VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetPhysicalDeviceProcAddr(VkInstance instance, const char *pName);
extern VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char *pName);
extern VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char *pName);
extern VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceVersion(uint32_t *pApiVersion);

static int gpu_ready;
static int gpu_disabled;
static struct nx2_gpu_info cached_info;

#ifdef NX2_WITH_OUNCEVK_GL
/* The SDK records the opening thread in its default platform. Create and
 * terminate the display on the same native thread, before loading guest ELF.
 * Only log the return codes of service calls made by the SDK itself. */
static int gpu_opening;

static void ensure_shader_cache_dir(void)
{
	static const char *const dirs[] = { "sdmc:/switch/NX2Phone", "sdmc:/switch/NX2Phone/shader-cache" };
	for (int i = 0; i < 2; i++)
		if (mkdir(dirs[i], 0777) && errno != EEXIST) {
			NX2_LOGW(GFX, 16305, "no shader cache: mkdir(%s) errno %d", dirs[i], errno);
			return;
		}
	setenv("MESA_SHADER_CACHE_DIR", dirs[1], 1);
	setenv("MESA_SHADER_CACHE_MAX_SIZE", "256M", 0);
}
#define TRACE_GPU(fn, args, call) \
	extern Result __real_##fn args; \
	Result __wrap_##fn args; \
	Result __wrap_##fn args { \
		Result rc = __real_##fn call; \
		if (__atomic_load_n(&gpu_opening, __ATOMIC_RELAXED)) \
			NX2_LOGI(GFX, 16311, "OunceVK " #fn " rc=%#x", rc); \
		return rc; \
	}
TRACE_GPU(nvInitialize, (void), ())
/* cpuwinOpen and nvkmd_nvgpu_native_runtime_open both request mode
 * 2 after acquiring GsvSync. The CPU window normally opens first. Save
 * the actual permitted mode even when its caller did not request it.
 * Never reinterpret a failed IPC as success, or share across generations. */
static Mutex frame_lock;
static struct nx2_frame_registration frame;
static __thread uint32_t sync_handle, sync_generation;
extern Result __real_gsvOpenSync(GsvSync *s);
extern Result __real_gsvRegisterFrame(u64 mode, u64 *out);
Result __wrap_gsvOpenSync(GsvSync *s);
Result __wrap_gsvRegisterFrame(u64 mode, u64 *out);

Result __wrap_gsvOpenSync(GsvSync *s)
{
	Result rc = __real_gsvOpenSync(s);
	sync_handle = R_SUCCEEDED(rc) ? s->s.session : 0;
	sync_generation = R_SUCCEEDED(rc) ? s->generation : 0;
	NX2_LOGI(GFX, 16316, "gsvOpenSync generation=%u rc=%#x", sync_generation, rc);
	return rc;
}

Result __wrap_gsvRegisterFrame(u64 mode, u64 *out)
{
	mutexLock(&frame_lock);
	int shared = nx2_frame_matches(&frame, sync_handle, sync_generation, mode);
	u64 permitted = 0;
	Result rc = 0;
	if (shared) {
		permitted = frame.permitted;
	} else {
		frame = (struct nx2_frame_registration){0};
		rc = __real_gsvRegisterFrame(mode, &permitted);
		if (R_SUCCEEDED(rc) && sync_handle)
			frame = (struct nx2_frame_registration){sync_handle, sync_generation, mode, permitted};
	}
	mutexUnlock(&frame_lock);
	if (R_SUCCEEDED(rc) && out)
		*out = permitted;
	sync_handle = 0;
	NX2_LOGI(GFX, 16317, "GSV frame %s generation=%u requested=%llu permitted=%llu rc=%#x",
		 shared ? "shared" : "register", sync_generation, (unsigned long long)mode,
		 (unsigned long long)permitted, rc);
	return rc;
}
TRACE_GPU(gsvOpenGpu, (GsvGpu *g), (g))
TRACE_GPU(gsvGpuOpenWorker, (GsvGpu *g, u32 slot, Event *e), (g, slot, e))
TRACE_GPU(gsvGpuRegisterClient, (GsvGpu *g, u64 name, u8 *c), (g, name, c))
TRACE_GPU(gsvGpuCreateVm, (GsvGpu *g, u32 *vm), (g, vm))
TRACE_GPU(gsvRegisterVm, (u32 vm), (vm))
#undef TRACE_GPU

#endif

static int nx2gpu_read_profile(uint64_t *execs, uint64_t *flushes, uint64_t *submit_us, uint64_t *submit_cnt)
{
	struct ouncevk_profile p;
	if (!ouncevk_profile_read(&p, false))
		return -1;
	if (execs) *execs = p.execs;
	if (flushes) *flushes = p.flushes;
	if (submit_us) *submit_us = p.timers[OUNCEVK_PROFILE_SUBMIT].total_us;
	if (submit_cnt) *submit_cnt = p.timers[OUNCEVK_PROFILE_SUBMIT].count;
	return 0;
}

int nx2h_gpu_init(void)
{
	if (gpu_disabled)
		return -1;
	if (gpu_ready)
		return 0;
	const char *env = getenv("NX2_GPU");
	if (env && !strcmp(env, "sw")) {
		gpu_disabled = 1;
		NX2_LOGI(GFX, 16301, "GPU hardware acceleration disabled by NX2_GPU=sw");
		return -1;
	}
	uint32_t ver = VK_API_VERSION_1_1;
	VkResult version_rc = vkEnumerateInstanceVersion(&ver);
	memset(&cached_info, 0, sizeof(cached_info));
	cached_info.abi_version = NX2_GPU_ABI_VERSION;
	cached_info.flags = NX2_GPU_FLAG_OUNCEVK;
	if (version_rc == VK_SUCCESS)
		cached_info.flags |= NX2_GPU_FLAG_VULKAN;
	else
		NX2_LOGW(GFX, 16318, "vkEnumerateInstanceVersion rc=%d", (int)version_rc);
#ifdef NX2_WITH_OUNCEVK_GL
	/* No EGL here: at boot the console (libounce's CPU window) holds the
	 * process's single GSV GPU session, so OunceVK's own gsvOpenGpu was
	 * refused (hardware session 37: 0x200f3, three tries, EGL 0x3001).
	 * nx2h_gpu_open() opens the display, after the framebuffer is closed. */
#endif
	cached_info.api_version = ver;
	cached_info.vendor_id = 0x10deu;   /* NVIDIA */
	cached_info.device_id = 0x0808u;   /* T239 Ampere */
	snprintf(cached_info.backend, sizeof(cached_info.backend),
#ifdef NX2_WITH_OUNCEVK_GL
		 "ouncevk-gl"
#else
		 "ouncevk"
#endif
	);
	snprintf(cached_info.device_name, sizeof(cached_info.device_name), "NVIDIA T239 (OunceVK NVK)");
	snprintf(cached_info.driver_info, sizeof(cached_info.driver_info),
		 "OunceVK NVK%s Mesa 26.2.2 (Vulkan %u.%u.%u, NX2 %s)",
#ifdef NX2_WITH_OUNCEVK_GL
		 "+GL",
#else
		 "",
#endif
		 VK_API_VERSION_MAJOR(ver), VK_API_VERSION_MINOR(ver), VK_API_VERSION_PATCH(ver),
		 NX2_VERSION);
	gpu_ready = 1;
	NX2_LOGI(GFX, 16300, "GPU registered: %s (%s), the display is not open yet", cached_info.device_name, cached_info.driver_info);
	return 0;
}

void nx2h_gpu_thread_fini(void)
{
#ifdef NX2_WITH_OUNCEVK_GL
	nx2h_egl_thread_fini();
#endif
}

void nx2h_gpu_info(struct nx2_gpu_info *out)
{
	if (!out)
		return;
	if (!gpu_ready && !gpu_disabled)
		nx2h_gpu_init();
	if (gpu_ready) {
		*out = cached_info;
#ifdef NX2_WITH_OUNCEVK_GL
		if (nx2h_egl_is_open())
			out->flags |= NX2_GPU_FLAG_EGL_GLES;
#endif
	} else {
		memset(out, 0, sizeof(*out));
		out->abi_version = NX2_GPU_ABI_VERSION;
		snprintf(out->backend, sizeof(out->backend), "none");
		snprintf(out->device_name, sizeof(out->device_name), "Software Fallback");
	}
}

/* ---- Vulkan devices of guest programs ----
 * One GPU serves them and the desktop's OpenGL. Firefox Ounce runs both on
 * this driver and console (gx/host_nx.c, vkw_create_device), and found the
 * rules: one device at a time is made or ended, 300 ms apart (five within a
 * tenth of a second lost the GPU for everybody), a few at most, and one ends
 * only when its work is done. Every step is on the card before it happens.
 * Allocation callbacks are the guest's code, which cannot run in the host's
 * context: the driver uses its own memory. */
#define GUEST_DEVICES 4
#define GUEST_DEVICE_GAP_NS 300000000ULL
static Mutex guest_vk_lock;
static int guest_vk_alive;
static u64 guest_vk_last;
static PFN_vkCreateDevice drv_create_device;
static VkDevice guest_devices[GUEST_DEVICES];

/* Lock held across both the delay and the driver call. */
static void guest_device_gap(void)
{
	u64 since = nx2h_monotonic_ns() - guest_vk_last;
	if (guest_vk_last && since < GUEST_DEVICE_GAP_NS)
		nx2h_sleep_ns(GUEST_DEVICE_GAP_NS - since);
}

static VKAPI_ATTR VkResult VKAPI_CALL guest_create_device(VkPhysicalDevice pd, const VkDeviceCreateInfo *info,
							  const VkAllocationCallbacks *alloc, VkDevice *out)
{
	(void)alloc;
	/* Also protect an old guest ICD from the disk that still honors the
	 * environment override. Never dereference guest pointers on refusal. */
	if (!nx2_vk_devices_allowed(cached_info.flags)) {
		NX2_OP(GFX, 16358, "guest vkCreateDevice blocked before driver entry (S73)");
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	mutexLock(&guest_vk_lock);
	if (guest_vk_alive >= GUEST_DEVICES) {
		NX2_LOGW(GFX, 16352, "guest Vulkan: a device refused, %d are in use", guest_vk_alive);
		mutexUnlock(&guest_vk_lock);
		return VK_ERROR_TOO_MANY_OBJECTS;
	}
	guest_device_gap();
	NX2_OP(GFX, 16350, "guest Vulkan: vkCreateDevice (%u extensions, %d in use)",
	       info ? info->enabledExtensionCount : 0, guest_vk_alive);
	nx2diag_flush(1);
	VkResult r = drv_create_device(pd, info, NULL, out);
	guest_vk_last = nx2h_monotonic_ns();
	if (r == VK_SUCCESS)
		guest_devices[guest_vk_alive++] = *out;
	/* A buffered success used to be indistinguishable from dying in the
	 * driver when the loader failed before the next probe (S73). */
	NX2_OP(GFX, 16351, "guest Vulkan: vkCreateDevice returned %d, device=%p (%d in use)",
	       r, r == VK_SUCCESS ? (void *)*out : NULL, guest_vk_alive);
	mutexUnlock(&guest_vk_lock);
	return r;
}

static VKAPI_ATTR void VKAPI_CALL guest_destroy_device(VkDevice dev, const VkAllocationCallbacks *alloc)
{
	(void)alloc;
	if (!dev)
		return;
	mutexLock(&guest_vk_lock);
	int slot = 0;
	while (slot < guest_vk_alive && guest_devices[slot] != dev)
		slot++;
	if (slot == guest_vk_alive) {
		NX2_LOGW(GFX, 16354, "guest Vulkan: refusing unknown device %p", (void *)dev);
		mutexUnlock(&guest_vk_lock);
		return;
	}
	/* Resolve on this device. A different guest can be building a dispatch
	 * table at the same time or use the instance version of DestroyDevice. */
	PFN_vkDeviceWaitIdle wait_idle = (PFN_vkDeviceWaitIdle)vkGetDeviceProcAddr(dev, "vkDeviceWaitIdle");
	PFN_vkDestroyDevice destroy = (PFN_vkDestroyDevice)vkGetDeviceProcAddr(dev, "vkDestroyDevice");
	if (!wait_idle || !destroy) {
		NX2_LOGE(GFX, 16355, "guest Vulkan: missing wait/destroy for %p, device retained", (void *)dev);
		mutexUnlock(&guest_vk_lock);
		return;
	}
	guest_device_gap();
	NX2_OP(GFX, 16353, "guest Vulkan: vkDeviceWaitIdle %p", (void *)dev);
	nx2diag_flush(1);
	VkResult idle = wait_idle(dev);
	NX2_OP(GFX, 16356, "guest Vulkan: vkDestroyDevice %p (idle %d)", (void *)dev, idle);
	nx2diag_flush(1);
	destroy(dev, NULL);
	guest_devices[slot] = guest_devices[--guest_vk_alive];
	NX2_OP(GFX, 16357, "guest Vulkan: device destroyed (%d in use)", guest_vk_alive);
	guest_vk_last = nx2h_monotonic_ns();
	mutexUnlock(&guest_vk_lock);
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL guest_device_proc(VkDevice dev, const char *name)
{
	if (!strcmp(name, "vkCreateDevice"))
		return NULL;   /* not a device-level command */
	PFN_vkVoidFunction fn = vkGetDeviceProcAddr(dev, name);
	if (fn && !strcmp(name, "vkDestroyDevice"))
		return (PFN_vkVoidFunction)guest_destroy_device;
	if (fn && !strcmp(name, "vkGetDeviceProcAddr"))
		return (PFN_vkVoidFunction)guest_device_proc;
	return fn;
}

static PFN_vkVoidFunction guest_wrap_proc(PFN_vkVoidFunction fn, const char *name)
{
	if (fn && !strcmp(name, "vkCreateDevice")) {
		/* Single built-in ICD, no per-instance driver selection. */
		mutexLock(&guest_vk_lock);
		if (!drv_create_device)
			drv_create_device = (PFN_vkCreateDevice)fn;
		mutexUnlock(&guest_vk_lock);
		return (PFN_vkVoidFunction)guest_create_device;
	}
	if (fn && !strcmp(name, "vkDestroyDevice"))
		return (PFN_vkVoidFunction)guest_destroy_device;
	if (fn && !strcmp(name, "vkGetDeviceProcAddr"))
		return (PFN_vkVoidFunction)guest_device_proc;
	return fn;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL guest_instance_proc(VkInstance inst, const char *name)
{
	return guest_wrap_proc(vk_icdGetInstanceProcAddr(inst, name), name);
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL guest_physical_proc(VkInstance inst, const char *name)
{
	return guest_wrap_proc(vk_icdGetPhysicalDeviceProcAddr(inst, name), name);
}

void nx2h_gpu_fini(void)
{
	if (!gpu_ready)
		return;
	struct ouncevk_profile p;
	if (ouncevk_profile_read(&p, false)) {
		NX2_LOGI(GFX, 16309, "OunceVK stats at exit: execs=%llu flushes=%llu submits=%llu",
			 (unsigned long long)p.execs, (unsigned long long)p.flushes,
			 (unsigned long long)p.timers[OUNCEVK_PROFILE_SUBMIT].count);
	}
#ifdef NX2_WITH_OUNCEVK_GL
	nx2h_egl_stop();
	nx2h_gpu_present_close();   /* the screen's surface and context first */
	for (;;) {
		VkDevice dev = VK_NULL_HANDLE;
		mutexLock(&guest_vk_lock);
		if (guest_vk_alive > 0)
			dev = guest_devices[0];
		mutexUnlock(&guest_vk_lock);
		if (!dev)
			break;
		guest_destroy_device(dev, NULL);
	}
	nx2h_egl_close();
#endif
	gpu_ready = 0;
}

/* gfx/buffers.c; a program without it has no buffers */
extern void *nx2h_buf_image(uint64_t id) __attribute__((weak));
extern void *nx2h_buf_share_context(void) __attribute__((weak));
extern uint32_t nx2h_buf_texture(uint64_t id) __attribute__((weak));
extern int nx2h_buf_gpu_begin(uint64_t id, int write) __attribute__((weak));
extern int nx2h_buf_gpu_end(uint64_t id, int write) __attribute__((weak));
static void *buffer_symbol(const char *name)
{
	return !strcmp(name, "nx2h_buf_image") ? (void *)nx2h_buf_image : !strcmp(name, "nx2h_buf_gpu_begin") ? (void *)nx2h_buf_gpu_begin :
	       !strcmp(name, "nx2h_buf_share_context") ? (void *)nx2h_buf_share_context :
	       !strcmp(name, "nx2h_buf_texture") ? (void *)nx2h_buf_texture :
	       !strcmp(name, "nx2h_buf_gpu_end") ? (void *)nx2h_buf_gpu_end : NULL;
}

void *nx2h_gpu_symbol(const char *name)
{
	if (!name || !*name)
		return NULL;
	if (!strncmp(name, "nx2h_buf_", 9))
		return buffer_symbol(name);
	if (!gpu_ready && nx2h_gpu_init() != 0)
		return NULL;
	if (!strcmp(name, "vk_icdNegotiateLoaderICDInterfaceVersion"))
		return (void *)vk_icdNegotiateLoaderICDInterfaceVersion;
	if (!strcmp(name, "vk_icdGetInstanceProcAddr"))
		return (void *)guest_instance_proc;
	if (!strcmp(name, "vk_icdGetPhysicalDeviceProcAddr"))
		return (void *)guest_physical_proc;
	if (!strcmp(name, "vkGetInstanceProcAddr"))
		return (void *)guest_instance_proc;
	if (!strcmp(name, "vkGetDeviceProcAddr"))
		return (void *)guest_device_proc;
	if (!strcmp(name, "nx2gpu_read_profile"))
		return (void *)nx2gpu_read_profile;
#ifdef NX2_WITH_OUNCEVK_GL
	void *f = nx2h_egl_symbol(name);
	if (f)
		return f;
#endif
	if (!strncmp(name, "vk", 2))
		return (void *)guest_instance_proc(VK_NULL_HANDLE, name);
	return NULL;
}

#ifdef NX2_WITH_OUNCEVK_GL
/* ---- the screen through OunceVK (nx2gpu.h) ----
 * As NX2Pipe (platform/switch2.cpp init_gl, 2 h on this console): default
 * EGL display, RGBA8 ES3 window config on nwindowGetDefault(), ES 3 context,
 * swap interval 1. The program's CPU-drawn frame (terminal, graphical
 * session with its overlays) is uploaded to one texture and drawn as one
 * quad. The guest's GPU contexts share the display (common/gpu_egl.c). */
static struct {
	int open, w, h, swap_errors;
	volatile int busy;
	unsigned long long frames;
	EGLSurface surf;
	EGLContext ctx;
	GLuint prog, tex, vbo;
	uint32_t *pixels;
} scr = { .surf = EGL_NO_SURFACE, .ctx = EGL_NO_CONTEXT };

static GLuint scr_shader(GLenum type, const char *src)
{
	GLuint s = glCreateShader(type);
	if (!s)
		return 0;
	glShaderSource(s, 1, &src, NULL);
	glCompileShader(s);
	GLint ok = 0;
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[200] = "";
		glGetShaderInfoLog(s, (GLsizei)sizeof(log), NULL, log);
		NX2_LOGW(GFX, 16323, "screen: %s shader: %.180s", type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
		glDeleteShader(s);
		return 0;
	}
	return s;
}

static void scr_teardown(EGLDisplay d)
{
	if (scr.ctx != EGL_NO_CONTEXT && scr.surf != EGL_NO_SURFACE && eglMakeCurrent(d, scr.surf, scr.surf, scr.ctx)) {
		if (scr.tex)
			glDeleteTextures(1, &scr.tex);
		if (scr.vbo)
			glDeleteBuffers(1, &scr.vbo);
		if (scr.prog)
			glDeleteProgram(scr.prog);
	}
	eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	if (scr.ctx != EGL_NO_CONTEXT)
		eglDestroyContext(d, scr.ctx);
	if (scr.surf != EGL_NO_SURFACE)
		eglDestroySurface(d, scr.surf);
	scr.ctx = EGL_NO_CONTEXT;
	scr.surf = EGL_NO_SURFACE;
	scr.tex = scr.vbo = scr.prog = 0;
	free(scr.pixels);
	scr.pixels = NULL;
}

int nx2h_gpu_open(void)
{
	if (!gpu_ready && nx2h_gpu_init())
		return -1;
	/* Firefox Ounce refuses EGL on compact hosts (Civ VII: 2 MiB kernel
	 * resource; the NVK swapchain ran out there). */
	if (nx2h_info()->sysres_total < (8ULL << 20)) {
		NX2_LOGI(GFX, 16320, "no GPU: kernel resource %llu KiB", (unsigned long long)(nx2h_info()->sysres_total >> 10));
		return -1;
	}
	ensure_shader_cache_dir();
	__atomic_store_n(&gpu_opening, 1, __ATOMIC_RELAXED);
	int rc = nx2h_egl_open();
	__atomic_store_n(&gpu_opening, 0, __ATOMIC_RELAXED);
	return rc;
}

int nx2h_gpu_present_open(int w, int h)
{
	if (scr.open)
		return 0;
	if (nx2h_gpu_open())
		return -1;
	uint64_t t0 = nx2h_monotonic_ns();
	EGLDisplay d = (EGLDisplay)nx2h_egl_display();
	const char *step = "nwindowSetDimensions";
	NWindow *win = nwindowGetDefault();
	Result wr = nwindowSetDimensions(win, (u32)w, (u32)h);
	if (R_FAILED(wr))
		NX2_LOGW(GFX, 16322, "screen: nwindowSetDimensions(%d, %d) rc=%#x", w, h, wr);
	eglBindAPI(EGL_OPENGL_ES_API);
	static const EGLint cfg_attr[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
					   EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
					   EGL_DEPTH_SIZE, 0, EGL_NONE };
	static const EGLint ctx_attr[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE };
	static const char vs[] =
		"#version 300 es\n"
		"layout(location = 0) in vec2 p;\n"
		"out vec2 uv;\n"
		"void main() { uv = vec2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5); gl_Position = vec4(p, 0.0, 1.0); }\n";
	static const char fs[] =
		"#version 300 es\n"
		"precision mediump float;\n"
		"in vec2 uv;\n"
		"uniform sampler2D t;\n"
		"out vec4 c;\n"
		"void main() { c = vec4(texture(t, uv).rgb, 1.0); }\n";
	static const GLfloat quad[] = { -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };
	EGLConfig cfg;
	EGLint n = 0;
	GLint linked = 0;
	step = "eglChooseConfig";
	if (!eglChooseConfig(d, cfg_attr, &cfg, 1, &n) || n < 1)
		goto fail;
	step = "eglCreateWindowSurface";
	scr.surf = eglCreateWindowSurface(d, cfg, win, NULL);
	if (scr.surf == EGL_NO_SURFACE)
		goto fail;
	step = "eglCreateContext";
	scr.ctx = eglCreateContext(d, cfg, EGL_NO_CONTEXT, ctx_attr);
	if (scr.ctx == EGL_NO_CONTEXT)
		goto fail;
	step = "eglMakeCurrent";
	if (!eglMakeCurrent(d, scr.surf, scr.surf, scr.ctx))
		goto fail;
	eglSwapInterval(d, 1);
	step = "shaders";
	GLuint v = scr_shader(GL_VERTEX_SHADER, vs), f = scr_shader(GL_FRAGMENT_SHADER, fs);
	if (v && f && (scr.prog = glCreateProgram())) {
		glAttachShader(scr.prog, v);
		glAttachShader(scr.prog, f);
		glLinkProgram(scr.prog);
		glGetProgramiv(scr.prog, GL_LINK_STATUS, &linked);
	}
	if (v)
		glDeleteShader(v);
	if (f)
		glDeleteShader(f);
	if (!linked)
		goto fail;
	glUseProgram(scr.prog);
	glUniform1i(glGetUniformLocation(scr.prog, "t"), 0);
	glGenBuffers(1, &scr.vbo);
	glBindBuffer(GL_ARRAY_BUFFER, scr.vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
	glGenTextures(1, &scr.tex);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, scr.tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glViewport(0, 0, w, h);
	glDisable(GL_BLEND);
	step = "GL setup";
	if (glGetError() != GL_NO_ERROR)
		goto fail;
	step = "pixels";
	scr.pixels = calloc((size_t)w * (size_t)h, 4);
	if (!scr.pixels)
		goto fail;
	scr.w = w;
	scr.h = h;
	scr.frames = 0;
	scr.swap_errors = 0;
	scr.open = 1;
	const char *ren = (const char *)glGetString(GL_RENDERER);
	NX2_LOGI(GFX, 16321, "screen on OunceVK EGL %dx%d in %.1f ms (renderer %s)", w, h,
		 (nx2h_monotonic_ns() - t0) / 1e6, ren ? ren : "?");
	return 0;
fail:
	NX2_LOGW(GFX, 16322, "screen: %s failed (EGL %#x, GL %#x)", step, (unsigned)eglGetError(), (unsigned)glGetError());
	scr_teardown(d);
	return -1;
}

uint32_t *nx2h_gpu_present_pixels(void)
{
	return scr.open ? scr.pixels : NULL;
}

int nx2h_gpu_present(void)
{
	if (!scr.open)
		return -1;
	EGLDisplay d = (EGLDisplay)nx2h_egl_display();
	scr.busy = 1;   /* stays set if the thread is torn out of here */
	if (eglGetCurrentContext() != scr.ctx && !eglMakeCurrent(d, scr.surf, scr.surf, scr.ctx)) {
		scr.busy = 0;
		if (scr.swap_errors++ < 5)
			NX2_LOGW(GFX, 16324, "screen: eglMakeCurrent failed (%#x)", (unsigned)eglGetError());
		return -1;
	}
	glBindTexture(GL_TEXTURE_2D, scr.tex);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, scr.w, scr.h, GL_RGBA, GL_UNSIGNED_BYTE, scr.pixels);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	EGLBoolean swapped = eglSwapBuffers(d, scr.surf);
	scr.busy = 0;
	if (!swapped) {
		if (scr.swap_errors++ < 5)
			NX2_LOGW(GFX, 16324, "screen: eglSwapBuffers failed (%#x)", (unsigned)eglGetError());
		return -1;
	}
	if (++scr.frames == 1)
		NX2_LOGI(GFX, 16325, "screen: first frame presented through OunceVK");
	return 0;
}

int nx2h_gpu_present_busy(void) { return scr.busy; }

void nx2h_gpu_present_close(void)
{
	if (!scr.open)
		return;
	scr_teardown((EGLDisplay)nx2h_egl_display());
	scr.open = 0;
	NX2_LOGI(GFX, 16326, "screen: OunceVK surface closed after %llu frames (display stays until shutdown)", scr.frames);
}
#else
int nx2h_gpu_open(void) { return -1; }
int nx2h_gpu_present_open(int w, int h) { (void)w; (void)h; return -1; }
uint32_t *nx2h_gpu_present_pixels(void) { return NULL; }
int nx2h_gpu_present(void) { return -1; }
int nx2h_gpu_present_busy(void) { return 0; }
void nx2h_gpu_present_close(void) {}
#endif

#else /* !NX2_WITH_OUNCEVK */

int nx2h_gpu_open(void) { return -1; }
int nx2h_gpu_present_open(int w, int h) { (void)w; (void)h; return -1; }
uint32_t *nx2h_gpu_present_pixels(void) { return NULL; }
int nx2h_gpu_present(void) { return -1; }
int nx2h_gpu_present_busy(void) { return 0; }
void nx2h_gpu_present_close(void) {}
int nx2h_gpu_init(void) { return -1; }
void nx2h_gpu_fini(void) {}
void nx2h_gpu_thread_fini(void) {}
void nx2h_gpu_info(struct nx2_gpu_info *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	out->abi_version = NX2_GPU_ABI_VERSION;
	snprintf(out->backend, sizeof(out->backend), "none");
	snprintf(out->device_name, sizeof(out->device_name), "OunceVK not linked (software fallback)");
}
void *nx2h_gpu_symbol(const char *name) { (void)name; return NULL; }

#endif
