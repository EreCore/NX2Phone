/* SPDX-License-Identifier: GPL-2.0-or-later
 * A program ends that has drawn with textures in several of its contexts, one of
 * them the texture without a name (0). The driver keeps a view of a texture for
 * each context, and when a context goes it gives back those of all textures that
 * have a name. The one without is forgotten: the last context of the group found
 * a view of a context that was long gone, and the end of the phone crashed.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <EGL/egl.h>
#include <GLES3/gl3.h>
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

enum { ROUNDS = 24, CONTEXTS = 3, SIDE = 16 };
static EGLDisplay d;
static EGLConfig cfg;

static EGLContext bind_guest(EGLContext share)
{
	const EGLint attr[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLContext ctx = G(eglCreateContext)(d, cfg, share, attr);
	CHECK(ctx && G(eglMakeCurrent)(d, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx));
	return ctx;
}

static GLuint shader(GLenum kind, const char *text)
{
	GLuint s = G(glCreateShader)(kind);
	GLint ok = 0;
	glShaderSource(s, 1, &text, NULL);
	glCompileShader(s);
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	CHECK(ok);
	return s;
}

static GLuint picture(int filled, int named)
{
	static unsigned char white[SIDE * SIDE * 4];
	for (size_t i = 0; i < sizeof(white); i++)
		white[i] = 255;
	GLuint t = 0;
	if (named)
		G(glGenTextures)(1, &t);
	glBindTexture(GL_TEXTURE_2D, t);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIDE, SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, filled ? white : NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	return t;
}

/* draws with the texture into one of its own, and leaves the texture bound */
static void draw(GLuint from)
{
	GLuint to = picture(0, 1), fbo, vao, p = G(glCreateProgram)();
	glAttachShader(p, shader(GL_VERTEX_SHADER, "#version 300 es\nvoid main() { vec2 v = vec2(gl_VertexID & 1, gl_VertexID >> 1);"
		" gl_Position = vec4(v * 4.0 - 1.0, 0, 1); }"));
	glAttachShader(p, shader(GL_FRAGMENT_SHADER, "#version 300 es\nprecision mediump float; uniform sampler2D s; out vec4 c;"
		" void main() { c = texture(s, vec2(0.5)); }"));
	glLinkProgram(p);
	glUseProgram(p);
	glGenVertexArrays(1, &vao);
	glBindVertexArray(vao);
	glGenFramebuffers(1, &fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, to, 0);
	CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
	glViewport(0, 0, SIDE, SIDE);
	glBindTexture(GL_TEXTURE_2D, from);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	unsigned char got[4] = { 0 };
	glReadPixels(SIDE / 2, SIDE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, got);
	CHECK(got[0] == 255 && glGetError() == GL_NO_ERROR);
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
	for (int i = 0; i < ROUNDS; i++) {
		pid = 100 + i;
		GLuint shared = 0;
		for (int k = 0; k < CONTEXTS; k++) {
			bind_guest(nx2h_buf_share_context());
			if (!shared)
				shared = picture(1, 1);
			draw(shared);
			picture(1, 0);
			draw(0);
			/* a program that tidies up itself does no better */
			if (k == CONTEXTS - 1 && i & 1)
				CHECK(G(eglDestroyContext)(d, eglGetCurrentContext()));
		}
		nx2h_egl_thread_fini();
		nx2h_egl_program_ended(pid);
		/* the last one is left for the end, as when the phone is switched off */
		while (i < ROUNDS - 1 && nx2h_egl_reap())
			;
	}
	pid = 0;
	nx2_buffers_fini();
	nx2h_egl_close();
	puts("a texture drawn with in several contexts of a program that ended: OK");
	return 0;
}
