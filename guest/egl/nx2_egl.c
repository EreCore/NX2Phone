/* SPDX-License-Identifier: GPL-2.0-or-later
 * Guest EGL 1.5 driver (libEGL_nx2.so) bridging native windows and /dev/nx2gfx buffers to host EGL.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "nx2_os.h"
#include "nx2_egl_abi.h"

#ifdef NX2_EGL_HOST_TEST
#define EGL_PUB(fn) drv_##fn
#define EXPORT_SYM
#else
#define EGL_PUB(fn) fn
#define EXPORT_SYM __attribute__((visibility("default")))
#endif

/* Optional kernel sw_sync UAPI for creating real sync_file FDs when available */
struct nx2_sw_sync_fence_data {
	uint32_t value;
	char name[32];
	int32_t fence;
};
#define NX2_SW_SYNC_CREATE	_IOWR('W', 0, struct nx2_sw_sync_fence_data)
#define NX2_SW_SYNC_INC		_IOW('W', 1, uint32_t)

#define DPY_MAGIC	0x4e584450u
#define SURF_MAGIC	0x4e585346u
#define CTX_MAGIC	0x4e584358u
#define SYNC_MAGIC	0x4e585359u

enum {
	SURF_PBUFFER = 1,
	SURF_WINDOW = 2,
};

enum {
	SYNC_HOST_FENCE = 1,
	SYNC_SOFT_FENCE = 2,
	SYNC_NATIVE_IMPORT = 3,
	SYNC_NATIVE_EXPORT = 4,
};

/* Host EGL function pointers (wrapped via nx2_hostcall on AArch64) */
static nx2_mutex_t egl_lock = NX2_MUTEX_INIT;
static int host_syms_ready;

