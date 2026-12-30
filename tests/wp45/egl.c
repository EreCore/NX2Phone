/* SPDX-License-Identifier: GPL-2.0-or-later
 * Make Mesa reject the worker's EGL binding and check that startup returns.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <EGL/egl.h>
#include <stdio.h>
#include "buffers_os.h"

static pthread_t caller;
static int inject;
static EGLint bind_error;

extern EGLBoolean __real_eglBindAPI(EGLenum api);

EGLBoolean __wrap_eglBindAPI(EGLenum api)
{
	if (!inject || pthread_equal(caller, pthread_self()))
		return __real_eglBindAPI(api);

	/* Leave context creation alone. Only the worker gets an invalid API. */
	EGLBoolean ok = __real_eglBindAPI(EGL_NONE);
	bind_error = eglGetError();
	fprintf(stderr, "worker eglBindAPI returned %d, EGL error %#x\n", ok, bind_error);
	return ok;
}

int main(void)
{
	struct nx2_buffers_config cfg = { .headless_gl = 1 };
	int image, fence, fallback;
	caller = pthread_self();
	struct nx2_gl_backend *gl = nx2_gl_backend_start(&cfg, &image, &fence, &fallback);
	if (!gl) {
		fprintf(stderr, "FAIL control startup, EGL error %#x\n", eglGetError());
		return 1;
	}
	nx2_gl_backend_stop(gl);
	fprintf(stderr, "OK control startup and shutdown\n");

	inject = 1;
	gl = nx2_gl_backend_start(&cfg, &image, &fence, &fallback);
	if (gl || bind_error != EGL_BAD_PARAMETER) {
		fprintf(stderr, "FAIL backend=%p worker error=%#x\n", (void *)gl, bind_error);
		nx2_gl_backend_stop(gl);
		return 1;
	}
	fprintf(stderr, "OK startup returned after worker error\n");
	return 0;
}
