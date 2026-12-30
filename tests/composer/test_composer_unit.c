/* SPDX-License-Identifier: GPL-2.0-or-later
 * Unit tests for guest/composer/core covering every SurfaceFlinger startup call,
 * validation, CLIENT vs DEVICE fast-path, VSync callbacks, dock state and errors.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../../guest/composer/core/nx2_composer.h"
#include "../../common/nx2p_gfx.h"

static int g_fails;

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL [%d]: %s\n", __LINE__, (msg)); \
		g_fails++; \
	} \
} while (0)

struct mock_dev {
	int open_calls;
	uint32_t docked;
	int vsync_on;
	int vsync_sent;
	int present_calls;
	int last_present_fd;
	uint64_t next_frame;
	int64_t hotplug_disp;
	int hotplug_conn;
	int hotplug_count;
	int refresh_count;
	int vsync_cb_count;
	int64_t last_cb_vsync_ns;
	int vsync_monotonic_ok;
};

static int m_open(void *u)
{
	((struct mock_dev *)u)->open_calls++;
	return dup(0);
}

static void m_close(void *u, int fd)
{
	(void)u;
	if (fd >= 0)
		close(fd);
}

static int m_get_display(void *u, int fd, int32_t *w, int32_t *h,
			 uint32_t *mhz, uint32_t *dpi, uint32_t *docked)
{
	(void)fd;
	struct mock_dev *m = (struct mock_dev *)u;
	*w = 1280;
	*h = 720;
	*mhz = 60000U;
	*dpi = 240U;
	*docked = m->docked;
	return 0;
}

static int m_buf_info(void *u, int buf_fd, uint64_t *id,
		      uint32_t *w, uint32_t *h, uint32_t *fmt)
{
	(void)u;
	if (buf_fd < 0)
		return -1;
	/* Encode format/size via magic fd tag or test table: pipe r/w works across dups via fstat inode or default. */
	(void)buf_fd;
	*id = (uint64_t)buf_fd + 100ULL;
	*w = 1280;
	*h = 720;
	*fmt = (u && *((int *)u + 999)) ? NX2P_FMT_RGBA_8888 : NX2P_FMT_RGBA_8888; /* default RGBA */
	return 0;
}

static uint32_t g_test_fmt = NX2P_FMT_RGBA_8888;
static uint32_t g_test_w = 1280;
static uint32_t g_test_h = 720;

static int m_buf_info_flex(void *u, int buf_fd, uint64_t *id,
			   uint32_t *w, uint32_t *h, uint32_t *fmt)
{
	(void)u;
	(void)m_buf_info;
	if (buf_fd < 0)
		return -1;
	*id = 777ULL;
	*w = g_test_w;
	*h = g_test_h;
	*fmt = g_test_fmt;
	return 0;
}

static int m_present(void *u, int dev_fd, int buf_fd, int acq,
		     uint64_t expected_ns, uint64_t *frame,
		     int *out_pf, int *out_rf)
{
	(void)dev_fd;
	(void)acq;
	(void)expected_ns;
	struct mock_dev *m = (struct mock_dev *)u;
	m->present_calls++;
	m->last_present_fd = buf_fd;
	*frame = ++m->next_frame;
	*out_pf = dup(0); /* synthetic valid fence FD */
	*out_rf = dup(0);
	return 0;
}

static uint32_t bright_now = 1234;
static int m_set_brightness(void *u, int dev_fd, uint32_t permille)
{
	(void)u;
	(void)dev_fd;
	bright_now = permille;
	return 0;
}