static void *(*h_egl_acquire)(int *, int *);
static void (*h_egl_release)(void);
static EGLint (*h_eglGetError)(void);
static const char *(*h_eglQueryString)(EGLDisplay, EGLint);
static EGLBoolean (*h_eglGetConfigs)(EGLDisplay, EGLConfig *, EGLint, EGLint *);
static EGLBoolean (*h_eglChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
static EGLBoolean (*h_eglGetConfigAttrib)(EGLDisplay, EGLConfig, EGLint, EGLint *);
static EGLBoolean (*h_eglBindAPI)(EGLenum);
static EGLenum (*h_eglQueryAPI)(void);
static EGLContext (*h_eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
static EGLBoolean (*h_eglDestroyContext)(EGLDisplay, EGLContext);
static EGLBoolean (*h_eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
static EGLSurface (*h_eglCreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint *);
static EGLBoolean (*h_eglDestroySurface)(EGLDisplay, EGLSurface);
static EGLBoolean (*h_eglQueryContext)(EGLDisplay, EGLContext, EGLint, EGLint *);
static EGLBoolean (*h_eglWaitGL)(void);
static EGLBoolean (*h_eglWaitNative)(EGLint);
static EGLBoolean (*h_eglWaitClient)(void);
static EGLBoolean (*h_eglReleaseThread)(void);
static EGLImage (*h_eglCreateImageKHR)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLint *);
static EGLBoolean (*h_eglDestroyImageKHR)(EGLDisplay, EGLImage);
static EGLSync (*h_eglCreateSync)(EGLDisplay, EGLenum, const EGLAttrib *);
static EGLSync (*h_eglCreateSyncKHR)(EGLDisplay, EGLenum, const EGLint *);
static EGLBoolean (*h_eglDestroySync)(EGLDisplay, EGLSync);
static EGLBoolean (*h_eglDestroySyncKHR)(EGLDisplay, EGLSync);
static EGLint (*h_eglClientWaitSync)(EGLDisplay, EGLSync, EGLint, EGLTime);
static EGLint (*h_eglClientWaitSyncKHR)(EGLDisplay, EGLSync, EGLint, EGLTime);
static EGLBoolean (*h_eglWaitSync)(EGLDisplay, EGLSync, EGLint);
static EGLint (*h_eglWaitSyncKHR)(EGLDisplay, EGLSync, EGLint);
static EGLBoolean (*h_eglGetSyncAttrib)(EGLDisplay, EGLSync, EGLint, EGLAttrib *);
static EGLBoolean (*h_eglGetSyncAttribKHR)(EGLDisplay, EGLSync, EGLint, EGLint *);

static int ensure_host_syms(void)
{
	nx2_mutex_lock(&egl_lock);
	if (host_syms_ready) {
		int ok = (h_egl_acquire != NULL && h_eglChooseConfig != NULL &&
			  h_eglCreateContext != NULL && h_eglMakeCurrent != NULL);
		nx2_mutex_unlock(&egl_lock);
		return ok ? 0 : -1;
	}
	host_syms_ready = 1;
	if (nx2_gles_bridge_init() != 0) {
		nx2_mutex_unlock(&egl_lock);
		return -1;
	}
#define LOAD(var, name) do { \
	void *_hf = nx2_gles_host_sym(name); \
	var = _hf ? nx2_gles_wrap_host_fn(_hf) : NULL; \
} while (0)
	LOAD(h_egl_acquire, "nx2gpu_egl_acquire");
	LOAD(h_egl_release, "nx2gpu_egl_release");
	LOAD(h_eglGetError, "eglGetError");
	LOAD(h_eglQueryString, "eglQueryString");
	LOAD(h_eglGetConfigs, "eglGetConfigs");
	LOAD(h_eglChooseConfig, "eglChooseConfig");
	LOAD(h_eglGetConfigAttrib, "eglGetConfigAttrib");
	LOAD(h_eglBindAPI, "eglBindAPI");
	LOAD(h_eglQueryAPI, "eglQueryAPI");
	LOAD(h_eglCreateContext, "eglCreateContext");
	LOAD(h_eglDestroyContext, "eglDestroyContext");
	LOAD(h_eglMakeCurrent, "eglMakeCurrent");
	LOAD(h_eglCreatePbufferSurface, "eglCreatePbufferSurface");
	LOAD(h_eglDestroySurface, "eglDestroySurface");
	LOAD(h_eglQueryContext, "eglQueryContext");
	LOAD(h_eglWaitGL, "eglWaitGL");
	LOAD(h_eglWaitNative, "eglWaitNative");
	LOAD(h_eglWaitClient, "eglWaitClient");
	LOAD(h_eglReleaseThread, "eglReleaseThread");
	LOAD(h_eglCreateImageKHR, "eglCreateImageKHR");
	LOAD(h_eglDestroyImageKHR, "eglDestroyImageKHR");
	LOAD(h_eglCreateSync, "eglCreateSync");
	LOAD(h_eglCreateSyncKHR, "eglCreateSyncKHR");
	LOAD(h_eglDestroySync, "eglDestroySync");
	LOAD(h_eglDestroySyncKHR, "eglDestroySyncKHR");
	LOAD(h_eglClientWaitSync, "eglClientWaitSync");
	LOAD(h_eglClientWaitSyncKHR, "eglClientWaitSyncKHR");
	LOAD(h_eglWaitSync, "eglWaitSync");
	LOAD(h_eglWaitSyncKHR, "eglWaitSyncKHR");
	LOAD(h_eglGetSyncAttrib, "eglGetSyncAttrib");
	LOAD(h_eglGetSyncAttribKHR, "eglGetSyncAttribKHR");
#undef LOAD
	int ok = (h_egl_acquire != NULL && h_eglChooseConfig != NULL &&
		  h_eglCreateContext != NULL && h_eglMakeCurrent != NULL);
	nx2_mutex_unlock(&egl_lock);
	return ok ? 0 : -1;
}

/* ---- Core EGL display / context / surface / sync structures ---- */
struct nx2_egl_tls;
struct nx2_egl_context;
struct nx2_egl_surface;
struct nx2_egl_sync;

struct nx2_egl_display {
	uint32_t magic;
	void *native_dpy;
	EGLDisplay host_dpy;
	EGLConfig default_cfg;
	EGLSurface dummy_pbuf;
	int inited;
	int maj, min;
	int host_has_tex2d_img;
	int host_has_rb_img;
	int host_has_robustness;
	int host_has_no_error;
	int host_has_no_config;
	char ext_str[768];
	struct nx2_egl_context *ctxs;
	struct nx2_egl_surface *surfs;
	struct nx2_egl_sync *syncs;
};

struct nx2_egl_context {
	uint32_t magic;
	struct nx2_egl_display *dpy;
	EGLContext host_ctx;
	EGLConfig cfg;
	int es_major;
	int destroyed;
	struct nx2_egl_tls *bound_tls;
	struct nx2_egl_context *next;
};

struct nx2_egl_surface {
	uint32_t magic;
	int kind;
	struct nx2_egl_display *dpy;
	EGLConfig cfg;
	struct nx2_fb_cfg fb_cfg;
	struct nx2_surface_fb fb;
	int fb_ready;
	struct nx2_gl_owner fb_owner;
	struct nx2_frame_hooks frame_hooks;
	uint32_t width;
	uint32_t height;
	struct nx2_native_window *win;
	struct nx2_native_buffer *cur_buf;
	uint64_t cur_buf_id;
	uint32_t cur_buf_w;
	uint32_t cur_buf_h;
	int swap_interval;
	int destroyed;
	struct nx2_egl_tls *bound_tls;
	struct nx2_egl_surface *next;
};

struct nx2_egl_sync {
	uint32_t magic;
	struct nx2_egl_display *dpy;
	int kind;
	EGLenum type;
	EGLSync host_sync;
	int native_fd;
	int signaled;
	struct nx2_egl_sync *next;
};

struct nx2_egl_tls {
	EGLint err;
	EGLenum api;
	struct nx2_egl_display *cur_dpy;
	struct nx2_egl_context *cur_ctx;
	struct nx2_egl_surface *cur_draw;
	struct nx2_egl_surface *cur_read;
};

static struct nx2_egl_display dpy_pool[8];
static nx2_once_t egl_tls_once = NX2_ONCE_INIT;
static nx2_tls_key_t egl_tls_key;
static int egl_tls_ready;

static void surface_free_unlocked(struct nx2_egl_surface *s);
static void context_free_unlocked(struct nx2_egl_context *c);
static void sync_free_unlocked(struct nx2_egl_sync *sy);
static void release_thread_state(struct nx2_egl_tls *t, int call_host_release);

static void egl_tls_dtor(void *ptr)
{
	struct nx2_egl_tls *t = (struct nx2_egl_tls *)ptr;
	if (!t)
		return;
	release_thread_state(t, 1);
	free(t);
}

static void egl_tls_init(void)
{
	if (nx2_tls_create(&egl_tls_key, egl_tls_dtor) == 0)
		egl_tls_ready = 1;
}

static struct nx2_egl_tls *egl_get_tls(int create)
{
	nx2_once(&egl_tls_once, egl_tls_init);
	if (!egl_tls_ready)
		return NULL;
	struct nx2_egl_tls *t = (struct nx2_egl_tls *)nx2_tls_get(egl_tls_key);
	if (!t && create) {
		t = calloc(1, sizeof(*t));
		if (!t)
			return NULL;
		t->err = EGL_SUCCESS;
		t->api = EGL_OPENGL_ES_API;
		if (nx2_tls_set(egl_tls_key, t) != 0) {
			free(t);
			return NULL;
		}
	}
	return t;
}

static void set_err(EGLint err)
{
	struct nx2_egl_tls *t = egl_get_tls(1);
	if (t)
		t->err = err;
}

static struct nx2_egl_display *check_dpy(EGLDisplay dpy)
{
	struct nx2_egl_display *nd = (struct nx2_egl_display *)dpy;
	if (!nd || nd->magic != DPY_MAGIC) {
		set_err(EGL_BAD_DISPLAY);
		return NULL;
	}
	return nd;
}

static int ext_str_has(const char *exts, const char *name)
{
	if (!exts || !name)
		return 0;
	size_t n = strlen(name);
	const char *p = exts;
	while ((p = strstr(p, name)) != NULL) {
		int left_ok = (p == exts || p[-1] == ' ');
		int right_ok = (p[n] == '\0' || p[n] == ' ');
		if (left_ok && right_ok)
			return 1;
		p += n;
	}
	return 0;
}

static void append_ext(char *buf, size_t cap, const char *ext)
{
	size_t cur = strlen(buf);
	size_t add = strlen(ext);
	size_t need = (cur ? 1 : 0) + add + 1;
	if (cur + need > cap)
		return;
	if (cur)
		buf[cur++] = ' ';
	memcpy(buf + cur, ext, add + 1);
}

/* ---- Sync file wait / signaled FD creation (correct synchronous fence path) ---- */
static int wait_fd_ms(int fd, int timeout_ms)
{
	if (fd < 0)
		return 1;
	for (;;) {
		struct nx2_pollfd pfd = { .fd = fd, .events = NX2_POLLIN, .revents = 0 };
		int r = poll(&pfd, 1, timeout_ms);
		if (r > 0)
			return (pfd.revents & NX2_POLLNVAL) ? -1 : 1;
		if (r == 0)
			return 0;
		if (nx2_errno == NX2_EINTR || nx2_errno == NX2_EAGAIN)
			continue;
		return -1;
	}
}

static int sw_sync_fd = -2;
static uint32_t sw_sync_seq;

static int create_signaled_fence_fd(void)
{
	/* Prefer a genuine kernel sync_file via sw_sync when available in LKL, so
	 * SYNC_IOC_MERGE / SYNC_IOC_FILE_INFO also succeed on the returned FD. */
	nx2_mutex_lock(&egl_lock);
	if (sw_sync_fd == -2) {
		sw_sync_fd = open("/sys/kernel/debug/sync/sw_sync", NX2_O_RDWR | NX2_O_CLOEXEC);
		if (sw_sync_fd < 0)
			sw_sync_fd = open("/dev/sw_sync", NX2_O_RDWR | NX2_O_CLOEXEC);
	}
	if (sw_sync_fd >= 0) {
		uint32_t target = sw_sync_seq + 1;
		struct nx2_sw_sync_fence_data data;
		memset(&data, 0, sizeof(data));
		data.value = target;
		memcpy(data.name, "nx2egl", 7);
		data.fence = -1;
		if (ioctl(sw_sync_fd, NX2_SW_SYNC_CREATE, &data) == 0 && data.fence >= 0) {
			uint32_t inc = 1;
			if (ioctl(sw_sync_fd, NX2_SW_SYNC_INC, &inc) == 0) {
				sw_sync_seq = target;
				nx2_mutex_unlock(&egl_lock);
				return data.fence;
			}
			close(data.fence);
		}
	}
	nx2_mutex_unlock(&egl_lock);

	/* No other descriptor will do: the kernel takes only a sync_file for a
	 * fence and refuses the whole picture otherwise. Without one the caller
	 * is told so, and waits for the GPU itself. */
	return -1;
}

/* ---- Surface buffer acquire & FBO management ---- */
static void surface_cancel_cur_buf(struct nx2_egl_surface *s)
{
	if (!s || s->kind != SURF_WINDOW || !s->cur_buf)
		return;
	struct nx2_native_buffer *buf = s->cur_buf;
	s->cur_buf = NULL;
	s->cur_buf_id = 0;
	s->cur_buf_w = 0;
	s->cur_buf_h = 0;
	s->frame_hooks.active = 0;
	if (s->win && s->win->cancelBuffer)
		(void)s->win->cancelBuffer(s->win, buf, -1);
	else if (s->win && s->win->cancelBuffer_DEPRECATED)
		(void)s->win->cancelBuffer_DEPRECATED(s->win, buf);
}

static int surface_dequeue_buf(struct nx2_egl_surface *s)
{
	if (!s || s->kind != SURF_WINDOW || !s->win)
		return -1;
	if (s->cur_buf)
		return 0;

	struct nx2_native_buffer *buf = NULL;
	int acquire_fd = -1;
	int rc = -1;
	if (s->win->dequeueBuffer) {
		rc = s->win->dequeueBuffer(s->win, &buf, &acquire_fd);
	} else if (s->win->dequeueBuffer_DEPRECATED) {
		rc = s->win->dequeueBuffer_DEPRECATED(s->win, &buf);
	}
	if (rc != 0 || !buf) {
		if (acquire_fd >= 0)
			close(acquire_fd);
		return -1;
	}

	/* Wait for producer/compositor release fence before rendering into this buffer. */
	if (acquire_fd >= 0) {
		(void)wait_fd_ms(acquire_fd, -1);
		close(acquire_fd);
	}

	if (!buf->handle || buf->handle->numFds < 1 || buf->handle->data[0] < 0) {
		if (s->win->cancelBuffer)
			(void)s->win->cancelBuffer(s->win, buf, -1);
		return -1;
	}

	struct nx2p_gfx_buffer info;
	if (nx2_gles_buf_info_fd(buf->handle->data[0], &info) != 0 || !info.id) {
		if (s->win->cancelBuffer)
			(void)s->win->cancelBuffer(s->win, buf, -1);
		return -1;
	}

	uint32_t bw = buf->width > 0 ? (uint32_t)buf->width : info.width;
	uint32_t bh = buf->height > 0 ? (uint32_t)buf->height : info.height;
	if (!bw) bw = 1;
	if (!bh) bh = 1;

	s->cur_buf = buf;
	s->cur_buf_id = info.id;
	s->cur_buf_w = bw;
	s->cur_buf_h = bh;
	s->width = bw;
	s->height = bh;
	return 0;
}

static int surface_ensure_fbo(struct nx2_egl_surface *s)
{
	if (!s)
		return -1;
	if (s->kind == SURF_WINDOW && !s->cur_buf) {
		if (surface_dequeue_buf(s) != 0)
			return -1;
	}

	uint32_t want_w = s->width ? s->width : 1;
	uint32_t want_h = s->height ? s->height : 1;
	struct nx2_gl_owner cur_owner = nx2_gles_current_owner();
	if (!cur_owner.context)
		return -1;

	/* FBO handles are per-context; recreate cleanly if this surface moved to another context. */
	if (s->fb_ready && s->fb_owner.context != cur_owner.context) {
		nx2_gles_drop_surface_fbo(s->fb_owner, &s->fb);
		memset(&s->fb, 0, sizeof(s->fb));
		s->fb_ready = 0;
	}

	if (!s->fb_ready) {
		if (nx2_gles_create_surface_fbo(want_w, want_h, &s->fb_cfg, &s->fb) != 0)
			return -1;
		s->fb_owner = cur_owner;
		s->fb_ready = 1;
	} else if (s->fb.width != want_w || s->fb.height != want_h) {
		if (nx2_gles_resize_surface_fbo(&s->fb, want_w, want_h) != 0)
			return -1;
	}
	return 0;
}

static void surface_begin_frame_cb(void *userdata)
{
	struct nx2_egl_surface *s = (struct nx2_egl_surface *)userdata;
	if (!s || s->magic != SURF_MAGIC || s->destroyed)
		return;
	if (surface_ensure_fbo(s) == 0) {
		struct nx2_egl_tls *t = egl_get_tls(0);
		struct nx2_egl_surface *rd = (t && t->cur_read) ? t->cur_read : s;
		nx2_gles_set_default_fbos(s->fb.fbo, rd->fb_ready ? rd->fb.fbo : s->fb.fbo,
					  s->width, s->height, &s->frame_hooks);
	}
}

static void surface_unlink_locked(struct nx2_egl_display *nd, struct nx2_egl_surface *s)
{
	if (!nd || !s)
		return;
	struct nx2_egl_surface **it = &nd->surfs;
	while (*it && *it != s)
		it = &(*it)->next;
	if (*it == s)
		*it = s->next;
	s->next = NULL;
}

static void surface_free_unlocked(struct nx2_egl_surface *s)
{
	if (!s)
		return;
	surface_cancel_cur_buf(s);
	if (s->fb_ready) {
		nx2_gles_drop_surface_fbo(s->fb_owner, &s->fb);
		s->fb_ready = 0;
	}
	if (s->win && s->win->common.decRef)
		s->win->common.decRef(&s->win->common);
	s->win = NULL;
	s->magic = 0;
	free(s);
}

static void context_unlink_locked(struct nx2_egl_display *nd, struct nx2_egl_context *c)
{
	if (!nd || !c)
		return;
	struct nx2_egl_context **it = &nd->ctxs;
	while (*it && *it != c)
		it = &(*it)->next;
	if (*it == c)
		*it = c->next;
	c->next = NULL;
}

static void context_free_unlocked(struct nx2_egl_context *c)
{
	if (!c)
		return;
	if (c->host_ctx) {
		if (h_eglDestroyContext && c->dpy && c->dpy->host_dpy)
			(void)h_eglDestroyContext(c->dpy->host_dpy, c->host_ctx);
		nx2_gles_destroy_context(c->host_ctx);
		c->host_ctx = EGL_NO_CONTEXT;
	}
	c->magic = 0;
	free(c);
}

static void sync_unlink_locked(struct nx2_egl_display *nd, struct nx2_egl_sync *sy)
{
	if (!nd || !sy)
		return;
	struct nx2_egl_sync **it = &nd->syncs;
	while (*it && *it != sy)
		it = &(*it)->next;
	if (*it == sy)
		*it = sy->next;
	sy->next = NULL;
}

static void sync_free_unlocked(struct nx2_egl_sync *sy)
{
	if (!sy)
		return;
	if (sy->host_sync && sy->dpy && sy->dpy->host_dpy) {
		if (h_eglDestroySync)
			(void)h_eglDestroySync(sy->dpy->host_dpy, sy->host_sync);
		else if (h_eglDestroySyncKHR)
			(void)h_eglDestroySyncKHR(sy->dpy->host_dpy, sy->host_sync);
	}
	if (sy->native_fd >= 0) {
		close(sy->native_fd);
		sy->native_fd = -1;
	}
	sy->magic = 0;
	free(sy);
}

static void release_thread_state(struct nx2_egl_tls *t, int call_host_release)
{
	if (!t)
		return;
	if (t->cur_ctx)
		nx2_gles_flush_gralloc_writes();

	struct nx2_egl_display *nd = t->cur_dpy;
	struct nx2_egl_context *old_ctx = t->cur_ctx;
	struct nx2_egl_surface *old_draw = t->cur_draw;
	struct nx2_egl_surface *old_read = t->cur_read;

	if (old_ctx && nd && nd->host_dpy && h_eglMakeCurrent)
		(void)h_eglMakeCurrent(nd->host_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	nx2_gles_set_default_fbos(0, 0, 0, 0, NULL);
	nx2_gles_make_current(NULL);

	struct nx2_egl_context *free_ctx = NULL;
	struct nx2_egl_surface *free_draw = NULL;
	struct nx2_egl_surface *free_read = NULL;

	nx2_mutex_lock(&egl_lock);
	if (old_ctx && old_ctx->bound_tls == t) {
		old_ctx->bound_tls = NULL;
		if (old_ctx->destroyed) {
			context_unlink_locked(old_ctx->dpy, old_ctx);
			free_ctx = old_ctx;
		}
	}
	if (old_draw && old_draw->bound_tls == t) {
		old_draw->bound_tls = NULL;
		if (old_draw->destroyed) {
			surface_unlink_locked(old_draw->dpy, old_draw);
			free_draw = old_draw;
		}
	}
	if (old_read && old_read != old_draw && old_read->bound_tls == t) {
		old_read->bound_tls = NULL;
		if (old_read->destroyed) {
			surface_unlink_locked(old_read->dpy, old_read);
			free_read = old_read;
		}
	}
	t->cur_dpy = NULL;
	t->cur_ctx = NULL;
	t->cur_draw = NULL;
	t->cur_read = NULL;
	nx2_mutex_unlock(&egl_lock);

	if (free_draw)
		surface_free_unlocked(free_draw);
	if (free_read)
		surface_free_unlocked(free_read);
	if (free_ctx)
		context_free_unlocked(free_ctx);

	if (call_host_release && h_eglReleaseThread)
		(void)h_eglReleaseThread();
}

/* ---- Standard EGL 1.5 API ---- */
EXPORT_SYM EGLint EGL_PUB(eglGetError)(void)
{
	struct nx2_egl_tls *t = egl_get_tls(0);
	EGLint e = t ? t->err : EGL_SUCCESS;
	if (t)
		t->err = EGL_SUCCESS;
	if (e == EGL_SUCCESS && h_eglGetError)
		return h_eglGetError();
	return e;
}

static EGLDisplay get_or_alloc_display(void *native_dpy)
{
	if (ensure_host_syms() != 0) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_NO_DISPLAY;
	}
	nx2_mutex_lock(&egl_lock);
	for (size_t i = 0; i < sizeof(dpy_pool) / sizeof(dpy_pool[0]); i++) {
		if (dpy_pool[i].magic == DPY_MAGIC && dpy_pool[i].native_dpy == native_dpy) {
			nx2_mutex_unlock(&egl_lock);
			set_err(EGL_SUCCESS);
			return (EGLDisplay)&dpy_pool[i];
		}
	}
	for (size_t i = 0; i < sizeof(dpy_pool) / sizeof(dpy_pool[0]); i++) {
		if (dpy_pool[i].magic != DPY_MAGIC) {
			memset(&dpy_pool[i], 0, sizeof(dpy_pool[i]));
			dpy_pool[i].magic = DPY_MAGIC;
			dpy_pool[i].native_dpy = native_dpy;
			nx2_mutex_unlock(&egl_lock);
			set_err(EGL_SUCCESS);
			return (EGLDisplay)&dpy_pool[i];
		}
	}
	nx2_mutex_unlock(&egl_lock);
	set_err(EGL_BAD_ALLOC);
	return EGL_NO_DISPLAY;
}

EXPORT_SYM EGLDisplay EGL_PUB(eglGetDisplay)(void *display_id)
{
	return get_or_alloc_display(display_id);
}

EXPORT_SYM EGLDisplay EGL_PUB(eglGetPlatformDisplay)(EGLenum platform, void *native_display,
						     const EGLAttrib *attrib_list)
{
	(void)attrib_list;
	if (platform != EGL_PLATFORM_ANDROID_KHR && platform != EGL_PLATFORM_SURFACELESS_MESA) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_NO_DISPLAY;
	}
	return get_or_alloc_display(native_display);
}

