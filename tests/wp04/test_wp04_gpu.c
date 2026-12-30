/* SPDX-License-Identifier: GPL-2.0-or-later
 * End-to-end PC Mesa test for the M8 GPU measurement probe.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "gpu_m8.h"
#include "nx2host.h"
#include "nx2p_log.h"
#include "probe.h"
#include "runner.h"

static int failures;

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); \
		failures++; \
	} \
} while (0)

static char *read_whole_file(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return NULL;
	}
	long sz = ftell(f);
	if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
		fclose(f);
		return NULL;
	}
	char *buf = malloc((size_t)sz + 1);
	if (!buf) {
		fclose(f);
		return NULL;
	}
	size_t got = fread(buf, 1, (size_t)sz, f);
	buf[got] = '\0';
	fclose(f);
	return buf;
}

static int json_has_key(const char *json, const char *key)
{
	char needle[96];
	snprintf(needle, sizeof(needle), "\"%s\":", key);
	return strstr(json, needle) != NULL;
}

static int json_has_exact(const char *json, const char *key, const char *val_frag)
{
	char needle[160];
	snprintf(needle, sizeof(needle), "\"%s\": {\"value\": %s", key, val_frag);
	return strstr(json, needle) != NULL;
}

int main(int argc, char **argv)
{
	const char *root = argc > 1 ? argv[1] : "scratch-wp04-gpu";
	const struct nx2p_log_options opts = { .root = root, .stage = "S0" };
	nx2p_thread_name("main");
	if (nx2p_log_open(&opts) != 0) {
		fprintf(stderr, "FAIL: nx2p_log_open(%s)\n", root);
		return 1;
	}
	char dir[320];
	nx2p_snprintf(dir, sizeof(dir), "%s", nx2p_log_dir());

	CHECK(nx2p_app_open() == 0, "nx2p_app_open");
	CHECK(nx2h_init() == 0, "nx2h_init");

	/* Mirror probes/main.c: close text screen before GPU probe, reopen after. */
	nx2p_screen_close();
	struct nx2p_tally t;
	memset(&t, 0, sizeof(t));
	nx2p_run_list(nx2p_probes_gpu, &t);
	nx2p_run_list(nx2p_probes_gpu_share, &t);
	CHECK(nx2p_screen_open() == 0, "nx2p_screen_open after M8");
	CHECK(nx2p_write_results() == 0, "nx2p_write_results");

	CHECK(t.run == 2, "2 probes ran");
	CHECK(t.ok == 2, "M8 and M11 succeeded");
	CHECK(t.failed == 0, "0 probe failures");
	CHECK(t.leaks == 0, "0 runner resource leaks");

	nx2p_app_close();
	CHECK(nx2h_fini() == 0, "nx2h_fini clean");
	nx2p_log_close("wp04_gpu done");

	char json_path[384], gpu_log_path[384];
	snprintf(json_path, sizeof(json_path), "%s/environment.json", dir);
	snprintf(gpu_log_path, sizeof(gpu_log_path), "%s/03_gpu_hwaccel.log", dir);

	char *json = read_whole_file(json_path);
	char *glog = read_whole_file(gpu_log_path);
	CHECK(json != NULL, "environment.json readable");
	CHECK(glog != NULL, "03_gpu_hwaccel.log readable");

	if (json) {
		printf("=== environment.json ===\n%s\n", json);
		/* Step 1 */
		CHECK(json_has_exact(json, "m8.egl_ok", "true"), "m8.egl_ok == true");
		CHECK(json_has_key(json, "m8.egl_init_ns"), "m8.egl_init_ns present");
		CHECK(json_has_exact(json, "m8.egl_version", "\"1."), "m8.egl_version starts with 1.");
		CHECK(json_has_exact(json, "m8.gles_version", "\"OpenGL ES "), "m8.gles_version is valid OpenGL ES string");
		CHECK(json_has_key(json, "m8.renderer"), "m8.renderer present");
		CHECK(strstr(json, "llvmpipe") != NULL, "m8.renderer reports llvmpipe");
		CHECK(json_has_key(json, "m8.max_texture"), "m8.max_texture present");
		CHECK(json_has_exact(json, "m8.has_egl_image", "true"), "m8.has_egl_image == true");
		CHECK(json_has_key(json, "m8.has_native_fence"), "m8.has_native_fence present");
		/* Step 2 */
		CHECK(json_has_exact(json, "m8.image_share_ok", "true"), "m8.image_share_ok == true");
		CHECK(json_has_exact(json, "m8.image_render_ok", "true"), "m8.image_render_ok == true");
		CHECK(json_has_key(json, "m8.image_bind_ns_p50"), "m8.image_bind_ns_p50 present");
		CHECK(json_has_key(json, "m8.fence_wait_ns_p50"), "m8.fence_wait_ns_p50 present");
		CHECK(json_has_key(json, "m8.fence_wait_ns_p99"), "m8.fence_wait_ns_p99 present");
		CHECK(!json_has_key(json, "m8.image_error"), "no m8.image_error on success");
		CHECK(json_has_exact(json, "m11.share_ok", "true"), "m11.share_ok == true");
		CHECK(json_has_exact(json, "m11.render_ok", "true"), "m11.render_ok == true");
		/* Step 3 */
		CHECK(json_has_key(json, "m8.readpixels_ns_p50"), "m8.readpixels_ns_p50 present");
		CHECK(json_has_key(json, "m8.upload_ns_p50"), "m8.upload_ns_p50 present");
		/* Step 4 */
		CHECK(json_has_exact(json, "m8.present_ok", "true"), "m8.present_ok == true");
		CHECK(json_has_key(json, "m8.frame_ns_p50"), "m8.frame_ns_p50 present");
		CHECK(json_has_key(json, "m8.frame_ns_p99"), "m8.frame_ns_p99 present");
		CHECK(json_has_key(json, "m8.frames_late"), "m8.frames_late present");
		CHECK(json_has_exact(json, "m8.present_errors", "0"), "m8.present_errors == 0");
		/* Step 5 */
		CHECK(json_has_exact(json, "m8.contexts_ok", "true"), "m8.contexts_ok == true");
		CHECK(json_has_key(json, "m8.context_leak"), "m8.context_leak present");
		/* Step 6 */
		CHECK(json_has_exact(json, "m8.teardown_ok", "true"), "m8.teardown_ok == true");
	}
	if (glog) {
		CHECK(strstr(glog, "egl_ext: EGL_KHR_fence_sync") != NULL, "EGL extension logged as INFO line");
		CHECK(strstr(glog, "gl_ext: GL_OES_EGL_image") != NULL, "GL extension logged as INFO line");
	}

	free(json);
	free(glog);

	/* Verify Step 2 failure path logs m8.image_error without aborting. */
	{
		char err_root[384];
		snprintf(err_root, sizeof(err_root), "%s-step2-err", root);
		const struct nx2p_log_options eopts = { .root = err_root, .stage = "S0" };
		CHECK(nx2p_log_open(&eopts) == 0, "open step2-err log");
		char edir[320];
		nx2p_snprintf(edir, sizeof(edir), "%s", nx2p_log_dir());
		struct gpu_env fake_env;
		memset(&fake_env, 0, sizeof(fake_env));
		fake_env.dpy = EGL_NO_DISPLAY;
		gpu_step_image_share(&fake_env);
		CHECK(nx2p_write_results() == 0, "write step2-err results");
		nx2p_log_close("wp04_gpu step2-err done");
		snprintf(json_path, sizeof(json_path), "%s/environment.json", edir);
		char *ejson = read_whole_file(json_path);
		CHECK(ejson != NULL, "step2-err environment.json readable");
		if (ejson) {
			CHECK(json_has_exact(ejson, "m8.image_share_ok", "false"), "step2-err image_share_ok == false");
			CHECK(json_has_exact(ejson, "m8.image_render_ok", "false"), "step2-err image_render_ok == false");
			CHECK(json_has_key(ejson, "m8.image_error"), "step2-err m8.image_error set");
		}
		free(ejson);
	}

	if (failures) {
		fprintf(stderr, "wp04_gpu: %d failure(s)\n", failures);
		return 1;
	}
	printf("wp04_gpu: all checks passed\n");
	return 0;
}
