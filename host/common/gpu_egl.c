/* SPDX-License-Identifier: GPL-2.0-or-later
 * The host's EGL display, and what guests get of it (gpu_egl.h).
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * The console (host/horizon/gpu_ouncevk.c) and the simulator's Mesa
 * (tests/picture/sim_gl_host.c) share this file. They once had a version each,
 * and the simulator's said that the display was open when it was not: the
 * console stayed black, and no test had shown it.
 */
#include "gpu_egl.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "egl_track.h"
#include "nx2diag.h"
#include "nx2host.h"
#include "nx2p_log.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int closing;
static EGLDisplay shown = EGL_NO_DISPLAY;
static int major, minor;

static void EGLAPIENTRY egl_says(EGLenum err, const char *cmd, EGLint type, EGLLabelKHR thread, EGLLabelKHR obj, const char *msg)
{
	(void)type; (void)thread; (void)obj;
	NX2_LOGW(GFX, 16312, "%.48s %#x %.180s", cmd ? cmd : "EGL", err, msg ? msg : "-");
}

static void listen_to_egl(int on)
{
	PFNEGLDEBUGMESSAGECONTROLKHRPROC f = (PFNEGLDEBUGMESSAGECONTROLKHRPROC)eglGetProcAddress("eglDebugMessageControlKHR");
	if (f)
		f(on ? egl_says : NULL, NULL);
}

int nx2h_egl_is_open(void) { return __atomic_load_n(&shown, __ATOMIC_ACQUIRE) != EGL_NO_DISPLAY; }
void *nx2h_egl_display(void) { return __atomic_load_n(&shown, __ATOMIC_ACQUIRE); }

int nx2h_egl_open(void)
{
	uint64_t t0 = nx2h_monotonic_ns();
	int maj = 0, min = 0;
	__atomic_store_n(&closing, 0, __ATOMIC_RELEASE);
	if (nx2h_egl_is_open())
		return 0;
	listen_to_egl(1);
	const char *step = "eglGetDisplay";
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	int good = d != EGL_NO_DISPLAY;
	if (good) {
		step = "eglInitialize";
		good = eglInitialize(d, &maj, &min) == EGL_TRUE;
	}
	if (!good)
		NX2_LOGE(GFX, 16306, "%s failed: EGL %#x. Guests have no graphics.", step, (unsigned)eglGetError());
	listen_to_egl(0);
	if (!good) {
		eglReleaseThread();
		return -1;
	}
	pthread_mutex_lock(&lock);
	major = maj;
	minor = min;
	__atomic_store_n(&shown, d, __ATOMIC_RELEASE);
	pthread_mutex_unlock(&lock);
	const char *vend = eglQueryString(d, EGL_VENDOR), *ver = eglQueryString(d, EGL_VERSION), *apis = eglQueryString(d, EGL_CLIENT_APIS);
	NX2_LOGI(GFX, 16307, "EGL %d.%d is open for guests, in %.1f ms (vendor=%s version=%s apis=%s)", maj, min,
		 (double)(nx2h_monotonic_ns() - t0) / 1e6, vend ? vend : "?", ver ? ver : "?", apis ? apis : "?");
	return 0;
}

/* A dead list is immutable to guests, even after the PID has been reused.
 * Only the display thread reaps, stops the presenter and closes the display. */
extern int nx2_guest_pid(void) __attribute__((weak));
extern void *nx2h_buf_share_context(void) __attribute__((weak));
extern int nx2_gl_cleanup(void (*work)(void *), void *arg) __attribute__((weak));
extern int nx2_gl_own_framebuffer(unsigned id) __attribute__((weak));

enum kind { SYNC, CONTEXT, SURFACE };
enum glkind { TEXTURE, BUFFER, RENDERBUFFER, FRAMEBUFFER, SAMPLER, PROGRAM, SHADER, FENCE };
struct glname { enum glkind kind; uintptr_t id; };
struct program {
	int pid, refs;
	struct nx2_egl_tracker left;
	struct nx2_egl_handle_list shared;
	struct glname *names;
	size_t count, capacity;
	struct program *next;
};
static struct program *live, *dead;
static _Thread_local struct program *current_shared;