static void build_display_extensions(struct nx2_egl_display *nd)
{
	const char *hexts = h_eglQueryString ? h_eglQueryString(nd->host_dpy, EGL_EXTENSIONS) : "";
	nd->host_has_tex2d_img = ext_str_has(hexts, "EGL_KHR_gl_texture_2D_image") && h_eglCreateImageKHR != NULL;
	nd->host_has_rb_img = ext_str_has(hexts, "EGL_KHR_gl_renderbuffer_image") && h_eglCreateImageKHR != NULL;
	nd->host_has_robustness = ext_str_has(hexts, "EGL_EXT_create_context_robustness");
	nd->host_has_no_error = ext_str_has(hexts, "EGL_KHR_create_context_no_error");
	nd->host_has_no_config = ext_str_has(hexts, "EGL_KHR_no_config_context") ||
				 ext_str_has(hexts, "EGL_MESA_configless_context");

	nd->ext_str[0] = '\0';
	/* Only advertise extensions genuinely implemented by this driver or verified on host. */
	append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_KHR_image");
	append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_KHR_image_base");
	append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_ANDROID_image_native_buffer");
	append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_ANDROID_recordable");
	append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_ANDROID_framebuffer_target");
	append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_KHR_swap_buffers_with_damage");
	append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_KHR_create_context");
	append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_KHR_surfaceless_context");
	append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_KHR_no_config_context");
	append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_KHR_fence_sync");
	append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_KHR_wait_sync");
	append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_ANDROID_native_fence_sync");
	append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_KHR_get_all_proc_addresses");
	if (nd->host_has_tex2d_img)
		append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_KHR_gl_texture_2D_image");
	if (nd->host_has_rb_img)
		append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_KHR_gl_renderbuffer_image");
	if (nd->host_has_robustness)
		append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_EXT_create_context_robustness");
	if (nd->host_has_no_error)
		append_ext(nd->ext_str, sizeof(nd->ext_str), "EGL_KHR_create_context_no_error");
}

EXPORT_SYM EGLBoolean EGL_PUB(eglInitialize)(EGLDisplay dpy, EGLint *major, EGLint *minor)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd)
		return EGL_FALSE;
	nx2_mutex_lock(&egl_lock);
	if (!nd->inited) {
		int maj = 1, min = 5;
		EGLDisplay hd = h_egl_acquire(&maj, &min);
		if (!hd) {
			nx2_mutex_unlock(&egl_lock);
			set_err(EGL_NOT_INITIALIZED);
			return EGL_FALSE;
		}
		nd->host_dpy = hd;
		nd->maj = 1;
		nd->min = 5;
		nd->default_cfg = NULL;
		nd->dummy_pbuf = EGL_NO_SURFACE;
		static const EGLint dflt[] = {
			EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
			EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
			EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
			EGL_NONE
		};
		EGLint n = 0;
		if (!h_eglChooseConfig(hd, dflt, &nd->default_cfg, 1, &n) || n < 1) {
			static const EGLint any_es2[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
			(void)h_eglChooseConfig(hd, any_es2, &nd->default_cfg, 1, &n);
		}
		build_display_extensions(nd);
		nd->inited = 1;
	}
	if (major) *major = nd->maj;
	if (minor) *minor = nd->min;
	nx2_mutex_unlock(&egl_lock);
	set_err(EGL_SUCCESS);
	return EGL_TRUE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglTerminate)(EGLDisplay dpy)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd)
		return EGL_FALSE;

	struct nx2_egl_surface *surfs_to_free = NULL;
	struct nx2_egl_context *ctxs_to_free = NULL;
	struct nx2_egl_sync *syncs_to_free = NULL;
	EGLSurface dummy = EGL_NO_SURFACE;
	EGLDisplay hd = EGL_NO_DISPLAY;
	int was_inited = 0;

	nx2_mutex_lock(&egl_lock);
	if (nd->inited) {
		was_inited = 1;
		hd = nd->host_dpy;
		dummy = nd->dummy_pbuf;
		nd->dummy_pbuf = EGL_NO_SURFACE;
		nd->default_cfg = NULL;
		nd->inited = 0;

		/* Free unbound objects immediately; defer currently-bound objects until unbound. */
		struct nx2_egl_sync *sy = nd->syncs;
		nd->syncs = NULL;
		syncs_to_free = sy;

		struct nx2_egl_surface **sp = &nd->surfs;
		while (*sp) {
			struct nx2_egl_surface *s = *sp;
			s->destroyed = 1;
			if (!s->bound_tls) {
				*sp = s->next;
				s->next = surfs_to_free;
				surfs_to_free = s;
			} else {
				sp = &s->next;
			}
		}

		struct nx2_egl_context **cp = &nd->ctxs;
		while (*cp) {
			struct nx2_egl_context *c = *cp;
			c->destroyed = 1;
			if (!c->bound_tls) {
				*cp = c->next;
				c->next = ctxs_to_free;
				ctxs_to_free = c;
			} else {
				cp = &c->next;
			}
		}
	}
	nx2_mutex_unlock(&egl_lock);

	while (syncs_to_free) {
		struct nx2_egl_sync *next = syncs_to_free->next;
		sync_free_unlocked(syncs_to_free);
		syncs_to_free = next;
	}
	while (surfs_to_free) {
		struct nx2_egl_surface *next = surfs_to_free->next;
		surface_free_unlocked(surfs_to_free);
		surfs_to_free = next;
	}
	while (ctxs_to_free) {
		struct nx2_egl_context *next = ctxs_to_free->next;
		context_free_unlocked(ctxs_to_free);
		ctxs_to_free = next;
	}
	if (was_inited) {
		if (dummy != EGL_NO_SURFACE && h_eglDestroySurface && hd != EGL_NO_DISPLAY)
			(void)h_eglDestroySurface(hd, dummy);
		if (h_egl_release)
			h_egl_release();
	}
	set_err(EGL_SUCCESS);
	return EGL_TRUE;
}

EXPORT_SYM const char *EGL_PUB(eglQueryString)(EGLDisplay dpy, EGLint name)
{
	if (dpy == EGL_NO_DISPLAY) {
		if (name == EGL_EXTENSIONS) {
			set_err(EGL_SUCCESS);
			return "EGL_EXT_client_extensions EGL_KHR_platform_android "
			       "EGL_MESA_platform_surfaceless EGL_KHR_client_get_all_proc_addresses";
		}
		if (name == EGL_VERSION) {
			set_err(EGL_SUCCESS);
			return "1.5 NX2Phone";
		}
		set_err(EGL_BAD_DISPLAY);
		return NULL;
	}
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd) {
		set_err(EGL_BAD_DISPLAY);
		return NULL;
	}
	if (!nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return NULL;
	}
	set_err(EGL_SUCCESS);
	switch (name) {
	case EGL_VENDOR:
		return "NX2Phone OunceVK-GL";
	case EGL_VERSION:
		return "1.5 NX2Phone";
	case EGL_CLIENT_APIS:
		return "OpenGL_ES";
	case EGL_EXTENSIONS:
		return nd->ext_str;
	default:
		set_err(EGL_BAD_PARAMETER);
		return NULL;
	}
}

