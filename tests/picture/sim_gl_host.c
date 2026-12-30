/* SPDX-License-Identifier: GPL-2.0-or-later
 * The simulator's GPU: Mesa for ARM64 (tools/simgraphics/fetch.py), drawing
 * in software inside the same process, reached by the guest's EGL driver just
 * like OunceVK on the console. gfx/buffers.c is the one of the console.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * It is made as poor as the console is measured to be: no EGLImage, no EGL
 * fences, only contexts that share. NX2SIM_GL=images gives it images.
 * NX2SIM_PICTURES=<folder>: every picture that differs from the one before is
 * written there (at most 400).
 */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../gfx/buffers.h"
#include "../../host/common/gpu_egl.h"
#include "nx2diag.h"
#include "nx2gpu.h"

static int with_images, registered;
static uint32_t last_crc;
static unsigned written;
static uint32_t *pixels;

static const char *poor_query(EGLDisplay d, EGLint what)
{
	static char list[4096];
	const char *all = eglQueryString(d, what);
	if (what != EGL_EXTENSIONS || !all)
		return all;
	char *copy = strdup(all), *save = NULL;
	list[0] = 0;
	for (char *w = copy ? strtok_r(copy, " ", &save) : NULL; w; w = strtok_r(NULL, " ", &save))
		if (!strstr(w, "_image") && !strstr(w, "_sync") && strlen(list) + strlen(w) + 2 < sizeof(list))
			strcat(strcat(list, w), " ");
	free(copy);
	return list;
}
static EGLSync no_sync(EGLDisplay d, EGLenum t, const EGLAttrib *a) { (void)d; (void)t; (void)a; return EGL_NO_SYNC; }

/* As on the console: this makes the GPU known, and only nx2h_gpu_open() opens
 * the display. NX2SIM_GL=closed: the display does not open for guests, which is
 * what kept the console black on 26 December 2026. */
int nx2h_gpu_init(void)
{
	const char *way = getenv("NX2SIM_GL");
	with_images = way && !strcmp(way, "images");
	registered = 1;
	return 0;
}

int nx2h_gpu_open(void)
{
	const char *way = getenv("NX2SIM_GL");
	if (way && !strcmp(way, "closed"))
		return 0;
	return nx2h_gpu_init() || nx2h_egl_open() ? -1 : 0;
}

void nx2h_gpu_present_close(void) {}
void nx2h_gpu_fini(void)
{
	nx2h_egl_close();
	registered = 0;
}
void nx2h_gpu_thread_fini(void) { nx2h_egl_thread_fini(); }

void nx2h_gpu_info(struct nx2_gpu_info *out)
{
	memset(out, 0, sizeof(*out));
	out->abi_version = NX2_GPU_ABI_VERSION;
	if (!registered)
		return;
	if (nx2h_egl_is_open())
		out->flags = NX2_GPU_FLAG_EGL_GLES;
	snprintf(out->backend, sizeof(out->backend), "sim-mesa");
	snprintf(out->device_name, sizeof(out->device_name), "Mesa in software");
}

void *nx2h_gpu_symbol(const char *name)
{
	static const struct { const char *n; void *f; } buffers[] = {
		{ "nx2h_buf_image", (void *)nx2h_buf_image }, { "nx2h_buf_share_context", (void *)nx2h_buf_share_context },
		{ "nx2h_buf_texture", (void *)nx2h_buf_texture },
		{ "nx2h_buf_gpu_begin", (void *)nx2h_buf_gpu_begin }, { "nx2h_buf_gpu_end", (void *)nx2h_buf_gpu_end },
	};
	if (!name || !registered)
		return NULL;
	if (!with_images) {
		if (!strcmp(name, "eglQueryString"))
			return (void *)poor_query;
		if (!strcmp(name, "eglCreateSync") || !strcmp(name, "eglCreateSyncKHR"))
			return (void *)no_sync;
		if (strstr(name, "EGLImage") || !strcmp(name, "eglCreateImageKHR"))
			return NULL;
	}
	for (size_t i = 0; i < sizeof(buffers) / sizeof(*buffers); i++)
		if (!strcmp(buffers[i].n, name))
			return buffers[i].f;
	return nx2h_egl_symbol(name);
}

static void on_present(uint64_t seq, uint64_t id, uint32_t crc, uint64_t ns, void *user)
{
	const char *dir = user;
	const size_t n = (size_t)NX2P_SCR_DEFAULT_W * NX2P_SCR_DEFAULT_H;
	uint64_t frame = 0;
	char path[512];
	(void)crc;
	if (!pixels || nx2_buffers_read_presented(pixels, n * 4, &frame, NULL))
		return;
	uint32_t c = nx2_buffers_crc32(pixels, n * 4);
	if (c == last_crc && written)
		return;
	last_crc = c;
	fprintf(stderr, "PICTURE %llu buffer %llu crc %08x ms %llu\n", (unsigned long long)seq, (unsigned long long)id, c,
		(unsigned long long)(ns / 1000000));
	if (!dir || written >= 400)
		return;
	snprintf(path, sizeof(path), "%s/picture-%04llu.ppm", dir, (unsigned long long)seq);
	FILE *f = fopen(path, "wb");
	if (!f) {
		perror(path);
		return;
	}
	fprintf(f, "P6\n%u %u\n255\n", NX2P_SCR_DEFAULT_W, NX2P_SCR_DEFAULT_H);
	for (size_t i = 0; i < n; i++)
		fwrite(&pixels[i], 1, 3, f);
	fclose(f);
	written++;
}

/* called by nx2run */
int nx2run_host_start(void)
{
	struct nx2_buffers_config cfg = { .headless_gl = 1, .pace_60hz = -1, .capture_presented = 1,
					  .on_present = on_present, .on_present_user = getenv("NX2SIM_PICTURES") };
	struct nx2_buffers_stats st;
	if (nx2h_gpu_init() || nx2h_gpu_open())
		return -1;
	cfg.backend = with_images ? NX2_BUF_BACKEND_GL_EGLIMAGE : NX2_BUF_BACKEND_GL_SHARED;
	pixels = malloc((size_t)NX2P_SCR_DEFAULT_W * NX2P_SCR_DEFAULT_H * 4);
	int r = nx2_buffers_init(&cfg);
	nx2_buffers_stats(&st);
	fprintf(stderr, "nx2run: buffers %d, images %d, shared contexts %d, copies %d\n", r, st.has_egl_image, st.using_shared_contexts, st.using_cpu_fallback);
	return r || !st.gl_active ? -1 : 0;
}

void nx2run_host_stop(void)
{
	struct nx2_buffers_stats st;
	nx2_buffers_stats(&st);
	fprintf(stderr, "nx2run: %llu buffers, %llu still there, %llu pictures shown, %llu lost, %llu invalid accesses\n",
		(unsigned long long)st.alloc_count, (unsigned long long)st.live_count, (unsigned long long)st.presents_shown,
		(unsigned long long)st.presents_dropped, (unsigned long long)st.invalid_transitions);
	nx2_buffers_fini();
	nx2h_gpu_fini();
}