/* The display has a brightness to set only if the device has one. */
static void check_brightness(struct nx2c_ops ops)
{
	int32_t caps[8] = { 0 };
	size_t n = 0;
	struct nx2c_exec_result res;
	struct nx2c_display_cmd cmd = { .display = NX2C_PRIMARY_DISPLAY, .client_target = { .buf_fd = -1, .acquire_fence = -1 }, .has_brightness = 1, .brightness = 0.5f };
	struct nx2c_composer *without = nx2c_create(&ops);
	CHECK(nx2c_execute_command(without, &cmd, &res) == NX2C_ERR_UNSUPPORTED && bright_now == 1234, "no brightness without a device for it");
	nx2c_free_exec_result(&res);
	nx2c_destroy(without);

	ops.set_brightness = m_set_brightness;
	struct nx2c_composer *c = nx2c_create(&ops);
	CHECK(nx2c_get_display_capabilities(c, NX2C_PRIMARY_DISPLAY, caps, 8, &n) == NX2C_OK && n == 1 && caps[0] == NX2C_DCAP_BRIGHTNESS, "brightness is offered");
	static const struct { float b; uint32_t permille; int rc; } v[] = {
		{ 0.5f, 500, NX2C_OK }, { 1.0f, 1000, NX2C_OK }, { 0.0f, 0, NX2C_OK }, { 0.25f, 250, NX2C_OK },
		{ 1.5f, 250, NX2C_ERR_BAD_PARAMETER }, { -0.5f, 250, NX2C_ERR_BAD_PARAMETER }, { __builtin_nanf(""), 250, NX2C_ERR_BAD_PARAMETER }, { -1.0f, 0, NX2C_OK },
	};
	for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		cmd.brightness = v[i].b;
		CHECK(nx2c_execute_command(c, &cmd, &res) == v[i].rc && bright_now == v[i].permille, "brightness command");
		nx2c_free_exec_result(&res);
	}
	nx2c_destroy(c);
}

static int m_set_vsync(void *u, int dev_fd, int enabled)
{
	(void)dev_fd;
	((struct mock_dev *)u)->vsync_on = enabled;
	return 0;
}

static int m_wait_vsync(void *u, int dev_fd, int timeout_ms,
			int64_t *ns, uint64_t *count)
{
	(void)dev_fd;
	(void)timeout_ms;
	struct mock_dev *m = (struct mock_dev *)u;
	if (!m->vsync_on)
		return -1;
	m->vsync_sent++;
	*ns = 1000000000LL + (int64_t)m->vsync_sent * 16666667LL;
	*count = (uint64_t)m->vsync_sent;
	struct timespec sl = { 0, 1000000L };
	nanosleep(&sl, NULL);
	return 0;
}

static void cb_hotplug(void *u, int64_t disp, int conn)
{
	struct mock_dev *m = (struct mock_dev *)u;
	m->hotplug_disp = disp;
	m->hotplug_conn = conn;
	m->hotplug_count++;
}

static void cb_refresh(void *u, int64_t disp)
{
	(void)disp;
	((struct mock_dev *)u)->refresh_count++;
}

static void cb_vsync(void *u, int64_t disp, int64_t ts, int32_t period)
{
	(void)disp;
	(void)period;
	struct mock_dev *m = (struct mock_dev *)u;
	if (ts <= m->last_cb_vsync_ns)
		m->vsync_monotonic_ok = 0;
	m->last_cb_vsync_ns = ts;
	m->vsync_cb_count++;
}

static int make_mem_fd(void)
{
	int p[2];
	if (pipe(p) != 0)
		return -1;
	close(p[1]);
	return p[0];
}