static EGLint visual_id_for_config(struct nx2_egl_display *nd, EGLConfig cfg)
{
	EGLint r = 8, g = 8, b = 8, a = 8;
	if (h_eglGetConfigAttrib && cfg) {
		(void)h_eglGetConfigAttrib(nd->host_dpy, cfg, EGL_RED_SIZE, &r);
		(void)h_eglGetConfigAttrib(nd->host_dpy, cfg, EGL_GREEN_SIZE, &g);
		(void)h_eglGetConfigAttrib(nd->host_dpy, cfg, EGL_BLUE_SIZE, &b);
		(void)h_eglGetConfigAttrib(nd->host_dpy, cfg, EGL_ALPHA_SIZE, &a);
	}
	if (r == 5 && g == 6 && b == 5)
		return NX2P_FMT_RGB_565;
	if (r == 10 && g == 10 && b == 10)
		return NX2P_FMT_RGBA_1010102;
	if (r == 8 && g == 0 && b == 0 && a == 0)
		return NX2P_FMT_R_8;
	return a > 0 ? NX2P_FMT_RGBA_8888 : NX2P_FMT_RGBX_8888;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglGetConfigs)(EGLDisplay dpy, EGLConfig *configs, EGLint config_size,
					     EGLint *num_config)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	if (!num_config) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_FALSE;
	}
	return h_eglGetConfigs ? h_eglGetConfigs(nd->host_dpy, configs, config_size, num_config) : EGL_FALSE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglChooseConfig)(EGLDisplay dpy, const EGLint *attrib_list,
					       EGLConfig *configs, EGLint config_size, EGLint *num_config)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	if (!num_config) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_FALSE;
	}

	EGLint filt[128];
	int out = 0;
	int want_visual = 0;
	EGLint req_visual = 0;

	if (attrib_list) {
		for (int i = 0; attrib_list[i] != EGL_NONE && out < 124; i += 2) {
			EGLint k = attrib_list[i];
			EGLint v = attrib_list[i + 1];
			if (k == EGL_SURFACE_TYPE && v != EGL_DONT_CARE) {
				/* Preserved swap behavior is honestly not supported: return 0 configs
				 * so HWUI cleanly falls back to SwapBehavior::Discard. */
				if (v & EGL_SWAP_BEHAVIOR_PRESERVED_BIT) {
					*num_config = 0;
					set_err(EGL_SUCCESS);
					return EGL_TRUE;
				}
				if (v & EGL_WINDOW_BIT)
					v = (v & ~EGL_WINDOW_BIT) | EGL_PBUFFER_BIT;
			} else if (k == EGL_RECORDABLE_ANDROID || k == EGL_FRAMEBUFFER_TARGET_ANDROID) {
				if (v == EGL_FALSE) {
					*num_config = 0;
					set_err(EGL_SUCCESS);
					return EGL_TRUE;
				}
				continue;
			} else if (k == EGL_NATIVE_VISUAL_ID && v != EGL_DONT_CARE) {
				want_visual = 1;
				req_visual = v;
				continue;
			}
			filt[out++] = k;
			filt[out++] = v;
		}
	}
	filt[out] = EGL_NONE;

	if (!want_visual)
		return h_eglChooseConfig(nd->host_dpy, filt, configs, config_size, num_config);

	EGLint total = 0;
	if (!h_eglChooseConfig(nd->host_dpy, filt, NULL, 0, &total))
		return EGL_FALSE;
	if (total <= 0) {
		*num_config = 0;
		return EGL_TRUE;
	}
	EGLConfig *all = calloc((size_t)total, sizeof(*all));
	if (!all) {
		set_err(EGL_BAD_ALLOC);
		return EGL_FALSE;
	}
	EGLint got = 0;
	if (!h_eglChooseConfig(nd->host_dpy, filt, all, total, &got)) {
		free(all);
		return EGL_FALSE;
	}
	EGLint matched = 0;
	for (EGLint i = 0; i < got; i++) {
		if (visual_id_for_config(nd, all[i]) == req_visual) {
			if (configs && matched < config_size)
				configs[matched] = all[i];
			matched++;
		}
	}
	free(all);
	*num_config = (configs && matched > config_size) ? config_size : matched;
	set_err(EGL_SUCCESS);
	return EGL_TRUE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglGetConfigAttrib)(EGLDisplay dpy, EGLConfig config,
						  EGLint attribute, EGLint *value)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	if (!value) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_FALSE;
	}
	if (attribute == EGL_NATIVE_VISUAL_ID) {
		*value = visual_id_for_config(nd, config);
		set_err(EGL_SUCCESS);
		return EGL_TRUE;
	}
	if (attribute == EGL_RECORDABLE_ANDROID || attribute == EGL_FRAMEBUFFER_TARGET_ANDROID) {
		*value = EGL_TRUE;
		set_err(EGL_SUCCESS);
		return EGL_TRUE;
	}
	if (!h_eglGetConfigAttrib)
		return EGL_FALSE;
	EGLBoolean ok = h_eglGetConfigAttrib(nd->host_dpy, config, attribute, value);
	if (ok && attribute == EGL_SURFACE_TYPE) {
		*value = (*value | EGL_WINDOW_BIT | EGL_PBUFFER_BIT) & ~EGL_SWAP_BEHAVIOR_PRESERVED_BIT;
	}
	return ok;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglBindAPI)(EGLenum api)
{
	if (api != EGL_OPENGL_ES_API) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_FALSE;
	}
	if (ensure_host_syms() != 0) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	struct nx2_egl_tls *t = egl_get_tls(1);
	if (t)
		t->api = api;
	return h_eglBindAPI ? h_eglBindAPI(api) : EGL_TRUE;
}

EXPORT_SYM EGLenum EGL_PUB(eglQueryAPI)(void)
{
	struct nx2_egl_tls *t = egl_get_tls(0);
	if (t)
		return t->api;
	if (ensure_host_syms() == 0 && h_eglQueryAPI)
		return h_eglQueryAPI();
	return EGL_OPENGL_ES_API;
}

EXPORT_SYM EGLContext EGL_PUB(eglCreateContext)(EGLDisplay dpy, EGLConfig config,
						EGLContext share_context, const EGLint *attrib_list)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_NO_CONTEXT;
	}

	EGLContext host_share = EGL_NO_CONTEXT;
	if (share_context != EGL_NO_CONTEXT) {
		struct nx2_egl_context *sc = (struct nx2_egl_context *)share_context;
		if (sc->magic != CTX_MAGIC || sc->dpy != nd || sc->destroyed) {
			set_err(EGL_BAD_CONTEXT);
			return EGL_NO_CONTEXT;
		}
		host_share = sc->host_ctx;
	}
	/* Without EGLImage the host's own context leads one group for all. What the
	 * program knows of groups stays as it asked for (nx2_gles_register_context). */
	EGLContext group_of = host_share;
	if (host_share == EGL_NO_CONTEXT)
		host_share = (EGLContext)nx2_gles_share_root();

	int es_major = 1;
	if (attrib_list) {
		for (int i = 0; attrib_list[i] != EGL_NONE; i += 2) {
			if (attrib_list[i] == EGL_CONTEXT_CLIENT_VERSION)
				es_major = attrib_list[i + 1];
		}
	}

	EGLConfig host_cfg = config;
	if (host_cfg == EGL_NO_CONFIG_KHR && !nd->host_has_no_config)
		host_cfg = nd->default_cfg;

	/* Contexts share only if all of them behave the same at a reset of the
	 * GPU. The one that all share with has no such wish, and Chromium's got
	 * no context at all. A reset would end the game here anyway. */
	enum { MOST = 32, RESET_EXT = 0x3138, RESET_KHR = 0x31bd };
	EGLint own[MOST + 1] = { EGL_NONE };
	const EGLint *attribs = attrib_list;
	for (int i = 0, n = 0; attrib_list && attrib_list[i] != EGL_NONE; i += 2) {
		if (n + 2 > MOST) {
			attribs = attrib_list;
			break;
		}
		if (attrib_list[i] == RESET_EXT || attrib_list[i] == RESET_KHR)
			continue;
		own[n++] = attrib_list[i];
		own[n++] = attrib_list[i + 1];
		own[n] = EGL_NONE;
		attribs = own;
	}

	EGLContext hctx = h_eglCreateContext(nd->host_dpy, host_cfg, host_share, attribs);
	if (hctx == EGL_NO_CONTEXT && config == EGL_NO_CONFIG_KHR && nd->default_cfg && host_cfg != nd->default_cfg)
		hctx = h_eglCreateContext(nd->host_dpy, nd->default_cfg, host_share, attribs);
	if (hctx == EGL_NO_CONTEXT) {
		const EGLint why = h_eglGetError ? h_eglGetError() : EGL_BAD_ALLOC;
		nx2_gles_complain("no context, version", es_major, (long)why);
		set_err(why == EGL_SUCCESS ? EGL_BAD_ALLOC : why);
		return EGL_NO_CONTEXT;
	}

	if (nx2_gles_register_context(hctx, group_of, es_major) != 0) {
		(void)h_eglDestroyContext(nd->host_dpy, hctx);
		set_err(EGL_BAD_ALLOC);
		return EGL_NO_CONTEXT;
	}

	struct nx2_egl_context *ctx = calloc(1, sizeof(*ctx));
	if (!ctx) {
		(void)h_eglDestroyContext(nd->host_dpy, hctx);
		nx2_gles_destroy_context(hctx);
		set_err(EGL_BAD_ALLOC);
		return EGL_NO_CONTEXT;
	}
	ctx->magic = CTX_MAGIC;
	ctx->dpy = nd;
	ctx->host_ctx = hctx;
	ctx->cfg = config;
	ctx->es_major = es_major;

	nx2_mutex_lock(&egl_lock);
	ctx->next = nd->ctxs;
	nd->ctxs = ctx;
	nx2_mutex_unlock(&egl_lock);

	set_err(EGL_SUCCESS);
	return (EGLContext)ctx;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglDestroyContext)(EGLDisplay dpy, EGLContext ctx_handle)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	struct nx2_egl_context *c = (struct nx2_egl_context *)ctx_handle;
	if (!c || c->magic != CTX_MAGIC || c->dpy != nd || c->destroyed) {
		set_err(EGL_BAD_CONTEXT);
		return EGL_FALSE;
	}

	int free_now = 0;
	nx2_mutex_lock(&egl_lock);
	c->destroyed = 1;
	if (!c->bound_tls) {
		context_unlink_locked(nd, c);
		free_now = 1;
	}
	nx2_mutex_unlock(&egl_lock);

	if (free_now)
		context_free_unlocked(c);
	set_err(EGL_SUCCESS);
	return EGL_TRUE;
}

static void read_fb_cfg(struct nx2_egl_display *nd, EGLConfig config, struct nx2_fb_cfg *out)
{
	memset(out, 0, sizeof(*out));
	out->red_bits = 8;
	out->green_bits = 8;
	out->blue_bits = 8;
	out->alpha_bits = 8;
	if (!config || !h_eglGetConfigAttrib)
		return;
	EGLint v = 0;
	if (h_eglGetConfigAttrib(nd->host_dpy, config, EGL_RED_SIZE, &v)) out->red_bits = (uint32_t)v;
	if (h_eglGetConfigAttrib(nd->host_dpy, config, EGL_GREEN_SIZE, &v)) out->green_bits = (uint32_t)v;
	if (h_eglGetConfigAttrib(nd->host_dpy, config, EGL_BLUE_SIZE, &v)) out->blue_bits = (uint32_t)v;
	if (h_eglGetConfigAttrib(nd->host_dpy, config, EGL_ALPHA_SIZE, &v)) out->alpha_bits = (uint32_t)v;
	if (h_eglGetConfigAttrib(nd->host_dpy, config, EGL_DEPTH_SIZE, &v) && v > 0) out->depth_bits = (uint32_t)v;
	if (h_eglGetConfigAttrib(nd->host_dpy, config, EGL_STENCIL_SIZE, &v) && v > 0) out->stencil_bits = (uint32_t)v;
	if (h_eglGetConfigAttrib(nd->host_dpy, config, EGL_SAMPLES, &v) && v > 1) out->samples = (uint32_t)v;
}

static int parse_window_attribs(const void *attrib_list, int narrow)
{
	if (!attrib_list)
		return 0;
	for (size_t i = 0; ; i += 2) {
		EGLAttrib k = narrow ? ((const EGLint *)attrib_list)[i] : ((const EGLAttrib *)attrib_list)[i];
		if (k == EGL_NONE)
			break;
		EGLAttrib v = narrow ? ((const EGLint *)attrib_list)[i + 1] : ((const EGLAttrib *)attrib_list)[i + 1];
		switch (k) {
		case EGL_RENDER_BUFFER:
			if (v != EGL_BACK_BUFFER && v != EGL_SINGLE_BUFFER)
				return -1;
			break;
		case EGL_GL_COLORSPACE_KHR:
			if (v != EGL_GL_COLORSPACE_LINEAR_KHR)
				return -1;
			break;
		case EGL_WIDTH:
		case EGL_HEIGHT:
			break;
		default:
			return -1;
		}
	}
	return 0;
}

static EGLSurface create_window_surface_common(EGLDisplay dpy, EGLConfig config, void *win_ptr,
					       const void *attrib_list, int narrow)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_NO_SURFACE;
	}
	struct nx2_native_window *win = (struct nx2_native_window *)win_ptr;
	if (!win || (uint32_t)win->common.magic != NX2_WIN_MAGIC) {
		set_err(EGL_BAD_NATIVE_WINDOW);
		return EGL_NO_SURFACE;
	}
	if (parse_window_attribs(attrib_list, narrow) != 0) {
		set_err(EGL_BAD_ATTRIBUTE);
		return EGL_NO_SURFACE;
	}

	struct nx2_egl_surface *s = calloc(1, sizeof(*s));
	if (!s) {
		set_err(EGL_BAD_ALLOC);
		return EGL_NO_SURFACE;
	}
	s->magic = SURF_MAGIC;
	s->kind = SURF_WINDOW;
	s->dpy = nd;
	s->cfg = config;
	s->win = win;
	s->swap_interval = 1;
	s->frame_hooks.userdata = s;
	s->frame_hooks.begin_frame = surface_begin_frame_cb;
	read_fb_cfg(nd, config, &s->fb_cfg);

	if (win->common.incRef)
		win->common.incRef(&win->common);

	/* Inform Gralloc/BufferQueue that EGL renders into and samples from these buffers. */
	if (win->perform) {
		uint64_t usage = NX2_USAGE_GPU_FRAMEBUFFER | NX2_USAGE_GPU_SAMPLED_IMAGE;
		if (win->perform(win, NX2_WIN_OP_SET_USAGE64, usage) != 0)
			(void)win->perform(win, NX2_WIN_OP_SET_USAGE, (int)usage);
	}

	int w = 0, h = 0;
	if (win->query) {
		if (win->query(win, NX2_WIN_Q_WIDTH, &w) != 0 || w <= 0)
			(void)win->query(win, NX2_WIN_Q_DEFAULT_WIDTH, &w);
		if (win->query(win, NX2_WIN_Q_HEIGHT, &h) != 0 || h <= 0)
			(void)win->query(win, NX2_WIN_Q_DEFAULT_HEIGHT, &h);
	}
	s->width = w > 0 ? (uint32_t)w : 1;
	s->height = h > 0 ? (uint32_t)h : 1;

	nx2_mutex_lock(&egl_lock);
	s->next = nd->surfs;
	nd->surfs = s;
	nx2_mutex_unlock(&egl_lock);

	set_err(EGL_SUCCESS);
	return (EGLSurface)s;
}

