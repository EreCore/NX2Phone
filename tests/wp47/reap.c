/* SPDX-License-Identifier: GPL-2.0-or-later
 * Guest objects must disappear while another member of the same share group keeps drawing.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#include "../../gfx/buffers.h"
#include "../../host/common/gpu_egl.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s, EGL %#x GL %#x\n", \
	__LINE__, #c, eglGetError(), glGetError()); exit(1); } } while (0)
#define G(fn) ((__typeof__(&fn))nx2h_egl_symbol(#fn))

static _Thread_local int pid;
int nx2_guest_pid(void) { return pid; }
void *nx2h_gpu_symbol(const char *name) { return nx2h_egl_symbol(name); }

static EGLDisplay d;
static EGLConfig cfg;
static pthread_barrier_t phase;
enum { COUNT = 100, ROUNDS = 32 };
struct objects {
	GLuint texture[COUNT], buffer, renderbuffer, sampler, program, shader, framebuffer;
	GLsync fence;
};

static EGLContext bind_guest(EGLContext share)
{
	const EGLint attr[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLContext ctx = G(eglCreateContext)(d, cfg, share, attr);
	CHECK(ctx && G(eglMakeCurrent)(d, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx));
	return ctx;
}

static void allocate(struct objects *o)
{
	PFNEGLGETPROCADDRESSPROC lookup = G(eglGetProcAddress);
	((PFNGLGENTEXTURESPROC)lookup("glGenTextures"))(COUNT, o->texture);
	for (int i = 0; i < COUNT; i++) {
		glBindTexture(GL_TEXTURE_2D, o->texture[i]);
		glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 8, 8);
	}
	G(glGenBuffers)(1, &o->buffer);
	glBindBuffer(GL_ARRAY_BUFFER, o->buffer);
	glBufferData(GL_ARRAY_BUFFER, 4096, NULL, GL_STATIC_DRAW);
	G(glGenRenderbuffers)(1, &o->renderbuffer);
	glBindRenderbuffer(GL_RENDERBUFFER, o->renderbuffer);
	G(glGenSamplers)(1, &o->sampler);
	/* In Mesa it belongs to the group as well, and what is attached to it stays as long */
	G(glGenFramebuffers)(1, &o->framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, o->framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, o->texture[0], 0);
	o->program = G(glCreateProgram)();
	o->shader = G(glCreateShader)(GL_VERTEX_SHADER);
	o->fence = G(glFenceSync)(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	CHECK(o->fence && glGetError() == GL_NO_ERROR);
}

static void verify(const struct objects *o, GLboolean live)
{
	for (int i = 0; i < COUNT; i++)
		CHECK(glIsTexture(o->texture[i]) == live);
	CHECK(glIsBuffer(o->buffer) == live);
	CHECK(glIsRenderbuffer(o->renderbuffer) == live);
	CHECK(glIsFramebuffer(o->framebuffer) == live);
	CHECK(glIsSampler(o->sampler) == live);
	CHECK(glIsProgram(o->program) == live && glIsShader(o->shader) == live);
	CHECK(glIsSync(o->fence) == live);
	CHECK(glGetError() == GL_NO_ERROR);
}

static void cross(void)
{
	int r = pthread_barrier_wait(&phase);
	CHECK(!r || r == PTHREAD_BARRIER_SERIAL_THREAD);
}

static struct objects lost;

static void *survivor(void *arg)
{
	pid = 7;
	EGLContext ctx = bind_guest(nx2h_buf_share_context());
	struct objects own;
	allocate(&own);
	for (int i = 0; i < ROUNDS; i++) {
		cross();
		verify(&lost, GL_TRUE);
		cross();
		for (int j = 0; j < COUNT; j++)
			glBindTexture(GL_TEXTURE_2D, own.texture[j]);
		cross();
		CHECK(eglGetCurrentContext() == ctx);
		verify(&lost, GL_FALSE);
		verify(&own, GL_TRUE);
		cross();
	}
	nx2h_egl_thread_fini();
	nx2h_egl_program_ended(pid);
	return NULL;
}

int main(void)
{
	CHECK(!nx2h_egl_open());
	d = nx2h_egl_display();
	const EGLint attrs[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE };
	EGLint count;
	CHECK(eglChooseConfig(d, attrs, &cfg, 1, &count) && count == 1);
	struct nx2_buffers_config config = {
		.backend = NX2_BUF_BACKEND_GL_SHARED, .headless_gl = 1, .use_external_egl_dpy = 1,
	};
	CHECK(!nx2_buffers_init(&config) && nx2h_buf_share_context());
	pthread_t other;
	CHECK(!pthread_barrier_init(&phase, NULL, 2));
	CHECK(!pthread_create(&other, NULL, survivor, NULL));
	for (int i = 0; i < ROUNDS; i++) {
		pid = 42;
		EGLContext first = bind_guest(nx2h_buf_share_context());
		GLuint temp;
		G(glGenTextures)(1, &temp);
		G(glDeleteTextures)(1, &temp);
		EGLContext second = bind_guest(first);
		allocate(&lost);
		nx2h_egl_thread_fini();
		if (i & 1) {
			CHECK(G(eglDestroyContext)(d, second));
			CHECK(G(eglDestroyContext)(d, first));
		}
		nx2h_egl_program_ended(pid);
		nx2h_egl_program_ended(pid);
		/* Even a reused PID owns a fresh set. Private names can coincide numerically. */
		EGLContext own = bind_guest(i & 2 ? EGL_NO_CONTEXT : nx2h_buf_share_context());
		struct objects next;
		allocate(&next);
		cross();
		cross();
		int steps = 0;
		while (nx2h_egl_reap())
			CHECK(++steps <= 4);
		CHECK(eglGetCurrentContext() == own);
		verify(&next, GL_TRUE);
		cross();
		cross();
		nx2h_egl_thread_fini();
		nx2h_egl_program_ended(pid);
		while (nx2h_egl_reap())
			CHECK(++steps <= 6);
	}
	CHECK(!pthread_join(other, NULL));
	CHECK(!pthread_barrier_destroy(&phase));
	pid = 0;
	nx2_buffers_fini();
	nx2h_egl_close();
	puts("shared and private contexts, concurrent survivor, reused PID: OK");
	return 0;
}
