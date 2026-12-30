/* SPDX-License-Identifier: GPL-2.0-or-later
 * Simulator-mode tests for gfx/buffers.c: 60 Hz VSync clock (idle & active),
 * max-2 queue bound, zero lost frames, PPM row-0-top export, checksum logging,
 * invalid state transitions, and dock state reporting.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../../gfx/buffers.h"
#include "../../diag/include/nx2diag.h"

static int g_fails;

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL [%d]: %s\n", __LINE__, (msg)); \
		g_fails++; \
	} \
} while (0)

static uint64_t mono_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static uint32_t rgba_pixel(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
	return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24);
}

static void paint_top_bottom(uint32_t *px, uint32_t stride, uint32_t w, uint32_t h,
			     uint32_t top, uint32_t bot)
{
	for (uint32_t y = 0; y < h; y++) {
		uint32_t c = (y < h / 2U) ? top : bot;
		for (uint32_t x = 0; x < w; x++)
			px[(size_t)y * stride + x] = c;
	}
}

static int verify_ppm(const char *path, uint8_t top_r, uint8_t top_g, uint8_t top_b,
		      uint8_t bot_r, uint8_t bot_g, uint8_t bot_b)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return -1;
	char hdr[64];
	if (!fgets(hdr, sizeof(hdr), f) || strcmp(hdr, "P6\n") != 0) {
		fclose(f);
		return -2;
	}
	if (!fgets(hdr, sizeof(hdr), f) || strcmp(hdr, "1280 720\n") != 0) {
		fclose(f);
		return -3;
	}
	if (!fgets(hdr, sizeof(hdr), f) || strcmp(hdr, "255\n") != 0) {
		fclose(f);
		return -4;
	}
	uint8_t p[3];
	if (fread(p, 1, 3, f) != 3) {
		fclose(f);
		return -5;
	}
	if (p[0] != top_r || p[1] != top_g || p[2] != top_b) {
		fclose(f);
		return -6;
	}
	if (fseek(f, (long)((720ULL - 1ULL) * 1280ULL * 3ULL) - 3L, SEEK_CUR) != 0 ||
	    fread(p, 1, 3, f) != 3) {
		fclose(f);
		return -7;
	}
	fclose(f);
	if (p[0] != bot_r || p[1] != bot_g || p[2] != bot_b)
		return -8;
	return 0;
}

int main(int argc, char **argv)
{
	const char *scratch = argc > 1 ? argv[1] : "/tmp/nx2_wp32_sim_scratch";
	mkdir(scratch, 0755);

	char diag_dir[512];
	snprintf(diag_dir, sizeof(diag_dir), "%s/diag", scratch);
	mkdir(diag_dir, 0755);
	struct nx2diag_options dopt = {
		.directory = diag_dir,
		.app = "NX2ComposerSimTest",
		.version = "0.1",
		.build_id = "wp32",
		.host_title = "sim:test",
	};
	nx2diag_open(&dopt, NULL);

	char ppm_dir[512];
	snprintf(ppm_dir, sizeof(ppm_dir), "%s/ppm", scratch);
	mkdir(ppm_dir, 0755);

	struct nx2_buffers_config cfg = {
		.max_cpu_bytes = 64ULL << 20,
		.backend = NX2_BUF_BACKEND_SIM,
		.pace_60hz = 1,
		.enable_present_log = 1,
		.ppm_dir = ppm_dir,
	};
	CHECK(nx2_buffers_init(&cfg) == 0, "sim init");

	struct nx2p_gfx_display disp;
	CHECK(nx2h_scr_info(&disp) == 0, "scr_info");
	CHECK(disp.width == 1280U && disp.height == 720U, "1280x720");
	CHECK(disp.refresh_mhz == 60000U && disp.dpi == 240U && disp.docked == 0U, "disp attrs");

	nx2_buffers_set_docked(1);
	CHECK(nx2h_scr_info(&disp) == 0 && disp.docked == 1U, "docked flag");
	nx2_buffers_set_docked(0);

	/* 1. Idle 60 Hz VSync ticks (no frames presented at all). */
	uint64_t t0 = mono_ns();
	uint64_t prev_c = 0, prev_ns = 0;
	for (int i = 0; i < 4; i++) {
		uint64_t ns = 0, cnt = 0;
		CHECK(nx2h_scr_vsync(&ns, &cnt) == 0, "idle vsync");
		CHECK(cnt > prev_c, "vsync count monotonic");
		CHECK(ns > prev_ns, "vsync ts monotonic");
		prev_c = cnt;
		prev_ns = ns;
	}
	uint64_t dt_idle = mono_ns() - t0;
	CHECK(dt_idle >= 45000000ULL && dt_idle < 300000000ULL, "idle vsync 60 Hz timing");

	/* 2. Present 4 frames via rotating buffers + immediate free after ack (0 drops). */
	uint64_t frames[4] = {0};
	uint64_t t_p0 = mono_ns();
	for (int i = 0; i < 4; i++) {
		struct nx2p_gfx_buffer b;
		memset(&b, 0, sizeof(b));
		b.width = 1280;
		b.height = 720;
		b.layers = 1;
		b.format = NX2P_FMT_RGBA_8888;
		CHECK(nx2h_buf_alloc(&b) == 0, "alloc present buf");

		uint64_t addr = 0;
		CHECK(nx2h_buf_access(b.id, 1, NX2P_ACCESS_WRITE, &addr) == 0, "access write begin");
		paint_top_bottom((uint32_t *)(uintptr_t)addr, b.stride, 1280, 720,
				 rgba_pixel((uint8_t)(20 + i * 50), 10, 200, 255),
				 rgba_pixel(10, (uint8_t)(40 + i * 40), 30, 255));
		CHECK(nx2h_buf_access(b.id, 0, NX2P_ACCESS_WRITE, NULL) == 0, "access write end");
		CHECK(nx2h_scr_present(b.id, 0, &frames[i]) == 0, "scr_present");
		CHECK(frames[i] == (uint64_t)(i + 1), "monotonic present seq");
		/* Free immediately after ack: presenter pins buffer until frame is shown! */
		nx2h_buf_free(b.id);
	}
	uint64_t t_p_queue = mono_ns() - t_p0;
	/* Max 2 queued ahead: 4 frames on 60 Hz cannot complete in < 1 period. */
	CHECK(t_p_queue >= 14000000ULL, "queue bounded to <= 2 frames ahead");

	/* 3. Verify invalid transitions and bounds produce negative errnos and counters. */
	struct nx2p_gfx_buffer sm = { .width = 64, .height = 64, .layers = 1, .format = NX2P_FMT_RGBA_8888 };
	CHECK(nx2h_buf_alloc(&sm) == 0, "alloc sm");
	uint64_t addr = 0;
	CHECK(nx2h_buf_access(sm.id, 1, NX2P_ACCESS_READ, &addr) == 0, "read begin");
	CHECK(nx2h_buf_access(sm.id, 0, NX2P_ACCESS_WRITE, NULL) == -EINVAL, "mismatch write end fails");
	CHECK(nx2h_buf_gpu_begin(sm.id, 1) == -EBUSY, "gpu write blocked by cpu read");
	CHECK(nx2h_buf_access(sm.id, 0, NX2P_ACCESS_READ, NULL) == 0, "read end");
	CHECK(nx2h_buf_gpu_end(sm.id, 1) == -EINVAL, "stray gpu end fails");
	CHECK(nx2h_scr_present(sm.id, 0, NULL) == -EINVAL, "wrong size present rejected");
	nx2h_buf_free(sm.id);
	nx2h_buf_free(sm.id); /* harmless double-free logged */

	/* Drain presenter cleanly before checking PPM and final counters. */
	struct nx2_buffers_stats st_mid;
	for (int tries = 0; tries < 200; tries++) {
		nx2_buffers_stats(&st_mid);
		if (st_mid.presents_shown >= 4U && st_mid.live_count == 0U)
			break;
		struct timespec sl = { 0, 5000000L };
		nanosleep(&sl, NULL);
	}
	nx2_buffers_stats(&st_mid);
	CHECK(st_mid.presents_acked == 4U && st_mid.presents_shown == 4U, "all 4 acked frames shown");
	CHECK(st_mid.presents_dropped == 0U, "zero dropped frames");
	CHECK(st_mid.queue_depth_max <= NX2P_PRESENT_MAX_AHEAD, "queue depth <= 2");
	CHECK(st_mid.invalid_transitions >= 4U, "invalid transitions recorded");
	CHECK(st_mid.last_frame_crc32 != 0U, "checksum recorded");
	CHECK(st_mid.live_count == 0U && st_mid.cpu_bytes == 0U, "zero leaked buffers/bytes before fini");

	for (int i = 0; i < 4; i++) {
		char pf[640];
		snprintf(pf, sizeof(pf), "%s/frame-%06d.ppm", ppm_dir, i + 1);
		int vrc = verify_ppm(pf, (uint8_t)(20 + i * 50), 10, 200,
				     10, (uint8_t)(40 + i * 40), 30);
		CHECK(vrc == 0, "PPM row-0-top pixel match");
		unlink(pf);
	}

	nx2_buffers_fini();
	nx2diag_flush(1);
	nx2diag_close("sim test done");

	if (g_fails) {
		fprintf(stderr, "composer_buffers_sim: %d failure(s)\n", g_fails);
		return 1;
	}
	printf("composer_buffers_sim: all checks passed\n");
	return 0;
}