EXPORT_SYM EGLSurface EGL_PUB(eglCreateWindowSurface)(EGLDisplay dpy, EGLConfig config, void *win,
						      const EGLint *attrib_list)
{
	return create_window_surface_common(dpy, config, win, attrib_list, 1);
}

EXPORT_SYM EGLSurface EGL_PUB(eglCreatePlatformWindowSurface)(EGLDisplay dpy, EGLConfig config,
							      void *native_window,
							      const EGLAttrib *attrib_list)
{
	return create_window_surface_common(dpy, config, native_window, attrib_list, 0);
}

EXPORT_SYM EGLSurface EGL_PUB(eglCreatePlatformWindowSurfaceEXT)(EGLDisplay dpy, EGLConfig config,
								 void *native_window,
								 const EGLint *attrib_list)
{
	return create_window_surface_common(dpy, config, native_window, attrib_list, 1);
}

EXPORT_SYM EGLSurface EGL_PUB(eglCreatePixmapSurface)(EGLDisplay dpy, EGLConfig config, void *pixmap,
						      const EGLint *attrib_list)
{
	(void)config; (void)pixmap; (void)attrib_list;
	(void)check_dpy(dpy);
	set_err(EGL_BAD_PARAMETER);
	return EGL_NO_SURFACE;
}

EXPORT_SYM EGLSurface EGL_PUB(eglCreatePlatformPixmapSurface)(EGLDisplay dpy, EGLConfig config,
							      void *native_pixmap,
							      const EGLAttrib *attrib_list)
{
	(void)config; (void)native_pixmap; (void)attrib_list;
	(void)check_dpy(dpy);
	set_err(EGL_BAD_PARAMETER);
	return EGL_NO_SURFACE;
}

EXPORT_SYM EGLSurface EGL_PUB(eglCreatePbufferSurface)(EGLDisplay dpy, EGLConfig config,
						       const EGLint *attrib_list)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_NO_SURFACE;
	}
	uint32_t w = 1, h = 1;
	if (attrib_list) {
		for (int i = 0; attrib_list[i] != EGL_NONE; i += 2) {
			EGLint k = attrib_list[i], v = attrib_list[i + 1];
			if (k == EGL_WIDTH) {
				if (v < 0) { set_err(EGL_BAD_PARAMETER); return EGL_NO_SURFACE; }
				w = v > 0 ? (uint32_t)v : 1;
			} else if (k == EGL_HEIGHT) {
				if (v < 0) { set_err(EGL_BAD_PARAMETER); return EGL_NO_SURFACE; }
				h = v > 0 ? (uint32_t)v : 1;
			}
		}
	}
	struct nx2_egl_surface *s = calloc(1, sizeof(*s));
	if (!s) {
		set_err(EGL_BAD_ALLOC);
		return EGL_NO_SURFACE;
	}
	s->magic = SURF_MAGIC;
	s->kind = SURF_PBUFFER;
	s->dpy = nd;
	s->cfg = config;
	s->width = w;
	s->height = h;
	s->frame_hooks.userdata = s;
	s->frame_hooks.begin_frame = surface_begin_frame_cb;
	read_fb_cfg(nd, config, &s->fb_cfg);

	nx2_mutex_lock(&egl_lock);
	s->next = nd->surfs;
	nd->surfs = s;
	nx2_mutex_unlock(&egl_lock);

	set_err(EGL_SUCCESS);
	return (EGLSurface)s;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglDestroySurface)(EGLDisplay dpy, EGLSurface surface)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	struct nx2_egl_surface *s = (struct nx2_egl_surface *)surface;
	if (!s || s->magic != SURF_MAGIC || s->dpy != nd || s->destroyed) {
		set_err(EGL_BAD_SURFACE);
		return EGL_FALSE;
	}

	int free_now = 0;
	nx2_mutex_lock(&egl_lock);
	s->destroyed = 1;
	if (!s->bound_tls) {
		surface_unlink_locked(nd, s);
		free_now = 1;
	}
	nx2_mutex_unlock(&egl_lock);

	if (free_now)
		surface_free_unlocked(s);
	set_err(EGL_SUCCESS);
	return EGL_TRUE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglMakeCurrent)(EGLDisplay dpy, EGLSurface draw, EGLSurface read,
					      EGLContext ctx_handle)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd)
		return EGL_FALSE;
	if (!nd->inited && (ctx_handle != EGL_NO_CONTEXT || draw != EGL_NO_SURFACE || read != EGL_NO_SURFACE)) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	if (ctx_handle == EGL_NO_CONTEXT && (draw != EGL_NO_SURFACE || read != EGL_NO_SURFACE)) {
		set_err(EGL_BAD_MATCH);
		return EGL_FALSE;
	}

	struct nx2_egl_tls *t = egl_get_tls(1);
	if (!t) {
		set_err(EGL_BAD_ALLOC);
		return EGL_FALSE;
	}

	if (ctx_handle == EGL_NO_CONTEXT) {
		release_thread_state(t, 0);
		set_err(EGL_SUCCESS);
		return EGL_TRUE;
	}

	struct nx2_egl_context *c = (struct nx2_egl_context *)ctx_handle;
	struct nx2_egl_surface *d = (struct nx2_egl_surface *)draw;
	struct nx2_egl_surface *r = (struct nx2_egl_surface *)read;

	nx2_mutex_lock(&egl_lock);
	if (c->magic != CTX_MAGIC || c->dpy != nd || c->destroyed) {
		nx2_mutex_unlock(&egl_lock);
		set_err(EGL_BAD_CONTEXT);
		return EGL_FALSE;
	}
	if ((d && (d->magic != SURF_MAGIC || d->dpy != nd || d->destroyed)) ||
	    (r && (r->magic != SURF_MAGIC || r->dpy != nd || r->destroyed))) {
		nx2_mutex_unlock(&egl_lock);
		set_err(EGL_BAD_SURFACE);
		return EGL_FALSE;
	}
	/* Enforce EGL 1.5 rule: a context or surface may be current on at most one thread. */
	if ((c->bound_tls && c->bound_tls != t) ||
	    (d && d->bound_tls && d->bound_tls != t) ||
	    (r && r->bound_tls && r->bound_tls != t)) {
		nx2_mutex_unlock(&egl_lock);
		set_err(EGL_BAD_ACCESS);
		return EGL_FALSE;
	}
	nx2_mutex_unlock(&egl_lock);

	nx2_gles_pin_thread();
	if (t->cur_ctx)
		nx2_gles_flush_gralloc_writes();

	EGLBoolean ok = h_eglMakeCurrent(nd->host_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, c->host_ctx);
	if (!ok && h_eglCreatePbufferSurface && nd->default_cfg) {
		nx2_mutex_lock(&egl_lock);
		if (nd->dummy_pbuf == EGL_NO_SURFACE) {
			static const EGLint pa[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
			nd->dummy_pbuf = h_eglCreatePbufferSurface(nd->host_dpy, nd->default_cfg, pa);
		}
		EGLSurface pb = nd->dummy_pbuf;
		nx2_mutex_unlock(&egl_lock);
		if (pb != EGL_NO_SURFACE)
			ok = h_eglMakeCurrent(nd->host_dpy, pb, pb, c->host_ctx);
	}
	if (!ok) {
		set_err(EGL_BAD_ACCESS);
		return EGL_FALSE;
	}

	nx2_gles_make_current(c->host_ctx);

	/* Release previous bindings on this thread and claim the new ones atomically. */
	struct nx2_egl_context *free_ctx = NULL;
	struct nx2_egl_surface *free_draw = NULL;
	struct nx2_egl_surface *free_read = NULL;

	nx2_mutex_lock(&egl_lock);
	if (t->cur_ctx && t->cur_ctx != c && t->cur_ctx->bound_tls == t) {
		t->cur_ctx->bound_tls = NULL;
		if (t->cur_ctx->destroyed) {
			context_unlink_locked(t->cur_ctx->dpy, t->cur_ctx);
			free_ctx = t->cur_ctx;
		}
	}
	if (t->cur_draw && t->cur_draw != d && t->cur_draw != r && t->cur_draw->bound_tls == t) {
		t->cur_draw->bound_tls = NULL;
		if (t->cur_draw->destroyed) {
			surface_unlink_locked(t->cur_draw->dpy, t->cur_draw);
			free_draw = t->cur_draw;
		}
	}
	if (t->cur_read && t->cur_read != t->cur_draw && t->cur_read != d && t->cur_read != r &&
	    t->cur_read->bound_tls == t) {
		t->cur_read->bound_tls = NULL;
		if (t->cur_read->destroyed) {
			surface_unlink_locked(t->cur_read->dpy, t->cur_read);
			free_read = t->cur_read;
		}
	}
	c->bound_tls = t;
	if (d) d->bound_tls = t;
	if (r) r->bound_tls = t;
	t->cur_dpy = nd;
	t->cur_ctx = c;
	t->cur_draw = d;
	t->cur_read = r;
	nx2_mutex_unlock(&egl_lock);

	if (free_draw) surface_free_unlocked(free_draw);
	if (free_read) surface_free_unlocked(free_read);
	if (free_ctx) context_free_unlocked(free_ctx);

	if (d && surface_ensure_fbo(d) != 0) {
		release_thread_state(t, 0);
		set_err(EGL_BAD_ALLOC);
		return EGL_FALSE;
	}
	if (r && r != d && surface_ensure_fbo(r) != 0) {
		release_thread_state(t, 0);
		set_err(EGL_BAD_ALLOC);
		return EGL_FALSE;
	}

	nx2_gles_set_default_fbos(d ? d->fb.fbo : 0, r ? r->fb.fbo : 0,
				  d ? d->width : 0, d ? d->height : 0,
				  d ? &d->frame_hooks : NULL);
	set_err(EGL_SUCCESS);
	return EGL_TRUE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglSwapBuffers)(EGLDisplay dpy, EGLSurface surface)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	struct nx2_egl_surface *s = (struct nx2_egl_surface *)surface;
	struct nx2_egl_tls *t = egl_get_tls(0);
	if (!s || s->magic != SURF_MAGIC || s->dpy != nd || !t || t->cur_draw != s) {
		set_err(EGL_BAD_SURFACE);
		return EGL_FALSE;
	}

	nx2_gles_flush_gralloc_writes();

	if (s->kind == SURF_PBUFFER) {
		nx2_gles_flush_gpu();
		set_err(EGL_SUCCESS);
		return EGL_TRUE;
	}

	if (!s->cur_buf || !s->fb_ready) {
		if (surface_ensure_fbo(s) != 0) {
			set_err(EGL_BAD_ALLOC);
			return EGL_FALSE;
		}
	}

	int present_rc = nx2_gles_present_to_buf(&s->fb, s->cur_buf_id, s->cur_buf_w, s->cur_buf_h);
	struct nx2_native_buffer *qbuf = s->cur_buf;
	s->cur_buf = NULL;
	s->cur_buf_id = 0;
	s->cur_buf_w = 0;
	s->cur_buf_h = 0;
	s->frame_hooks.active = 0;

	if (present_rc != 0) {
		if (s->win && s->win->cancelBuffer)
			(void)s->win->cancelBuffer(s->win, qbuf, -1);
		set_err(EGL_BAD_ALLOC);
		return EGL_FALSE;
	}

	int qrc = -1;
	if (s->win->queueBuffer)
		qrc = s->win->queueBuffer(s->win, qbuf, -1);
	else if (s->win->queueBuffer_DEPRECATED)
		qrc = s->win->queueBuffer_DEPRECATED(s->win, qbuf);
	if (qrc != 0) {
		set_err(EGL_BAD_NATIVE_WINDOW);
		return EGL_FALSE;
	}
	set_err(EGL_SUCCESS);
	return EGL_TRUE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglSwapBuffersWithDamageKHR)(EGLDisplay dpy, EGLSurface surface,
							   const EGLint *rects, EGLint n_rects)
{
	if (n_rects < 0 || (n_rects > 0 && !rects)) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_FALSE;
	}
	return EGL_PUB(eglSwapBuffers)(dpy, surface);
}