/* Under lock. PID zero is the host's own display reference. */
static struct program *owner(int create)
{
	int pid = nx2_guest_pid ? nx2_guest_pid() : 0;
	for (struct program *p = live; p; p = p->next)
		if (p->pid == pid)
			return p;
	if (!create)
		return NULL;
	struct program *p = calloc(1, sizeof(*p));
	if (p) {
		p->pid = pid;
		p->next = live;
		live = p;
	} else {
		NX2_LOGE(GFX, 16336, "out of memory tracking EGL for pid %d", pid);
	}
	return p;
}

static void discard(struct program *p)
{
	nx2_egl_tracker_reset(&p->left);
	nx2_egl_list_reset(&p->shared);
	free(p->names);
	free(p);
}

static void *acquire(int *maj, int *min)
{
	static int told;
	void *d = NULL;
	pthread_mutex_lock(&lock);
	if (!__atomic_load_n(&closing, __ATOMIC_ACQUIRE) && shown != EGL_NO_DISPLAY) {
		struct program *p = owner(1);
		if (p) {
			d = shown;
			p->refs++;
			if (maj)
				*maj = major;
			if (min)
				*min = minor;
		}
	} else if (!__atomic_load_n(&closing, __ATOMIC_ACQUIRE) && !told) {
		told = 1;
		NX2_LOGE(GFX, 16313, "a program asks for the display, but nobody has opened it (nx2h_gpu_open)");
	}
	pthread_mutex_unlock(&lock);
	return d;
}

static void release(void)
{
	pthread_mutex_lock(&lock);
	struct program *p = owner(0);
	if (p && p->refs)
		p->refs--;
	pthread_mutex_unlock(&lock);
}

static struct nx2_egl_handle_list *handles(struct program *p, enum kind k)
{
	return k == CONTEXT ? &p->left.ctxs : k == SURFACE ? &p->left.surfs : &p->left.syncs;
}

static int contains(const struct nx2_egl_handle_list *list, const void *h)
{
	for (size_t i = 0; i < list->len; i++)
		if (list->items[i] == h)
			return 1;
	return 0;
}

static int track(enum kind k, EGLDisplay dpy, void *h, EGLContext share)
{
	int keep = 0;
	pthread_mutex_lock(&lock);
	if (!__atomic_load_n(&closing, __ATOMIC_ACQUIRE) && dpy == shown && dpy != EGL_NO_DISPLAY) {
		struct program *p = owner(1);
		if (p) {
			int shared = share && ((nx2h_buf_share_context && share == nx2h_buf_share_context()) ||
					       contains(&p->shared, share));
			keep = !nx2_egl_list_add(handles(p, k), h);
			if (keep && shared && nx2_egl_list_add(&p->shared, h)) {
				nx2_egl_list_remove(handles(p, k), h);
				keep = 0;
			}
			if (!keep)
				NX2_LOGE(GFX, 16336, "out of memory tracking EGL handle %p for pid %d", h, p->pid);
		}
	}
	pthread_mutex_unlock(&lock);
	return keep;
}

/* Keep failed destroys on the list. A newly created handle with the same
 * address cannot be registered between driver destruction and removal. */
static EGLBoolean destroy(enum kind k, EGLDisplay dpy, void *h, PFNEGLDESTROYSYNCKHRPROC khr)
{
	pthread_mutex_lock(&lock);
	struct program *p = owner(0);
	EGLBoolean ok = k == CONTEXT ? eglDestroyContext(dpy, h) : k == SURFACE ? eglDestroySurface(dpy, h) :
			khr ? khr(dpy, h) : eglDestroySync(dpy, h);
	if (p && ok) {
		nx2_egl_list_remove(handles(p, k), h);
		if (k == CONTEXT)
			nx2_egl_list_remove(&p->shared, h);
	}
	pthread_mutex_unlock(&lock);
	return ok;
}