int main(void)
{
	struct mock_dev m;
	memset(&m, 0, sizeof(m));
	m.vsync_monotonic_ok = 1;

	struct nx2c_ops ops = {
		.open_dev = m_open,
		.close_dev = m_close,
		.get_display = m_get_display,
		.buf_info = m_buf_info_flex,
		.present = m_present,
		.set_vsync = m_set_vsync,
		.wait_vsync = m_wait_vsync,
		.user = &m,
	};

	check_brightness(ops);
	memset(&m, 0, sizeof(m));
	m.vsync_monotonic_ok = 1;
	struct nx2c_composer *c = nx2c_create(&ops);
	CHECK(c != NULL && m.open_calls == 1, "composer create");

	/* 1. Startup capabilities & display queries. */
	int32_t caps[8] = {0};
	size_t n = 0;
	CHECK(nx2c_get_capabilities(c, caps, 8, &n) == NX2C_OK && n == 1 &&
	      caps[0] == NX2C_CAP_LAYER_LIFECYCLE_BATCH_COMMAND, "global caps");

	struct nx2c_callbacks cbs = {
		.on_hotplug = cb_hotplug,
		.on_refresh = cb_refresh,
		.on_vsync = cb_vsync,
		.user = &m,
	};
	CHECK(nx2c_register_callback(c, &cbs) == NX2C_OK, "register callback");
	CHECK(m.hotplug_count == 1 && m.hotplug_disp == NX2C_PRIMARY_DISPLAY && m.hotplug_conn == 1,
	      "immediate primary hotplug connect");

	int32_t vcount = -1;
	CHECK(nx2c_get_max_virtual_display_count(c, &vcount) == NX2C_OK && vcount == 0, "0 virtual displays");

	struct nx2c_display_config dcfg;
	CHECK(nx2c_get_display_configurations(c, NX2C_PRIMARY_DISPLAY, &dcfg, 1, &n) == NX2C_OK && n == 1,
	      "getDisplayConfigurations");
	CHECK(dcfg.width == 1280 && dcfg.height == 720 && dcfg.vsync_period_ns == 16666666 &&
	      dcfg.hdr_output_type == NX2C_OUTPUT_SDR, "config 1280x720@60 SDR");

	int32_t val = 0;
	CHECK(nx2c_get_display_configs(c, NX2C_PRIMARY_DISPLAY, &val, 1, &n) == NX2C_OK && n == 1 && val == 0,
	      "legacy getDisplayConfigs");
	CHECK(nx2c_get_display_attribute(c, NX2C_PRIMARY_DISPLAY, 0, NX2C_ATTR_WIDTH, &val) == NX2C_OK &&
	      val == 1280, "attr width");
	CHECK(nx2c_get_display_attribute(c, NX2C_PRIMARY_DISPLAY, 1, NX2C_ATTR_WIDTH, &val) == NX2C_ERR_BAD_CONFIG,
	      "bad config rejected");
	CHECK(nx2c_get_display_capabilities(c, NX2C_PRIMARY_DISPLAY, caps, 8, &n) == NX2C_OK && n == 0,
	      "honest empty display caps");
	CHECK(nx2c_get_display_connection_type(c, NX2C_PRIMARY_DISPLAY, &val) == NX2C_OK &&
	      val == NX2C_CONN_INTERNAL, "internal connection type");
	CHECK(nx2c_get_color_modes(c, NX2C_PRIMARY_DISPLAY, caps, 8, &n) == NX2C_OK && n == 1 &&
	      caps[0] == NX2C_COLOR_MODE_NATIVE, "color mode NATIVE");
	CHECK(nx2c_get_render_intents(c, NX2C_PRIMARY_DISPLAY, NX2C_COLOR_MODE_NATIVE, caps, 8, &n) == NX2C_OK &&
	      n == 1 && caps[0] == NX2C_INTENT_COLORIMETRIC, "intent COLORIMETRIC");
	CHECK(nx2c_set_active_config(c, NX2C_PRIMARY_DISPLAY, 0) == NX2C_OK, "setActiveConfig(0)");
	CHECK(nx2c_set_color_mode(c, NX2C_PRIMARY_DISPLAY, 0, 0) == NX2C_OK, "setColorMode(NATIVE)");
	CHECK(nx2c_set_power_mode(c, NX2C_PRIMARY_DISPLAY, NX2C_POWER_ON) == NX2C_OK, "power ON");
	CHECK(nx2c_set_power_mode(c, NX2C_PRIMARY_DISPLAY, NX2C_POWER_DOZE) == NX2C_ERR_UNSUPPORTED, "DOZE unsupported");
	CHECK(nx2c_set_client_target_slot_count(c, NX2C_PRIMARY_DISPLAY, 3) == NX2C_OK, "client target slots");
	CHECK(nx2c_get_client_target_support(c, NX2C_PRIMARY_DISPLAY, 1280, 720, NX2P_FMT_RGBA_8888, 0) == NX2C_OK,
	      "client target support RGBA 1280x720");

	/* 2. Present before validate must fail with EX_NOT_VALIDATED. */
	struct nx2c_display_cmd cmd;
	struct nx2c_exec_result res;
	memset(&cmd, 0, sizeof(cmd));
	cmd.display = NX2C_PRIMARY_DISPLAY;
	cmd.do_present = 1;
	CHECK(nx2c_execute_command(c, &cmd, &res) == NX2C_ERR_NOT_VALIDATED, "present before validate rejected");
	nx2c_free_exec_result(&res);

	/* 3. Fast-path: 1 opaque fullscreen untransformed RGBA layer stays DEVICE. */
	int64_t l1 = 0;
	CHECK(nx2c_create_layer(c, NX2C_PRIMARY_DISPLAY, 4, &l1) == NX2C_OK, "createLayer");
	int fd_l1 = make_mem_fd();
	int fd_ct = make_mem_fd();
	CHECK(fd_l1 >= 0 && fd_ct >= 0, "pipe fds");

	struct nx2c_layer_cmd lc;
	memset(&lc, 0, sizeof(lc));
	lc.layer = l1;
	lc.has_composition = 1; lc.composition = NX2C_COMP_DEVICE;
	lc.has_display_frame = 1; lc.display_frame = (struct nx2c_rect){ 0, 0, 1280, 720 };
	lc.has_source_crop = 1; lc.source_crop = (struct nx2c_frect){ 0.0f, 0.0f, 1280.0f, 720.0f };
	lc.has_transform = 1; lc.transform = NX2C_TRANSFORM_NONE;
	lc.has_blend_mode = 1; lc.blend_mode = NX2C_BLEND_NONE;
	lc.has_plane_alpha = 1; lc.plane_alpha = 1.0f;
	lc.buffer.present = 1; lc.buffer.slot = 0; lc.buffer.has_handle = 1;
	lc.buffer.buf_fd = fd_l1; lc.buffer.acquire_fence = -1;

	memset(&cmd, 0, sizeof(cmd));
	cmd.display = NX2C_PRIMARY_DISPLAY;
	cmd.layers = &lc;
	cmd.layer_count = 1;
	cmd.do_validate = 1;
	CHECK(nx2c_execute_command(c, &cmd, &res) == NX2C_OK, "validate fast-path");
	CHECK(res.changed_count == 0 && res.used_device_fastpath == 1, "single opaque layer stayed DEVICE");
	nx2c_free_exec_result(&res);

	/* presentOrValidate with updated buffer FD on same slot skips validate! */
	memset(&lc, 0, sizeof(lc));
	lc.layer = l1;
	lc.buffer.present = 1; lc.buffer.slot = 1; lc.buffer.has_handle = 1;
	lc.buffer.buf_fd = fd_l1; lc.buffer.acquire_fence = -1;
	memset(&cmd, 0, sizeof(cmd));
	cmd.display = NX2C_PRIMARY_DISPLAY;
	cmd.layers = &lc;
	cmd.layer_count = 1;
	cmd.do_present_or_validate = 1;
	CHECK(nx2c_execute_command(c, &cmd, &res) == NX2C_OK, "presentOrValidate fast-path");
	CHECK(res.pov_valid == 1 && res.pov_result == NX2C_POV_PRESENTED, "POV skipped validate");
	CHECK(res.used_device_fastpath == 1 && m.present_calls == 1, "presented via DEVICE");
	CHECK(res.present_fence_fd >= 0 && res.release_count == 1 && res.releases[0].fence_fd >= 0,
	      "present and release fences forwarded");
	nx2c_free_exec_result(&res);

	/* 4. Multi-layer or non-opaque falls back to CLIENT -> clientTarget presented. */
	int64_t l2 = 0;
	CHECK(nx2c_create_layer(c, NX2C_PRIMARY_DISPLAY, 4, &l2) == NX2C_OK, "createLayer 2");
	struct nx2c_layer_cmd lc2[2];
	memset(lc2, 0, sizeof(lc2));
	lc2[0].layer = l1; lc2[0].has_z_order = 1; lc2[0].z_order = 1;
	lc2[1].layer = l2; lc2[1].has_z_order = 1; lc2[1].z_order = 2;
	lc2[1].has_composition = 1; lc2[1].composition = NX2C_COMP_DEVICE;
	lc2[1].has_blend_mode = 1; lc2[1].blend_mode = NX2C_BLEND_PREMULTIPLIED; /* non-opaque on top */
	lc2[1].has_display_frame = 1; lc2[1].display_frame = (struct nx2c_rect){ 0, 0, 1280, 720 };
	lc2[1].has_source_crop = 1; lc2[1].source_crop = (struct nx2c_frect){ 0, 0, 1280, 720 };
	lc2[1].buffer.present = 1; lc2[1].buffer.slot = 0; lc2[1].buffer.has_handle = 1;
	lc2[1].buffer.buf_fd = fd_l1; lc2[1].buffer.acquire_fence = -1;

	memset(&cmd, 0, sizeof(cmd));
	cmd.display = NX2C_PRIMARY_DISPLAY;
	cmd.layers = lc2;
	cmd.layer_count = 2;
	cmd.do_validate = 1;
	CHECK(nx2c_execute_command(c, &cmd, &res) == NX2C_OK, "validate multi-layer");
	CHECK(res.used_device_fastpath == 0 && res.changed_count == 2, "both changed to CLIENT");
	CHECK(res.changed[0].composition == NX2C_COMP_CLIENT &&
	      res.changed[1].composition == NX2C_COMP_CLIENT, "changed type is CLIENT");
	nx2c_free_exec_result(&res);

	/* Calling present before acceptDisplayChanges must fail! */
	memset(&cmd, 0, sizeof(cmd));
	cmd.display = NX2C_PRIMARY_DISPLAY;
	cmd.do_present = 1;
	CHECK(nx2c_execute_command(c, &cmd, &res) == NX2C_ERR_NOT_VALIDATED, "present before accept rejected");
	nx2c_free_exec_result(&res);

	/* acceptChanges + clientTarget + present. */
	memset(&cmd, 0, sizeof(cmd));
	cmd.display = NX2C_PRIMARY_DISPLAY;
	cmd.do_accept_changes = 1;
	cmd.client_target.present = 1;
	cmd.client_target.slot = 0;
	cmd.client_target.has_handle = 1;
	cmd.client_target.buf_fd = fd_ct;
	cmd.client_target.acquire_fence = -1;
	cmd.do_present = 1;
	CHECK(nx2c_execute_command(c, &cmd, &res) == NX2C_OK, "accept + present clientTarget");
	CHECK(res.used_device_fastpath == 0 && m.present_calls == 2, "client target scanned out");
	nx2c_free_exec_result(&res);

	/* 5. VSync callbacks and known vsync sample. */
	CHECK(nx2c_set_vsync_enabled(c, NX2C_PRIMARY_DISPLAY, 1) == NX2C_OK, "enable vsync");
	for (int i = 0; i < 100 && m.vsync_cb_count < 3; i++) {
		struct timespec sl = { 0, 2000000L };
		nanosleep(&sl, NULL);
	}
	CHECK(nx2c_set_vsync_enabled(c, NX2C_PRIMARY_DISPLAY, 0) == NX2C_OK, "disable vsync");
	CHECK(m.vsync_cb_count >= 3 && m.vsync_monotonic_ok == 1, "monotonic onVsync delivered");
	struct nx2c_vsync_sample smp;
	CHECK(nx2c_get_known_vsync_sample(c, NX2C_PRIMARY_DISPLAY, &smp) == NX2C_OK && smp.timestamp_ns > 0,
	      "known vsync sample");

	/* 6. Dock state transition notifies refresh without disconnecting primary display. */
	int docked = 0;
	m.docked = 1;
	CHECK(nx2c_refresh_display_state(c, &docked) == NX2C_OK && docked == 1, "dock state updated");
	CHECK(m.refresh_count == 1 && m.hotplug_count == 1 && m.hotplug_conn == 1,
	      "dock triggers onRefresh and NEVER disconnects primary display");

	/* 7. Batch lifecycle destroy + error paths. */
	struct nx2c_layer_cmd dcmds[2];
	memset(dcmds, 0, sizeof(dcmds));
	dcmds[0].layer = l1; dcmds[0].lifecycle_op = NX2C_LAYER_DESTROY;
	dcmds[1].layer = l2; dcmds[1].lifecycle_op = NX2C_LAYER_DESTROY;
	memset(&cmd, 0, sizeof(cmd));
	cmd.display = NX2C_PRIMARY_DISPLAY;
	cmd.layers = dcmds;
	cmd.layer_count = 2;
	CHECK(nx2c_execute_command(c, &cmd, &res) == NX2C_OK, "batch destroy layers");
	nx2c_free_exec_result(&res);

	CHECK(nx2c_destroy_layer(c, NX2C_PRIMARY_DISPLAY, l1) == NX2C_ERR_BAD_LAYER, "bad layer rejected");
	CHECK(nx2c_get_active_config(c, 99, &val) == NX2C_ERR_BAD_DISPLAY, "bad display rejected");

	close(fd_l1);
	close(fd_ct);
	nx2c_destroy(c);

	if (g_fails) {
		fprintf(stderr, "composer_core_unit: %d failure(s)\n", g_fails);
		return 1;
	}
	printf("composer_core_unit: all checks passed\n");
	return 0;
}