EXPORT_SYM EGLBoolean EGL_PUB(eglSwapBuffersWithDamageEXT)(EGLDisplay dpy, EGLSurface surface,
							   const EGLint *rects, EGLint n_rects)
{
	return EGL_PUB(eglSwapBuffersWithDamageKHR)(dpy, surface, rects, n_rects);
}

EXPORT_SYM EGLBoolean EGL_PUB(eglSwapInterval)(EGLDisplay dpy, EGLint interval)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	struct nx2_egl_tls *t = egl_get_tls(0);
	if (!t || !t->cur_draw) {
		set_err(EGL_BAD_SURFACE);
		return EGL_FALSE;
	}
	struct nx2_egl_surface *s = t->cur_draw;
	s->swap_interval = interval;
	if (s->kind == SURF_WINDOW && s->win && s->win->setSwapInterval)
		(void)s->win->setSwapInterval(s->win, interval);
	set_err(EGL_SUCCESS);
	return EGL_TRUE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglSurfaceAttrib)(EGLDisplay dpy, EGLSurface surface,
						EGLint attribute, EGLint value)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	struct nx2_egl_surface *s = (struct nx2_egl_surface *)surface;
	if (!s || s->magic != SURF_MAGIC || s->dpy != nd) {
		set_err(EGL_BAD_SURFACE);
		return EGL_FALSE;
	}
	if (attribute == EGL_SWAP_BEHAVIOR) {
		if (value == EGL_BUFFER_DESTROYED) {
			set_err(EGL_SUCCESS);
			return EGL_TRUE;
		}
		/* Preserved back buffer is not supported. */
		set_err(EGL_BAD_MATCH);
		return EGL_FALSE;
	}
	set_err(EGL_BAD_ATTRIBUTE);
	return EGL_FALSE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglQuerySurface)(EGLDisplay dpy, EGLSurface surface,
					       EGLint attribute, EGLint *value)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	struct nx2_egl_surface *s = (struct nx2_egl_surface *)surface;
	if (!s || s->magic != SURF_MAGIC || s->dpy != nd) {
		set_err(EGL_BAD_SURFACE);
		return EGL_FALSE;
	}
	if (!value) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_FALSE;
	}

	if (attribute == EGL_WIDTH || attribute == EGL_HEIGHT) {
		if (s->kind == SURF_WINDOW && !s->cur_buf) {
			struct nx2_egl_tls *t = egl_get_tls(0);
			if (t && t->cur_draw == s && t->cur_ctx) {
				/* Dequeue now so HWUI beginFrame() sees post-resize buffer dimensions. */
				if (surface_ensure_fbo(s) == 0) {
					struct nx2_egl_surface *rd = t->cur_read ? t->cur_read : s;
					nx2_gles_set_default_fbos(s->fb.fbo,
								  rd->fb_ready ? rd->fb.fbo : s->fb.fbo,
								  s->width, s->height, &s->frame_hooks);
				}
			} else if (s->win && s->win->query) {
				int w = 0, h = 0;
				if (s->win->query(s->win, NX2_WIN_Q_WIDTH, &w) == 0 && w > 0)
					s->width = (uint32_t)w;
				if (s->win->query(s->win, NX2_WIN_Q_HEIGHT, &h) == 0 && h > 0)
					s->height = (uint32_t)h;
			}
		}
		*value = (EGLint)(attribute == EGL_WIDTH ? s->width : s->height);
		set_err(EGL_SUCCESS);
		return EGL_TRUE;
	}

	set_err(EGL_SUCCESS);
	switch (attribute) {
	case EGL_CONFIG_ID:
		if (h_eglGetConfigAttrib && s->cfg)
			return h_eglGetConfigAttrib(nd->host_dpy, s->cfg, EGL_CONFIG_ID, value);
		*value = 0;
		return EGL_TRUE;
	case EGL_RENDER_BUFFER:
		*value = EGL_BACK_BUFFER;
		return EGL_TRUE;
	case EGL_SWAP_BEHAVIOR:
		*value = EGL_BUFFER_DESTROYED;
		return EGL_TRUE;
	case EGL_BUFFER_AGE_EXT:
		*value = 0;
		return EGL_TRUE;
	case EGL_HORIZONTAL_RESOLUTION:
		*value = (s->kind == SURF_WINDOW && s->win && s->win->xdpi > 0.0f)
			 ? (EGLint)(s->win->xdpi * EGL_DISPLAY_SCALING) : EGL_UNKNOWN;
		return EGL_TRUE;
	case EGL_VERTICAL_RESOLUTION:
		*value = (s->kind == SURF_WINDOW && s->win && s->win->ydpi > 0.0f)
			 ? (EGLint)(s->win->ydpi * EGL_DISPLAY_SCALING) : EGL_UNKNOWN;
		return EGL_TRUE;
	case EGL_PIXEL_ASPECT_RATIO:
		*value = EGL_DISPLAY_SCALING;
		return EGL_TRUE;
	case EGL_GL_COLORSPACE_KHR:
		*value = EGL_GL_COLORSPACE_LINEAR_KHR;
		return EGL_TRUE;
	default:
		set_err(EGL_BAD_ATTRIBUTE);
		return EGL_FALSE;
	}
}

EXPORT_SYM EGLContext EGL_PUB(eglGetCurrentContext)(void)
{
	struct nx2_egl_tls *t = egl_get_tls(0);
	return t ? (EGLContext)t->cur_ctx : EGL_NO_CONTEXT;
}

EXPORT_SYM EGLDisplay EGL_PUB(eglGetCurrentDisplay)(void)
{
	struct nx2_egl_tls *t = egl_get_tls(0);
	return t ? (EGLDisplay)t->cur_dpy : EGL_NO_DISPLAY;
}

EXPORT_SYM EGLSurface EGL_PUB(eglGetCurrentSurface)(EGLint readdraw)
{
	struct nx2_egl_tls *t = egl_get_tls(0);
	if (!t)
		return EGL_NO_SURFACE;
	if (readdraw == EGL_READ)
		return (EGLSurface)t->cur_read;
	if (readdraw == EGL_DRAW)
		return (EGLSurface)t->cur_draw;
	set_err(EGL_BAD_PARAMETER);
	return EGL_NO_SURFACE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglQueryContext)(EGLDisplay dpy, EGLContext ctx_handle,
					       EGLint attribute, EGLint *value)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	struct nx2_egl_context *c = (struct nx2_egl_context *)ctx_handle;
	if (!c || c->magic != CTX_MAGIC || c->dpy != nd || c->destroyed) {
		set_err(EGL_BAD_CONTEXT);
		return EGL_FALSE;
	}
	if (!value) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_FALSE;
	}
	if (attribute == EGL_CONTEXT_CLIENT_VERSION) {
		*value = c->es_major;
		set_err(EGL_SUCCESS);
		return EGL_TRUE;
	}
	return h_eglQueryContext ? h_eglQueryContext(nd->host_dpy, c->host_ctx, attribute, value) : EGL_FALSE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglCopyBuffers)(EGLDisplay dpy, EGLSurface surface, void *target)
{
	(void)surface; (void)target;
	(void)check_dpy(dpy);
	set_err(EGL_BAD_NATIVE_PIXMAP);
	return EGL_FALSE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglBindTexImage)(EGLDisplay dpy, EGLSurface surface, EGLint buffer)
{
	(void)surface; (void)buffer;
	(void)check_dpy(dpy);
	set_err(EGL_BAD_SURFACE);
	return EGL_FALSE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglReleaseTexImage)(EGLDisplay dpy, EGLSurface surface, EGLint buffer)
{
	(void)surface; (void)buffer;
	(void)check_dpy(dpy);
	set_err(EGL_BAD_SURFACE);
	return EGL_FALSE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglWaitGL)(void)
{
	nx2_gles_finish_gpu();
	return h_eglWaitGL ? h_eglWaitGL() : EGL_TRUE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglWaitNative)(EGLint engine)
{
	if (engine != EGL_CORE_NATIVE_ENGINE) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_FALSE;
	}
	return h_eglWaitNative ? h_eglWaitNative(engine) : EGL_TRUE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglWaitClient)(void)
{
	nx2_gles_finish_gpu();
	return h_eglWaitClient ? h_eglWaitClient() : EGL_TRUE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglReleaseThread)(void)
{
	struct nx2_egl_tls *t = egl_get_tls(0);
	if (t) {
		release_thread_state(t, 1);
		(void)nx2_tls_set(egl_tls_key, NULL);
		free(t);
	} else if (h_eglReleaseThread) {
		(void)h_eglReleaseThread();
	}
	return EGL_TRUE;
}

/* ---- EGLImage (EGL_NATIVE_BUFFER_ANDROID + host texture/renderbuffer pass-through) ---- */
static EGLImage create_native_buf_image(struct nx2_egl_display *nd, EGLContext ctx,
					EGLClientBuffer buffer, const void *attrib_list, int narrow)
{
	(void)nd;
	if (ctx != EGL_NO_CONTEXT) {
		set_err(EGL_BAD_CONTEXT);
		return EGL_NO_IMAGE;
	}
	struct nx2_native_buffer *nb = (struct nx2_native_buffer *)buffer;
	if (!nb || (uint32_t)nb->common.magic != NX2_BUF_MAGIC ||
	    !nb->handle || nb->handle->numFds < 1 || nb->handle->data[0] < 0) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_NO_IMAGE;
	}
	if (attrib_list) {
		for (size_t i = 0; ; i += 2) {
			EGLAttrib k = narrow ? ((const EGLint *)attrib_list)[i]
					     : ((const EGLAttrib *)attrib_list)[i];
			if (k == EGL_NONE)
				break;
			EGLAttrib v = narrow ? ((const EGLint *)attrib_list)[i + 1]
					     : ((const EGLAttrib *)attrib_list)[i + 1];
			if (k == EGL_IMAGE_PRESERVED_KHR) {
				if (v != EGL_TRUE && v != EGL_FALSE) {
					set_err(EGL_BAD_PARAMETER);
					return EGL_NO_IMAGE;
				}
			} else if (k == EGL_PROTECTED_CONTENT_EXT) {
				if (v != EGL_FALSE) {
					set_err(EGL_BAD_ATTRIBUTE);
					return EGL_NO_IMAGE;
				}
			} else if (k == EGL_GL_COLORSPACE_KHR) {
				if (v != EGL_GL_COLORSPACE_LINEAR_KHR) {
					set_err(EGL_BAD_ATTRIBUTE);
					return EGL_NO_IMAGE;
				}
			} else {
				set_err(EGL_BAD_ATTRIBUTE);
				return EGL_NO_IMAGE;
			}
		}
	}

	struct nx2p_gfx_buffer info;
	if (nx2_gles_buf_info_fd(nb->handle->data[0], &info) != 0 || !info.id) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_NO_IMAGE;
	}
	int dfd = nx2_gles_buf_dup_fd(nb->handle->data[0]);
	if (dfd < 0) {
		set_err(EGL_BAD_ALLOC);
		return EGL_NO_IMAGE;
	}

	struct nx2_egl_image *img = calloc(1, sizeof(*img));
	if (!img) {
		nx2_gles_buf_close_fd(dfd);
		set_err(EGL_BAD_ALLOC);
		return EGL_NO_IMAGE;
	}
	img->magic = NX2_EGL_IMG_MAGIC;
	img->kind = NX2_IMG_KIND_GRALLOC;
	img->buf_id = info.id;
	img->dup_fd = dfd;
	img->width = nb->width > 0 ? (uint32_t)nb->width : info.width;
	img->height = nb->height > 0 ? (uint32_t)nb->height : info.height;
	img->format = info.format;
	img->nbuf = nb;
	if (nb->common.incRef)
		nb->common.incRef(&nb->common);

	nx2_gles_image_publish(img);
	set_err(EGL_SUCCESS);
	return (EGLImage)img;
}

