/* SPDX-License-Identifier: GPL-2.0-or-later
 * Unit tests for WP04 GPU helpers and the no-EGL SKIP path (host and sim).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu_m8.h"
#include "gpu_util.h"
#include "nx2p_log.h"
#include "probe.h"

static int failures;

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); \
		failures++; \
	} \
} while (0)

static int file_contains(const char *path, const char *needle)
{
	FILE *f = fopen(path, "r");
	if (!f)
		return 0;
	char line[512];
	int found = 0;
	while (fgets(line, sizeof(line), f)) {
		if (strstr(line, needle)) {
			found = 1;
			break;
		}
	}
	fclose(f);
	return found;
}

static void test_percentiles(void)
{
	CHECK(gpu_percentile_u64(NULL, 0, 50) == 0, "empty percentile");
	uint64_t one[1] = { 42 };
	CHECK(gpu_percentile_u64(one, 1, 0) == 42, "single p0");
	CHECK(gpu_percentile_u64(one, 1, 50) == 42, "single p50");
	CHECK(gpu_percentile_u64(one, 1, 99) == 42, "single p99");

	uint64_t vals[10] = { 90, 10, 80, 20, 70, 30, 60, 40, 100, 50 };
	CHECK(gpu_percentile_u64(vals, 10, 50) == 50, "10-elem p50");
	CHECK(gpu_percentile_u64(vals, 10, 90) == 90, "10-elem p90");
	CHECK(gpu_percentile_u64(vals, 10, 99) == 100, "10-elem p99");
	/* Input array must not be mutated. */
	CHECK(vals[0] == 90 && vals[1] == 10, "input preserved");

	uint64_t big[300];
	for (size_t i = 0; i < 300; i++)
		big[i] = (uint64_t)(300 - i);
	CHECK(gpu_percentile_u64(big, 300, 50) == 150, "300-elem heap p50");
	CHECK(gpu_percentile_u64(big, 300, 99) == 297, "300-elem heap p99");
}

static void test_extensions(void)
{
	const char *exts = "EGL_KHR_image_base EGL_KHR_fence_sync EGL_EXT_image_dma_buf_import";
	CHECK(gpu_has_ext(exts, "EGL_KHR_image_base") == 1, "first ext match");
	CHECK(gpu_has_ext(exts, "EGL_KHR_fence_sync") == 1, "middle ext match");
	CHECK(gpu_has_ext(exts, "EGL_EXT_image_dma_buf_import") == 1, "last ext match");
	/* Prefix/substring must not false-match. */
	CHECK(gpu_has_ext(exts, "EGL_KHR_image") == 0, "prefix rejected");
	CHECK(gpu_has_ext(exts, "fence_sync") == 0, "suffix rejected");
	CHECK(gpu_has_ext(exts, "") == 0, "empty needle rejected");
	CHECK(gpu_has_ext(NULL, "EGL_KHR_image_base") == 0, "null list rejected");

	size_t n = gpu_log_ext_list("S0.GPU.EXT", "egl_ext", "  EXT_ONE   EXT_TWO\tEXT_THREE\n");
	CHECK(n == 3, "logged 3 extensions");
	CHECK(gpu_log_ext_list("S0.GPU.EXT", "egl_ext", "") == 0, "empty ext list");
}

static void test_patterns_and_errors(void)
{
	uint8_t p0q0[4], p0q1[4], p1q0[4];
	gpu_pattern_rgba(0, 0, p0q0);
	gpu_pattern_rgba(0, 1, p0q1);
	gpu_pattern_rgba(1, 0, p1q0);
	CHECK(p0q0[3] == 255 && p0q1[3] == 255 && p1q0[3] == 255, "alpha opaque");
	CHECK(!gpu_pixel_matches(p0q0, p0q1, 2), "quadrants distinct");
	CHECK(!gpu_pixel_matches(p0q0, p1q0, 2), "adjacent phases distinct");

	uint8_t close_px[4] = { (uint8_t)(p0q0[0] + 1), (uint8_t)(p0q0[1] - 1), p0q0[2], 255 };
	CHECK(gpu_pixel_matches(close_px, p0q0, 2) == 1, "tolerance accepts +/-1");
	uint8_t far_px[4] = { (uint8_t)(p0q0[0] + 5), p0q0[1], p0q0[2], 255 };
	CHECK(gpu_pixel_matches(far_px, p0q0, 2) == 0, "tolerance rejects +5");

	CHECK(strcmp(gpu_egl_err_str(0x3000), "EGL_SUCCESS") == 0, "EGL_SUCCESS name");
	CHECK(strcmp(gpu_egl_err_str(0x3001), "EGL_NOT_INITIALIZED") == 0, "EGL_NOT_INITIALIZED name");
	CHECK(strcmp(gpu_gl_err_str(0x0000), "GL_NO_ERROR") == 0, "GL_NO_ERROR name");
	CHECK(strcmp(gpu_gl_err_str(0x0502), "GL_INVALID_OPERATION") == 0, "GL_INVALID_OPERATION name");
}

static void test_probe_list_and_skip(const char *log_dir)
{
	CHECK(nx2p_probes_gpu[0].run == nx2p_gpu_m8_run, "M8 registered first");
	CHECK(strcmp(nx2p_probes_gpu[0].id, "M8") == 0, "M8 id");
	CHECK(nx2p_probes_gpu[0].channel == NX2P_GPU, "M8 channel NX2P_GPU");
	CHECK(nx2p_probes_gpu[1].run == NULL, "gpu list terminated");
	CHECK(strlen(nx2p_probes_gpu[0].title) <= 60, "title fits 60 chars");
	for (const char *p = nx2p_probes_gpu[0].title; *p; p++)
		CHECK((unsigned char)*p >= 0x20 && (unsigned char)*p <= 0x7E, "title pure ASCII");

	int rc = nx2p_gpu_m8_run();
	CHECK(rc == 0, "no-EGL M8 returns 0 with SKIP");
	nx2p_log_flush();

	char gpu_log[384];
	nx2p_snprintf(gpu_log, sizeof(gpu_log), "%s/03_gpu_hwaccel.log", log_dir);
	CHECK(file_contains(gpu_log, "SKIP"), "SKIP written to 03_gpu_hwaccel.log");
	CHECK(file_contains(gpu_log, "no graphics here:"), "SKIP reason present");
}

int main(int argc, char **argv)
{
	const char *root = argc > 1 ? argv[1] : "scratch-wp04-unit";
	const struct nx2p_log_options opts = { .root = root, .stage = "S0" };
	nx2p_thread_name("test");
	if (nx2p_log_open(&opts) != 0) {
		fprintf(stderr, "FAIL: nx2p_log_open(%s)\n", root);
		return 1;
	}
	char dir[320];
	nx2p_snprintf(dir, sizeof(dir), "%s", nx2p_log_dir());

	test_percentiles();
	test_extensions();
	test_patterns_and_errors();
	test_probe_list_and_skip(dir);

	nx2p_log_close("wp04_unit done");
	if (failures) {
		fprintf(stderr, "wp04_unit: %d failure(s)\n", failures);
		return 1;
	}
	printf("wp04_unit: all checks passed\n");
	return 0;
}