static EGLContext guest_egl_create_context(EGLDisplay dpy, EGLConfig config, EGLContext share,
					   const EGLint *attrib_list)
{
	if (__atomic_load_n(&closing, __ATOMIC_ACQUIRE))
		return EGL_NO_CONTEXT;
	EGLContext c = eglCreateContext(dpy, config, share, attrib_list);
	if (c != EGL_NO_CONTEXT && !track(CONTEXT, dpy, c, share)) {
		if (!eglDestroyContext(dpy, c))
			NX2_LOGE(GFX, 16331, "context rollback: EGL %#x", eglGetError());
		return EGL_NO_CONTEXT;
	}
	return c;
}

/* The driver keeps a view of each texture for each context that draws with it. When a context goes, it gives
 * back those of the textures that have a name, and forgets the one without (0), which the whole group shares.
 * The last context then followed that view to one that was long gone: the end of the phone crashed, or never
 * came (run 0025). A picture of no size makes the driver give all its views back while the context is there. */
static void forget_nameless(EGLDisplay dpy, EGLContext ctx)
{
	const EGLContext was = eglGetCurrentContext();
	const EGLSurface draw = eglGetCurrentSurface(EGL_DRAW), read = eglGetCurrentSurface(EGL_READ);
	if (was != ctx && !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
		(void)eglGetError();   /* another thread has it, or it is none: eglDestroyContext() says so */
		return;
	}
	static const struct { GLenum target, bound; } kind[] = {
		{ GL_TEXTURE_2D, GL_TEXTURE_BINDING_2D }, { GL_TEXTURE_CUBE_MAP, GL_TEXTURE_BINDING_CUBE_MAP },
		{ GL_TEXTURE_3D, GL_TEXTURE_BINDING_3D }, { GL_TEXTURE_2D_ARRAY, GL_TEXTURE_BINDING_2D_ARRAY },
	};
	for (size_t k = 0; k < sizeof(kind) / sizeof(kind[0]); k++) {
		GLint own = 0;
		glGetIntegerv(kind[k].bound, &own);
		glBindTexture(kind[k].target, 0);
		if (kind[k].target == GL_TEXTURE_CUBE_MAP)
			for (GLenum side = 0; side < 6; side++)
				glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + side, 0, GL_RGBA, 0, 0, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		else if (kind[k].target == GL_TEXTURE_2D)
			glTexImage2D(kind[k].target, 0, GL_RGBA, 0, 0, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		else
			glTexImage3D(kind[k].target, 0, GL_RGBA, 0, 0, 0, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		/* in use until the caller lets go of it; a name that is deleted must not come to life again */
		if (was == ctx && own && glIsTexture((GLuint)own))
			glBindTexture(kind[k].target, (GLuint)own);
	}
	for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; i++)
		;   /* a context of version 2 has only two of the four kinds */
	if (was != ctx && !eglMakeCurrent(dpy, draw, read, was))
		NX2_LOGE(GFX, 16341, "back to context %p: EGL %#x", was, (unsigned)eglGetError());
}

static EGLBoolean guest_egl_destroy_context(EGLDisplay dpy, EGLContext ctx)
{
	if (ctx != EGL_NO_CONTEXT)
		forget_nameless(dpy, ctx);
	return destroy(CONTEXT, dpy, ctx, NULL);
}

static EGLBoolean guest_egl_make_current(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx)
{
	if (__atomic_load_n(&closing, __ATOMIC_ACQUIRE) &&
	    (draw != EGL_NO_SURFACE || read != EGL_NO_SURFACE || ctx != EGL_NO_CONTEXT))
		return EGL_FALSE;
	if (!eglMakeCurrent(dpy, draw, read, ctx))
		return EGL_FALSE;
	current_shared = NULL;
	if (ctx) {
		pthread_mutex_lock(&lock);
		struct program *p = owner(0);
		if (p && contains(&p->shared, ctx))
			current_shared = p;
		pthread_mutex_unlock(&lock);
	}
	return EGL_TRUE;
}

static EGLSurface guest_egl_create_pbuffer_surface(EGLDisplay dpy, EGLConfig config, const EGLint *attrib_list)
{
	if (__atomic_load_n(&closing, __ATOMIC_ACQUIRE))
		return EGL_NO_SURFACE;
	EGLSurface s = eglCreatePbufferSurface(dpy, config, attrib_list);
	if (s != EGL_NO_SURFACE && !track(SURFACE, dpy, s, NULL)) {
		if (!eglDestroySurface(dpy, s))
			NX2_LOGE(GFX, 16332, "surface rollback: EGL %#x", eglGetError());
		return EGL_NO_SURFACE;
	}
	return s;
}

static EGLBoolean guest_egl_destroy_surface(EGLDisplay dpy, EGLSurface surface)
{
	return destroy(SURFACE, dpy, surface, NULL);
}

static EGLSync guest_egl_create_sync(EGLDisplay dpy, EGLenum type, const EGLAttrib *attrib_list)
{
	if (__atomic_load_n(&closing, __ATOMIC_ACQUIRE))
		return EGL_NO_SYNC;
	EGLSync s = eglCreateSync(dpy, type, attrib_list);
	if (s != EGL_NO_SYNC && !track(SYNC, dpy, s, NULL)) {
		if (!eglDestroySync(dpy, s))
			NX2_LOGE(GFX, 16330, "sync rollback: EGL %#x", eglGetError());
		return EGL_NO_SYNC;
	}
	return s;
}

static EGLBoolean guest_egl_destroy_sync(EGLDisplay dpy, EGLSync sync)
{
	return destroy(SYNC, dpy, sync, NULL);
}

static EGLSyncKHR guest_egl_create_sync_khr(EGLDisplay dpy, EGLenum type, const EGLint *attrib_list)
{
	if (__atomic_load_n(&closing, __ATOMIC_ACQUIRE))
		return EGL_NO_SYNC_KHR;
	PFNEGLCREATESYNCKHRPROC fn = (PFNEGLCREATESYNCKHRPROC)eglGetProcAddress("eglCreateSyncKHR");
	if (!fn)
		return EGL_NO_SYNC_KHR;
	EGLSyncKHR s = fn(dpy, type, attrib_list);
	if (s != EGL_NO_SYNC_KHR && !track(SYNC, dpy, s, NULL)) {
		if (!eglDestroySync(dpy, (EGLSync)s))
			NX2_LOGE(GFX, 16330, "sync rollback: EGL %#x", eglGetError());
		return EGL_NO_SYNC_KHR;
	}
	return s;
}

static EGLSyncKHR guest_egl_create_sync64_khr(EGLDisplay dpy, EGLenum type, const EGLAttribKHR *attrib_list)
{
	if (__atomic_load_n(&closing, __ATOMIC_ACQUIRE))
		return EGL_NO_SYNC_KHR;
	PFNEGLCREATESYNC64KHRPROC fn = (PFNEGLCREATESYNC64KHRPROC)eglGetProcAddress("eglCreateSync64KHR");
	if (!fn)
		return EGL_NO_SYNC_KHR;
	EGLSyncKHR s = fn(dpy, type, attrib_list);
	if (s != EGL_NO_SYNC_KHR && !track(SYNC, dpy, s, NULL)) {
		if (!eglDestroySync(dpy, (EGLSync)s))
			NX2_LOGE(GFX, 16330, "sync rollback: EGL %#x", eglGetError());
		return EGL_NO_SYNC_KHR;
	}
	return s;
}

static EGLBoolean guest_egl_destroy_sync_khr(EGLDisplay dpy, EGLSyncKHR sync)
{
	PFNEGLDESTROYSYNCKHRPROC fn = (PFNEGLDESTROYSYNCKHRPROC)eglGetProcAddress("eglDestroySyncKHR");
	return destroy(SYNC, dpy, sync, fn);
}

static EGLBoolean guest_release_thread(void)
{
	EGLBoolean ok = eglReleaseThread();
	if (ok)
		current_shared = NULL;
	return ok;
}

static int destroy_sync(void *dpy, void *h)
{
	EGLBoolean ok = eglDestroySync((EGLDisplay)dpy, (EGLSync)h);
	if (!ok)
		NX2_LOGW(GFX, 16330, "leaked eglDestroySync(%p) rc=%#x", h, (unsigned)eglGetError());
	return ok ? 1 : 0;
}

static int destroy_ctx(void *dpy, void *h)
{
	if (__atomic_load_n(&closing, __ATOMIC_ACQUIRE))   /* at the end of S5 it once went no further (run 0025) */
		NX2_LOGW(GFX, 16335, "eglDestroyContext(%p)", h);
	nx2p_note("eglDestroyContext(%p)", h);
	forget_nameless((EGLDisplay)dpy, (EGLContext)h);
	EGLBoolean ok = eglDestroyContext((EGLDisplay)dpy, (EGLContext)h);
	if (!ok)
		NX2_LOGW(GFX, 16331, "leaked eglDestroyContext(%p) rc=%#x", h, (unsigned)eglGetError());
	return ok ? 1 : 0;
}

static int destroy_surf(void *dpy, void *h)
{
	EGLBoolean ok = eglDestroySurface((EGLDisplay)dpy, (EGLSurface)h);
	if (!ok)
		NX2_LOGW(GFX, 16332, "leaked eglDestroySurface(%p) rc=%#x", h, (unsigned)eglGetError());
	return ok ? 1 : 0;
}

/* Only guest entry points pass here. In particular a gralloc texture borrowed
 * by an app has no entry. Private groups die with their last context. */
static int remember(enum glkind kind, uintptr_t id)
{
	struct program *p = current_shared;
	if (!p || !id)
		return 1;
	pthread_mutex_lock(&lock);
	if (p->count == p->capacity) {
		size_t n = p->capacity ? 2 * p->capacity : 64;
		struct glname *names = realloc(p->names, n * sizeof(*names));
		if (!names) {
			pthread_mutex_unlock(&lock);
			NX2_LOGE(GFX, 16338, "out of memory tracking GL objects for pid %d", p->pid);
			return 0;
		}
		p->names = names;
		p->capacity = n;
	}
	p->names[p->count++] = (struct glname){ kind, id };
	pthread_mutex_unlock(&lock);
	return 1;
}

/* Forget before deletion can make the name available to a different guest. */
static void forget(enum glkind kind, uintptr_t id)
{
	struct program *p = current_shared;
	if (!p || !id)
		return;
	pthread_mutex_lock(&lock);
	for (size_t i = p->count; i; i--)
		if (p->names[i - 1].kind == kind && p->names[i - 1].id == id) {
			p->names[i - 1] = p->names[--p->count];
			break;
		}
	pthread_mutex_unlock(&lock);
}

#define OBJECTS(kind, suffix) \
	static void gen_##suffix(GLsizei n, GLuint *ids) \
	{ \
		if (current_shared && n > 0) \
			memset(ids, 0, (size_t)n * sizeof(*ids)); \
		glGen##suffix(n, ids); \
		for (GLsizei i = 0; current_shared && i < n; i++) \
			if (!remember(kind, ids[i])) { \
				glDelete##suffix(1, &ids[i]); \
				ids[i] = 0; \
			} \
	} \
	static void delete_##suffix(GLsizei n, const GLuint *ids) \
	{ \
		for (GLsizei i = 0; current_shared && i < n; i++) \
			forget(kind, ids[i]); \
		glDelete##suffix(n, ids); \
	}
OBJECTS(TEXTURE, Textures)
OBJECTS(BUFFER, Buffers)
OBJECTS(RENDERBUFFER, Renderbuffers)
OBJECTS(SAMPLER, Samplers)
/* By the standard each context has its own framebuffers. In Mesa they are the whole group's, like textures, and what is
 * attached to them stays as long as they do. Nobody deletes those of a game that is ended: 26 MiB stayed after each
 * start of a game, and after 14 of them no program got a picture any more (run 0071). */
OBJECTS(FRAMEBUFFER, Framebuffers)
#undef OBJECTS

static GLuint new_program(GLuint id)
{
	if (remember(PROGRAM, id))
		return id;
	glDeleteProgram(id);
	return 0;
}
static GLuint create_program(void) { return new_program(glCreateProgram()); }
static GLuint shader_program(GLenum type, GLsizei n, const GLchar *const *src)
{
	return new_program(glCreateShaderProgramv(type, n, src));
}
static GLuint create_shader(GLenum type)
{
	GLuint id = glCreateShader(type);
	if (remember(SHADER, id))
		return id;
	glDeleteShader(id);
	return 0;
}
static GLsync fence_sync(GLenum cond, GLbitfield flags)
{
	GLsync s = glFenceSync(cond, flags);
	if (remember(FENCE, (uintptr_t)s))
		return s;
	glDeleteSync(s);
	return NULL;
}
static void delete_program(GLuint id) { forget(PROGRAM, id); glDeleteProgram(id); }
static void delete_shader(GLuint id) { forget(SHADER, id); glDeleteShader(id); }
static void delete_sync(GLsync s) { forget(FENCE, (uintptr_t)s); glDeleteSync(s); }

static void delete_names(void *arg)
{
	struct program *p = arg;
	for (size_t i = 0; i < p->count; i++) {
		GLuint id = (GLuint)p->names[i].id;
		switch (p->names[i].kind) {
		case TEXTURE: glDeleteTextures(1, &id); break;
		case BUFFER: glDeleteBuffers(1, &id); break;
		case RENDERBUFFER: glDeleteRenderbuffers(1, &id); break;
		case FRAMEBUFFER:
			if (!nx2_gl_own_framebuffer || !nx2_gl_own_framebuffer(id))   /* only where they are not the group's */
				glDeleteFramebuffers(1, &id);
			break;
		case SAMPLER: glDeleteSamplers(1, &id); break;
		case PROGRAM: glDeleteProgram(id); break;
		case SHADER: glDeleteShader(id); break;
		case FENCE: glDeleteSync((GLsync)p->names[i].id); break;
		}
	}
	GLenum err = glGetError();
	if (err)
		NX2_LOGE(GFX, 16339, "pid %d: deleting %zu shared names: GL %#x", p->pid, p->count, err);
	else
		NX2_LOGI(GFX, 16338, "pid %d: released %zu shared GL names", p->pid, p->count);
}

static void clean_names(struct program *p)
{
	if (!p->count)
		return;
	int rc = nx2_gl_cleanup ? nx2_gl_cleanup(delete_names, p) : -ENOSYS;
	if (rc)
		NX2_LOGE(GFX, 16339, "pid %d: %zu GL names left until group teardown, rc=%d", p->pid, p->count, rc);
	p->count = 0;
}

void nx2h_egl_counts(struct nx2h_egl_counts *c)
{
	memset(c, 0, sizeof(*c));
	unsigned *const to[] = {
		[TEXTURE] = &c->textures, [BUFFER] = &c->buffers, [RENDERBUFFER] = &c->renderbuffers, [SAMPLER] = &c->samplers,
		[FRAMEBUFFER] = &c->framebuffers,
		[PROGRAM] = &c->shaders, [SHADER] = &c->shaders, [FENCE] = &c->fences,
	};
	pthread_mutex_lock(&lock);
	for (int gone = 0; gone < 2; gone++)
		for (const struct program *p = gone ? dead : live; p; p = p->next) {
			c->programs++;
			c->contexts += (unsigned)p->left.ctxs.len;
			c->surfaces += (unsigned)p->left.surfs.len;
			c->syncs += (unsigned)p->left.syncs.len;
			for (size_t i = 0; i < p->count; i++)
				++*to[p->names[i].kind];
		}
	pthread_mutex_unlock(&lock);
}

void nx2h_egl_program_ended(int pid)
{
	pthread_mutex_lock(&lock);
	struct program **at = &live;
	while (*at && (*at)->pid != pid)
		at = &(*at)->next;
	if (*at && pid > 0) {
		struct program *p = *at;
		*at = p->next;
		p->next = dead;
		dead = p;
	}
	pthread_mutex_unlock(&lock);
}

/* Only one EGL object per frame. Never borrow another thread's context. */
int nx2h_egl_reap(void)
{
	pthread_mutex_lock(&lock);
	struct program *p = dead;
	EGLDisplay d = shown;
	if (!p || d == EGL_NO_DISPLAY || __atomic_load_n(&closing, __ATOMIC_ACQUIRE)) {
		pthread_mutex_unlock(&lock);
		return 0;
	}
	dead = p->next;
	pthread_mutex_unlock(&lock);

	clean_names(p);
	struct nx2_egl_tracker *t = &p->left;
	void *h;
	int ok = 0;
	if ((h = nx2_egl_list_pop(&t->syncs)))
		ok = destroy_sync(d, h);
	else if ((h = nx2_egl_list_pop(&t->ctxs)))
		ok = destroy_ctx(d, h);
	else if ((h = nx2_egl_list_pop(&t->surfs)))
		ok = destroy_surf(d, h);
	if (ok)
		NX2_LOGI(GFX, 16334, "program %d ended, reaped EGL handle %p", p->pid, h);
	if (t->syncs.len || t->ctxs.len || t->surfs.len) {
		pthread_mutex_lock(&lock);
		p->next = dead;
		dead = p;
		pthread_mutex_unlock(&lock);
	} else {
		discard(p);
	}
	return 1;
}

static EGLBoolean nothing_current(EGLDisplay d)
{
	if (eglGetCurrentContext() == EGL_NO_CONTEXT && eglGetCurrentSurface(EGL_DRAW) == EGL_NO_SURFACE &&
	    eglGetCurrentSurface(EGL_READ) == EGL_NO_SURFACE)
		return EGL_TRUE;
	return eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}

void nx2h_egl_thread_fini(void)
{
	if (!nx2h_egl_is_open())
		return;
	/* under the lock: a straggler must not touch a display that is being closed */
	pthread_mutex_lock(&lock);
	if (shown != EGL_NO_DISPLAY) {
		/* The display thread cannot finish work submitted by this context. */
		if (eglGetCurrentContext() != EGL_NO_CONTEXT)
			glFinish();
		if (!nothing_current(shown))
			NX2_LOGE(GFX, 16337, "unbind on thread exit: EGL %#x", eglGetError());
		if (!guest_release_thread())
			NX2_LOGE(GFX, 16337, "release on thread exit: EGL %#x", eglGetError());
	}
	pthread_mutex_unlock(&lock);
}

void nx2h_egl_stop(void) { __atomic_store_n(&closing, 1, __ATOMIC_RELEASE); }

void nx2h_egl_close(void)
{
	nx2h_egl_stop();
	pthread_mutex_lock(&lock);
	EGLDisplay d = shown;
	struct program *rest = live;
	if (dead) {
		struct program **tail = &rest;
		while (*tail)
			tail = &(*tail)->next;
		*tail = dead;
	}
	live = dead = NULL;
	__atomic_store_n(&shown, EGL_NO_DISPLAY, __ATOMIC_RELEASE);
	pthread_mutex_unlock(&lock);
	if (d == EGL_NO_DISPLAY)
		return;
	if (!nothing_current(d))
		NX2_LOGE(GFX, 16337, "unbind on display close: EGL %#x", eglGetError());
	current_shared = NULL;
	int still = 0;
	while (rest) {
		struct program *p = rest;
		rest = p->next;
		struct nx2_egl_tracker *t = &p->left;
		still += p->refs;
		if (t->syncs.len || t->ctxs.len || t->surfs.len) {
			size_t fail = 0;
			NX2_LOGW(GFX, 16329, "pid %d left %zu syncs, %zu contexts and %zu surfaces (%d users)",
				 p->pid, t->syncs.len, t->ctxs.len, t->surfs.len, p->refs);
			size_t n = nx2_egl_tracker_drain(t, d, NULL, destroy_sync, destroy_ctx, destroy_surf, &fail);
			NX2_LOGI(GFX, 16333, "%zu of them destroyed, %zu not", n - fail, fail);
		}
		discard(p);
	}
	NX2_OP(GFX, 16314, "eglTerminate(), %d users", still);
	if (!eglTerminate(d))
		NX2_LOGW(GFX, 16315, "eglTerminate failed: %#x", (unsigned)eglGetError());
	if (!eglReleaseThread())
		NX2_LOGE(GFX, 16337, "release on display close: EGL %#x", eglGetError());
}

static __eglMustCastToProperFunctionPointerType proc_address(const char *name)
{
	return (__eglMustCastToProperFunctionPointerType)nx2h_egl_symbol(name);
}

void *nx2h_egl_symbol(const char *name)
{
	static const struct { const char *name; void *f; } own[] = {
		{ "nx2gpu_egl_acquire", (void *)acquire }, { "nx2gpu_egl_release", (void *)release },
		{ "eglGetProcAddress", (void *)proc_address },
		/* what guests make is noted, it goes with them */
		{ "eglCreateContext", (void *)guest_egl_create_context }, { "eglDestroyContext", (void *)guest_egl_destroy_context },
		{ "eglMakeCurrent", (void *)guest_egl_make_current },
		{ "eglCreatePbufferSurface", (void *)guest_egl_create_pbuffer_surface },
		{ "eglDestroySurface", (void *)guest_egl_destroy_surface },
		{ "eglCreateSync", (void *)guest_egl_create_sync }, { "eglDestroySync", (void *)guest_egl_destroy_sync },
		{ "eglCreateSyncKHR", (void *)guest_egl_create_sync_khr }, { "eglCreateSync64KHR", (void *)guest_egl_create_sync64_khr },
		{ "eglDestroySyncKHR", (void *)guest_egl_destroy_sync_khr },
#define PAIR(s) { "glGen" #s, (void *)gen_##s }, { "glDelete" #s, (void *)delete_##s }
		PAIR(Textures), PAIR(Buffers), PAIR(Renderbuffers), PAIR(Framebuffers), PAIR(Samplers),
#undef PAIR
		{ "glCreateProgram", (void *)create_program }, { "glDeleteProgram", (void *)delete_program },
		{ "glCreateShader", (void *)create_shader }, { "glDeleteShader", (void *)delete_shader },
		{ "glCreateShaderProgramv", (void *)shader_program },
		{ "glFenceSync", (void *)fence_sync }, { "glDeleteSync", (void *)delete_sync },
#define F(f) { #f, (void *)f }
		F(eglGetError), F(eglQueryString), F(eglGetConfigs), F(eglChooseConfig), F(eglGetConfigAttrib), F(eglBindAPI), F(eglQueryAPI),
		F(eglGetCurrentContext), F(eglGetCurrentDisplay), F(eglGetCurrentSurface), F(eglQueryContext), F(eglQuerySurface),
		F(eglClientWaitSync), F(eglWaitSync), F(eglGetSyncAttrib), F(eglWaitGL), F(eglWaitNative), F(eglWaitClient),
		{ "eglReleaseThread", (void *)guest_release_thread },
#undef F
	};
	if (!name || !*name)
		return NULL;
	for (size_t i = 0; i < sizeof(own) / sizeof(*own); i++)
		if (!strcmp(own[i].name, name))
			return own[i].f;
	return !strncmp(name, "gl", 2) || !strncmp(name, "egl", 3) ? (void *)eglGetProcAddress(name) : NULL;
}