static EGLImage create_image_common(EGLDisplay dpy, EGLContext ctx, EGLenum target,
				    EGLClientBuffer buffer, const void *attrib_list, int narrow)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_NO_IMAGE;
	}
	if (target == EGL_NATIVE_BUFFER_ANDROID)
		return create_native_buf_image(nd, ctx, buffer, attrib_list, narrow);

	if ((target == EGL_GL_TEXTURE_2D_KHR || target == EGL_GL_RENDERBUFFER_KHR) &&
	    h_eglCreateImageKHR && h_eglDestroyImageKHR) {
		struct nx2_egl_context *c = (struct nx2_egl_context *)ctx;
		if (!c || c->magic != CTX_MAGIC || c->dpy != nd || c->destroyed) {
			set_err(EGL_BAD_CONTEXT);
			return EGL_NO_IMAGE;
		}
		EGLint conv[32];
		const EGLint *hattr = NULL;
		if (attrib_list) {
			if (narrow) {
				hattr = (const EGLint *)attrib_list;
			} else {
				const EGLAttrib *a = (const EGLAttrib *)attrib_list;
				size_t o = 0;
				for (size_t i = 0; a[i] != EGL_NONE && o < 30; i += 2) {
					conv[o++] = (EGLint)a[i];
					conv[o++] = (EGLint)a[i + 1];
				}
				conv[o] = EGL_NONE;
				hattr = conv;
			}
		}
		EGLImage himg = h_eglCreateImageKHR(nd->host_dpy, c->host_ctx, target, buffer, hattr);
		if (himg == EGL_NO_IMAGE)
			return EGL_NO_IMAGE;
		struct nx2_egl_image *img = calloc(1, sizeof(*img));
		if (!img) {
			(void)h_eglDestroyImageKHR(nd->host_dpy, himg);
			set_err(EGL_BAD_ALLOC);
			return EGL_NO_IMAGE;
		}
		img->magic = NX2_EGL_IMG_MAGIC;
		img->kind = NX2_IMG_KIND_HOST;
		img->dup_fd = -1;
		img->host_image = himg;
		img->host_dpy = nd->host_dpy;
		img->host_destroy = h_eglDestroyImageKHR;
		nx2_gles_image_publish(img);
		set_err(EGL_SUCCESS);
		return (EGLImage)img;
	}

	set_err(EGL_BAD_PARAMETER);
	return EGL_NO_IMAGE;
}

EXPORT_SYM EGLImageKHR EGL_PUB(eglCreateImageKHR)(EGLDisplay dpy, EGLContext ctx, EGLenum target,
						  EGLClientBuffer buffer, const EGLint *attrib_list)
{
	return create_image_common(dpy, ctx, target, buffer, attrib_list, 1);
}

EXPORT_SYM EGLImage EGL_PUB(eglCreateImage)(EGLDisplay dpy, EGLContext ctx, EGLenum target,
					    EGLClientBuffer buffer, const EGLAttrib *attrib_list)
{
	return create_image_common(dpy, ctx, target, buffer, attrib_list, 0);
}

EXPORT_SYM EGLBoolean EGL_PUB(eglDestroyImageKHR)(EGLDisplay dpy, EGLImageKHR image)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	if (!image || nx2_gles_image_destroy(image) != 0) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_FALSE;
	}
	set_err(EGL_SUCCESS);
	return EGL_TRUE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglDestroyImage)(EGLDisplay dpy, EGLImage image)
{
	return EGL_PUB(eglDestroyImageKHR)(dpy, image);
}

/* ---- Sync objects: EGL_KHR_fence_sync, EGL_KHR_wait_sync, EGL_ANDROID_native_fence_sync ---- */
static EGLSync create_sync_common(EGLDisplay dpy, EGLenum type, const void *attrib_list, int narrow)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_NO_SYNC;
	}
	struct nx2_egl_tls *t = egl_get_tls(0);

	if (type == EGL_SYNC_FENCE) {
		if (attrib_list) {
			EGLAttrib first = narrow ? ((const EGLint *)attrib_list)[0]
						 : ((const EGLAttrib *)attrib_list)[0];
			if (first != EGL_NONE) {
				set_err(EGL_BAD_ATTRIBUTE);
				return EGL_NO_SYNC;
			}
		}
		if (!t || !t->cur_ctx) {
			set_err(EGL_BAD_MATCH);
			return EGL_NO_SYNC;
		}
		nx2_gles_flush_gralloc_writes();
		struct nx2_egl_sync *sy = calloc(1, sizeof(*sy));
		if (!sy) {
			set_err(EGL_BAD_ALLOC);
			return EGL_NO_SYNC;
		}
		sy->magic = SYNC_MAGIC;
		sy->dpy = nd;
		sy->type = EGL_SYNC_FENCE;
		sy->native_fd = -1;
		if (h_eglCreateSync) {
			sy->host_sync = h_eglCreateSync(nd->host_dpy, EGL_SYNC_FENCE, NULL);
			sy->kind = sy->host_sync ? SYNC_HOST_FENCE : SYNC_SOFT_FENCE;
		} else if (h_eglCreateSyncKHR) {
			sy->host_sync = h_eglCreateSyncKHR(nd->host_dpy, EGL_SYNC_FENCE, NULL);
			sy->kind = sy->host_sync ? SYNC_HOST_FENCE : SYNC_SOFT_FENCE;
		} else {
			sy->kind = SYNC_SOFT_FENCE;
		}
		if (sy->kind == SYNC_SOFT_FENCE) {
			nx2_gles_finish_gpu();
			sy->signaled = 1;
		}
		nx2_mutex_lock(&egl_lock);
		sy->next = nd->syncs;
		nd->syncs = sy;
		nx2_mutex_unlock(&egl_lock);
		set_err(EGL_SUCCESS);
		return (EGLSync)sy;
	}

	if (type == EGL_SYNC_NATIVE_FENCE_ANDROID) {
		int in_fd = EGL_NO_NATIVE_FENCE_FD_ANDROID;
		if (attrib_list) {
			for (size_t i = 0; ; i += 2) {
				EGLAttrib k = narrow ? ((const EGLint *)attrib_list)[i]
						     : ((const EGLAttrib *)attrib_list)[i];
				if (k == EGL_NONE)
					break;
				EGLAttrib v = narrow ? ((const EGLint *)attrib_list)[i + 1]
						     : ((const EGLAttrib *)attrib_list)[i + 1];
				if (k == EGL_SYNC_NATIVE_FENCE_FD_ANDROID) {
					in_fd = (int)v;
				} else {
					set_err(EGL_BAD_ATTRIBUTE);
					return EGL_NO_SYNC;
				}
			}
		}

		if (in_fd == EGL_NO_NATIVE_FENCE_FD_ANDROID) {
			/* Export mode: capture current GPU timeline point; requires current context. */
			if (!t || !t->cur_ctx) {
				set_err(EGL_BAD_MATCH);
				return EGL_NO_SYNC;
			}
			nx2_gles_flush_gralloc_writes();
			struct nx2_egl_sync *sy = calloc(1, sizeof(*sy));
			if (!sy) {
				set_err(EGL_BAD_ALLOC);
				return EGL_NO_SYNC;
			}
			sy->magic = SYNC_MAGIC;
			sy->dpy = nd;
			sy->type = EGL_SYNC_NATIVE_FENCE_ANDROID;
			sy->kind = SYNC_NATIVE_EXPORT;
			sy->native_fd = -1;
			if (h_eglCreateSync)
				sy->host_sync = h_eglCreateSync(nd->host_dpy, EGL_SYNC_FENCE, NULL);
			else if (h_eglCreateSyncKHR)
				sy->host_sync = h_eglCreateSyncKHR(nd->host_dpy, EGL_SYNC_FENCE, NULL);
			nx2_mutex_lock(&egl_lock);
			sy->next = nd->syncs;
			nd->syncs = sy;
			nx2_mutex_unlock(&egl_lock);
			set_err(EGL_SUCCESS);
			return (EGLSync)sy;
		}

		/* Import mode: takes ownership of in_fd ONLY if sync allocation succeeds. */
		if (in_fd < 0) {
			set_err(EGL_BAD_ATTRIBUTE);
			return EGL_NO_SYNC;
		}
		struct nx2_egl_sync *sy = calloc(1, sizeof(*sy));
		if (!sy) {
			set_err(EGL_BAD_ALLOC);
			return EGL_NO_SYNC;
		}
		sy->magic = SYNC_MAGIC;
		sy->dpy = nd;
		sy->type = EGL_SYNC_NATIVE_FENCE_ANDROID;
		sy->kind = SYNC_NATIVE_IMPORT;
		sy->native_fd = in_fd;
		nx2_mutex_lock(&egl_lock);
		sy->next = nd->syncs;
		nd->syncs = sy;
		nx2_mutex_unlock(&egl_lock);
		set_err(EGL_SUCCESS);
		return (EGLSync)sy;
	}

	set_err(EGL_BAD_ATTRIBUTE);
	return EGL_NO_SYNC;
}

EXPORT_SYM EGLSync EGL_PUB(eglCreateSync)(EGLDisplay dpy, EGLenum type, const EGLAttrib *attrib_list)
{
	return create_sync_common(dpy, type, attrib_list, 0);
}

EXPORT_SYM EGLSyncKHR EGL_PUB(eglCreateSyncKHR)(EGLDisplay dpy, EGLenum type, const EGLint *attrib_list)
{
	return create_sync_common(dpy, type, attrib_list, 1);
}

EXPORT_SYM EGLBoolean EGL_PUB(eglDestroySync)(EGLDisplay dpy, EGLSync sync_handle)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	struct nx2_egl_sync *sy = (struct nx2_egl_sync *)sync_handle;
	if (!sy || sy->magic != SYNC_MAGIC || sy->dpy != nd) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_FALSE;
	}
	nx2_mutex_lock(&egl_lock);
	sync_unlink_locked(nd, sy);
	nx2_mutex_unlock(&egl_lock);
	sync_free_unlocked(sy);
	set_err(EGL_SUCCESS);
	return EGL_TRUE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglDestroySyncKHR)(EGLDisplay dpy, EGLSyncKHR sync)
{
	return EGL_PUB(eglDestroySync)(dpy, sync);
}

static int timeout_ns_to_ms(EGLTime timeout)
{
	if (timeout == 0)
		return 0;
	if (timeout == EGL_FOREVER)
		return -1;
	uint64_t ms = (timeout + 999999ULL) / 1000000ULL;
	return ms > (uint64_t)INT_MAX ? INT_MAX : (int)ms;
}

EXPORT_SYM EGLint EGL_PUB(eglClientWaitSync)(EGLDisplay dpy, EGLSync sync_handle, EGLint flags, EGLTime timeout)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	struct nx2_egl_sync *sy = (struct nx2_egl_sync *)sync_handle;
	if (!sy || sy->magic != SYNC_MAGIC || sy->dpy != nd) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_FALSE;
	}

	if (sy->kind == SYNC_NATIVE_IMPORT) {
		int r = wait_fd_ms(sy->native_fd, timeout_ns_to_ms(timeout));
		if (r > 0) {
			sy->signaled = 1;
			set_err(EGL_SUCCESS);
			return EGL_CONDITION_SATISFIED;
		}
		if (r == 0) {
			set_err(EGL_SUCCESS);
			return EGL_TIMEOUT_EXPIRED;
		}
		set_err(EGL_BAD_PARAMETER);
		return EGL_FALSE;
	}

	if (sy->host_sync) {
		if (h_eglClientWaitSync)
			return h_eglClientWaitSync(nd->host_dpy, sy->host_sync, flags, timeout);
		if (h_eglClientWaitSyncKHR)
			return h_eglClientWaitSyncKHR(nd->host_dpy, sy->host_sync, flags, timeout);
	}

	if (!sy->signaled) {
		nx2_gles_finish_gpu();
		sy->signaled = 1;
	}
	set_err(EGL_SUCCESS);
	return EGL_CONDITION_SATISFIED;
}

EXPORT_SYM EGLint EGL_PUB(eglClientWaitSyncKHR)(EGLDisplay dpy, EGLSyncKHR sync, EGLint flags, EGLTime timeout)
{
	return EGL_PUB(eglClientWaitSync)(dpy, sync, flags, timeout);
}

EXPORT_SYM EGLBoolean EGL_PUB(eglWaitSync)(EGLDisplay dpy, EGLSync sync_handle, EGLint flags)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	if (flags != 0) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_FALSE;
	}
	struct nx2_egl_tls *t = egl_get_tls(0);
	if (!t || !t->cur_ctx) {
		set_err(EGL_BAD_MATCH);
		return EGL_FALSE;
	}
	struct nx2_egl_sync *sy = (struct nx2_egl_sync *)sync_handle;
	if (!sy || sy->magic != SYNC_MAGIC || sy->dpy != nd) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_FALSE;
	}

	if (sy->kind == SYNC_NATIVE_IMPORT) {
		/* Slow, strictly ordered path: block until the foreign sync FD signals before
		 * issuing any subsequent GPU commands in the current context. */
		if (wait_fd_ms(sy->native_fd, -1) < 0) {
			set_err(EGL_BAD_PARAMETER);
			return EGL_FALSE;
		}
		sy->signaled = 1;
		set_err(EGL_SUCCESS);
		return EGL_TRUE;
	}

	if (sy->host_sync) {
		if (h_eglWaitSync)
			return h_eglWaitSync(nd->host_dpy, sy->host_sync, 0);
		if (h_eglWaitSyncKHR)
			return h_eglWaitSyncKHR(nd->host_dpy, sy->host_sync, 0) != EGL_FALSE ? EGL_TRUE : EGL_FALSE;
	}

	if (!sy->signaled) {
		nx2_gles_finish_gpu();
		sy->signaled = 1;
	}
	set_err(EGL_SUCCESS);
	return EGL_TRUE;
}

EXPORT_SYM EGLint EGL_PUB(eglWaitSyncKHR)(EGLDisplay dpy, EGLSyncKHR sync, EGLint flags)
{
	return (EGLint)EGL_PUB(eglWaitSync)(dpy, sync, flags);
}

EXPORT_SYM EGLBoolean EGL_PUB(eglGetSyncAttrib)(EGLDisplay dpy, EGLSync sync_handle,
						EGLint attribute, EGLAttrib *value)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_FALSE;
	}
	struct nx2_egl_sync *sy = (struct nx2_egl_sync *)sync_handle;
	if (!sy || sy->magic != SYNC_MAGIC || sy->dpy != nd || !value) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_FALSE;
	}

	if (attribute == EGL_SYNC_TYPE) {
		*value = (EGLAttrib)sy->type;
		set_err(EGL_SUCCESS);
		return EGL_TRUE;
	}
	if (attribute == EGL_SYNC_CONDITION) {
		*value = (sy->kind == SYNC_NATIVE_IMPORT) ? EGL_SYNC_NATIVE_FENCE_SIGNALED_ANDROID
							  : EGL_SYNC_PRIOR_COMMANDS_COMPLETE;
		set_err(EGL_SUCCESS);
		return EGL_TRUE;
	}
	if (attribute == EGL_SYNC_STATUS) {
		if (sy->kind == SYNC_NATIVE_IMPORT) {
			int r = wait_fd_ms(sy->native_fd, 0);
			if (r > 0)
				sy->signaled = 1;
			*value = sy->signaled ? EGL_SIGNALED : EGL_UNSIGNALED;
			set_err(EGL_SUCCESS);
			return EGL_TRUE;
		}
		if (sy->host_sync && !sy->signaled) {
			if (h_eglGetSyncAttrib)
				return h_eglGetSyncAttrib(nd->host_dpy, sy->host_sync, attribute, value);
			if (h_eglGetSyncAttribKHR) {
				EGLint v = EGL_UNSIGNALED;
				EGLBoolean ok = h_eglGetSyncAttribKHR(nd->host_dpy, sy->host_sync, attribute, &v);
				if (ok)
					*value = (EGLAttrib)v;
				return ok;
			}
		}
		*value = sy->signaled ? EGL_SIGNALED : EGL_UNSIGNALED;
		set_err(EGL_SUCCESS);
		return EGL_TRUE;
	}

	set_err(EGL_BAD_ATTRIBUTE);
	return EGL_FALSE;
}

EXPORT_SYM EGLBoolean EGL_PUB(eglGetSyncAttribKHR)(EGLDisplay dpy, EGLSyncKHR sync,
						   EGLint attribute, EGLint *value)
{
	if (!value) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_FALSE;
	}
	EGLAttrib v = 0;
	EGLBoolean ok = EGL_PUB(eglGetSyncAttrib)(dpy, sync, attribute, &v);
	if (ok)
		*value = (EGLint)v;
	return ok;
}

EXPORT_SYM EGLint EGL_PUB(eglDupNativeFenceFDANDROID)(EGLDisplay dpy, EGLSyncKHR sync_handle)
{
	struct nx2_egl_display *nd = check_dpy(dpy);
	if (!nd || !nd->inited) {
		set_err(EGL_NOT_INITIALIZED);
		return EGL_NO_NATIVE_FENCE_FD_ANDROID;
	}
	struct nx2_egl_sync *sy = (struct nx2_egl_sync *)sync_handle;
	if (!sy || sy->magic != SYNC_MAGIC || sy->dpy != nd ||
	    sy->type != EGL_SYNC_NATIVE_FENCE_ANDROID) {
		set_err(EGL_BAD_PARAMETER);
		return EGL_NO_NATIVE_FENCE_FD_ANDROID;
	}

	if (sy->kind == SYNC_NATIVE_IMPORT) {
		int fd = sy->native_fd >= 0 ? dup(sy->native_fd) : -1;
		if (fd < 0) {
			set_err(EGL_BAD_PARAMETER);
			return EGL_NO_NATIVE_FENCE_FD_ANDROID;
		}
		set_err(EGL_SUCCESS);
		return fd;
	}

	/* Export path (slow, strictly ordered): wait for GPU completion up to this sync
	 * point, then hand out an already-signaled guest FD. */
	if (!sy->signaled) {
		if (sy->host_sync && h_eglClientWaitSync) {
			(void)h_eglClientWaitSync(nd->host_dpy, sy->host_sync,
						  EGL_SYNC_FLUSH_COMMANDS_BIT, EGL_FOREVER);
		} else if (sy->host_sync && h_eglClientWaitSyncKHR) {
			(void)h_eglClientWaitSyncKHR(nd->host_dpy, sy->host_sync,
						     EGL_SYNC_FLUSH_COMMANDS_BIT, EGL_FOREVER);
		} else {
			nx2_gles_finish_gpu();
		}
		sy->signaled = 1;
	}
	if (sy->native_fd < 0)
		sy->native_fd = create_signaled_fence_fd();
	if (sy->native_fd < 0) {
		set_err(EGL_BAD_ALLOC);
		return EGL_NO_NATIVE_FENCE_FD_ANDROID;
	}
	int fd = dup(sy->native_fd);
	if (fd < 0) {
		set_err(EGL_BAD_ALLOC);
		return EGL_NO_NATIVE_FENCE_FD_ANDROID;
	}
	set_err(EGL_SUCCESS);
	return fd;
}

/* ---- eglGetProcAddress ---- */
EXPORT_SYM __eglMustCastToProperFunctionPointerType EGL_PUB(eglGetProcAddress)(const char *procname)
{
	if (!procname || !*procname)
		return NULL;
#define RET(fn) if (strcmp(procname, #fn) == 0) return (__eglMustCastToProperFunctionPointerType)EGL_PUB(fn)
	RET(eglGetDisplay);
	RET(eglGetPlatformDisplay);
	RET(eglInitialize);
	RET(eglTerminate);
	RET(eglGetError);
	RET(eglQueryString);
	RET(eglGetConfigs);
	RET(eglChooseConfig);
	RET(eglGetConfigAttrib);
	RET(eglBindAPI);
	RET(eglQueryAPI);
	RET(eglCreateContext);
	RET(eglDestroyContext);
	RET(eglQueryContext);
	RET(eglCreateWindowSurface);
	RET(eglCreatePlatformWindowSurface);
	RET(eglCreatePlatformWindowSurfaceEXT);
	RET(eglCreatePixmapSurface);
	RET(eglCreatePlatformPixmapSurface);
	RET(eglCreatePbufferSurface);
	RET(eglDestroySurface);
	RET(eglMakeCurrent);
	RET(eglGetCurrentContext);
	RET(eglGetCurrentDisplay);
	RET(eglGetCurrentSurface);
	RET(eglSwapBuffers);
	RET(eglSwapBuffersWithDamageKHR);
	RET(eglSwapBuffersWithDamageEXT);
	RET(eglSwapInterval);
	RET(eglSurfaceAttrib);
	RET(eglQuerySurface);
	RET(eglCopyBuffers);
	RET(eglBindTexImage);
	RET(eglReleaseTexImage);
	RET(eglWaitGL);
	RET(eglWaitNative);
	RET(eglWaitClient);
	RET(eglReleaseThread);
	RET(eglCreateImage);
	RET(eglCreateImageKHR);
	RET(eglDestroyImage);
	RET(eglDestroyImageKHR);
	RET(eglCreateSync);
	RET(eglCreateSyncKHR);
	RET(eglDestroySync);
	RET(eglDestroySyncKHR);
	RET(eglClientWaitSync);
	RET(eglClientWaitSyncKHR);
	RET(eglWaitSync);
	RET(eglWaitSyncKHR);
	RET(eglGetSyncAttrib);
	RET(eglGetSyncAttribKHR);
	RET(eglDupNativeFenceFDANDROID);
	RET(eglGetProcAddress);
#undef RET
	if (strncmp(procname, "gl", 2) == 0)
		return (__eglMustCastToProperFunctionPointerType)nx2_gles_get_proc(procname);
	return NULL;
}

#ifdef NX2_EGL_HOST_TEST
void nx2_egl_test_reset(void)
{
	struct nx2_egl_tls *t = egl_get_tls(0);
	if (t) {
		release_thread_state(t, 1);
		(void)nx2_tls_set(egl_tls_key, NULL);
		free(t);
	}
	for (size_t i = 0; i < sizeof(dpy_pool) / sizeof(dpy_pool[0]); i++) {
		if (dpy_pool[i].magic == DPY_MAGIC) {
			if (dpy_pool[i].inited)
				(void)EGL_PUB(eglTerminate)((EGLDisplay)&dpy_pool[i]);
			dpy_pool[i].magic = 0;
		}
	}
	nx2_mutex_lock(&egl_lock);
	host_syms_ready = 0;
	if (sw_sync_fd >= 0) {
		close(sw_sync_fd);
		sw_sync_fd = -2;
	}
	nx2_mutex_unlock(&egl_lock);
}
#endif
