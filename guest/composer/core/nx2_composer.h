/* SPDX-License-Identifier: GPL-2.0-or-later
 * Pure C11 display composer core interface (freestanding/bionic compatible).
 * Implements composer3 semantics over /dev/nx2gfx (WP32).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_COMPOSER_H
#define NX2_COMPOSER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Service error codes matching composer3 IComposer / IComposerClient. */
enum nx2c_error {
	NX2C_OK = 0,
	NX2C_ERR_BAD_CONFIG = 1,
	NX2C_ERR_BAD_DISPLAY = 2,
	NX2C_ERR_BAD_LAYER = 3,
	NX2C_ERR_BAD_PARAMETER = 4,
	NX2C_ERR_NO_RESOURCES = 6,
	NX2C_ERR_NOT_VALIDATED = 7,
	NX2C_ERR_UNSUPPORTED = 8,
	NX2C_ERR_SEAMLESS_NOT_ALLOWED = 9,
	NX2C_ERR_SEAMLESS_NOT_POSSIBLE = 10,
	NX2C_ERR_CONFIG_FAILED = 11,
};

/* Global HAL capability flags (composer3 Capability). */
enum nx2c_capability {
	NX2C_CAP_INVALID = 0,
	NX2C_CAP_SIDEBAND_STREAM = 1,
	NX2C_CAP_SKIP_CLIENT_COLOR_TRANSFORM = 2,
	NX2C_CAP_PRESENT_FENCE_IS_NOT_RELIABLE = 3,
	NX2C_CAP_SKIP_VALIDATE = 4,
	NX2C_CAP_BOOT_DISPLAY_CONFIG = 5,
	NX2C_CAP_HDR_OUTPUT_CONVERSION_CONFIG = 6,
	NX2C_CAP_REFRESH_RATE_CHANGED_CALLBACK_DEBUG = 7,
	NX2C_CAP_LAYER_LIFECYCLE_BATCH_COMMAND = 8,
	NX2C_CAP_DISPLAY_COMMAND_CONFIG_CHANGE = 9,
};

enum nx2c_composition {
	NX2C_COMP_INVALID = 0,
	NX2C_COMP_CLIENT = 1,
	NX2C_COMP_DEVICE = 2,
	NX2C_COMP_SOLID_COLOR = 3,
	NX2C_COMP_CURSOR = 4,
	NX2C_COMP_SIDEBAND = 5,
	NX2C_COMP_DISPLAY_DECORATION = 6,
	NX2C_COMP_REFRESH_RATE_INDICATOR = 7,
};

enum nx2c_power_mode {
	NX2C_POWER_OFF = 0,
	NX2C_POWER_DOZE = 1,
	NX2C_POWER_ON = 2,
	NX2C_POWER_DOZE_SUSPEND = 3,
	NX2C_POWER_ON_SUSPEND = 4,
};

enum nx2c_display_capability {	/* composer3 DisplayCapability */
	NX2C_DCAP_BRIGHTNESS = 3,
};

enum nx2c_display_attribute {
	NX2C_ATTR_INVALID = 0,
	NX2C_ATTR_WIDTH = 1,
	NX2C_ATTR_HEIGHT = 2,
	NX2C_ATTR_VSYNC_PERIOD = 3,
	NX2C_ATTR_DPI_X = 4,
	NX2C_ATTR_DPI_Y = 5,
	NX2C_ATTR_CONFIG_GROUP = 7,
};

enum nx2c_conn_type {
	NX2C_CONN_INTERNAL = 0,
	NX2C_CONN_EXTERNAL = 1,
};

enum nx2c_color_mode {
	NX2C_COLOR_MODE_NATIVE = 0,
};

enum nx2c_render_intent {
	NX2C_INTENT_COLORIMETRIC = 0,
};

enum nx2c_output_type {
	NX2C_OUTPUT_INVALID = 0,
	NX2C_OUTPUT_SYSTEM = 1,
	NX2C_OUTPUT_SDR = 2,
};

enum nx2c_transform {
	NX2C_TRANSFORM_NONE = 0,
};

enum nx2c_blend_mode {
	NX2C_BLEND_INVALID = 0,
	NX2C_BLEND_NONE = 1,
	NX2C_BLEND_PREMULTIPLIED = 2,
	NX2C_BLEND_COVERAGE = 3,
};

enum nx2c_lifecycle_op {
	NX2C_LAYER_MODIFY = 0,
	NX2C_LAYER_CREATE = 1,
	NX2C_LAYER_DESTROY = 2,
};

enum nx2c_pov_result {
	NX2C_POV_VALIDATED = 0,
	NX2C_POV_PRESENTED = 1,
};

#define NX2C_PRIMARY_DISPLAY    1LL
#define NX2C_CONFIG_ID          0
#define NX2C_MAX_LAYERS         256U
#define NX2C_MAX_BUFFER_SLOTS   64U
#define NX2C_DEFAULT_W          1280
#define NX2C_DEFAULT_H          720
#define NX2C_DEFAULT_PERIOD_NS  16666667
#define NX2C_DEFAULT_DPI        240.0f

struct nx2c_rect {
	int32_t left;
	int32_t top;
	int32_t right;
	int32_t bottom;
};

struct nx2c_frect {
	float left;
	float top;
	float right;
	float bottom;
};

struct nx2c_display_config {
	int32_t config_id;
	int32_t width;
	int32_t height;
	float dpi_x;
	float dpi_y;
	int32_t config_group;
	int32_t vsync_period_ns;
	int32_t hdr_output_type;
};

struct nx2c_vsync_sample {
	int64_t timestamp_ns;
	int32_t period_ns;
};

/* Backend transport hooks; NULL defaults to real /dev/nx2gfx ioctls + read/poll. */
struct nx2c_ops {
	int (*open_dev)(void *user);
	void (*close_dev)(void *user, int fd);
	int (*get_display)(void *user, int fd, int32_t *w, int32_t *h,
			   uint32_t *refresh_mhz, uint32_t *dpi, uint32_t *docked);
	int (*buf_info)(void *user, int buf_fd, uint64_t *id,
			uint32_t *w, uint32_t *h, uint32_t *fmt);
	int (*present)(void *user, int dev_fd, int buf_fd, int acquire_fence,
		       uint64_t expected_ns, uint64_t *frame,
		       int *out_present_fence, int *out_release_fence);
	int (*set_vsync)(void *user, int dev_fd, int enabled);
	int (*set_brightness)(void *user, int dev_fd, uint32_t permille);   /* NULL: the display has none to set */
	int (*wait_vsync)(void *user, int dev_fd, int timeout_ms,
			  int64_t *ns, uint64_t *count);
	void *user;
};

struct nx2c_callbacks {
	void (*on_hotplug)(void *user, int64_t display, int connected);
	void (*on_refresh)(void *user, int64_t display);
	void (*on_vsync)(void *user, int64_t display, int64_t timestamp_ns,
			 int32_t period_ns);
	void *user;
};

/* Mutable buffer input for a layer slot or client target.
 * dup_fd / fence_fd: core consumes (takes/duplicates internally cleanly;
 * caller retains responsibility only when passing non-negative FDs unless noted).
 * Specifically, core dups buffer FDs it caches and closes any fence FD only if
 * take_fence_ownership != 0. */
struct nx2c_buffer_update {
	int present;
	int32_t slot;
	int has_handle;
	int buf_fd;              /* main buffer fd (handle->data[0]) */
	int acquire_fence;       /* -1 if none; duplicated internally if used */
};

struct nx2c_layer_cmd {
	int64_t layer;
	int32_t lifecycle_op;    /* enum nx2c_lifecycle_op */
	int32_t new_slot_count;

	int has_composition;
	int32_t composition;
	int has_display_frame;
	struct nx2c_rect display_frame;
	int has_source_crop;
	struct nx2c_frect source_crop;
	int has_transform;
	int32_t transform;
	int has_blend_mode;
	int32_t blend_mode;
	int has_plane_alpha;
	float plane_alpha;
	int has_z_order;
	int32_t z_order;
	int has_dataspace;
	int32_t dataspace;
	int has_color_transform;
	float color_transform[16];
	int color_transform_non_identity;
	struct nx2c_buffer_update buffer;
	const int32_t *slots_to_clear;
	size_t slots_to_clear_count;
};

struct nx2c_display_cmd {
	int64_t display;
	const struct nx2c_layer_cmd *layers;
	size_t layer_count;

	int has_color_transform;
	float color_transform[16];
	int color_transform_non_identity;

	struct nx2c_buffer_update client_target;
	int32_t client_target_dataspace;

	int has_brightness;
	float brightness;	/* 0 to 1, or -1: no light at all */

	int has_expected_present_time;
	int64_t expected_present_ns;
	int has_frame_interval;
	int32_t frame_interval_ns;

	int do_validate;
	int do_accept_changes;
	int do_present;
	int do_present_or_validate;
};

struct nx2c_changed_layer {
	int64_t layer;
	int32_t composition;
};

struct nx2c_release_fence {
	int64_t layer;
	int fence_fd;
};

struct nx2c_exec_result {
	int32_t error_code;        /* NX2C_OK or NX2C_ERR_* */
	int32_t pov_valid;
	int32_t pov_result;        /* enum nx2c_pov_result */
	int has_changed;
	struct nx2c_changed_layer *changed;
	size_t changed_count;
	int present_fence_fd;      /* -1 if none / already signaled */
	struct nx2c_release_fence *releases;
	size_t release_count;
	int used_device_fastpath;  /* 1 if direct scanout bypassed client target */
};

struct nx2c_composer;

struct nx2c_composer *nx2c_create(const struct nx2c_ops *ops);
void nx2c_destroy(struct nx2c_composer *c);

int nx2c_get_capabilities(struct nx2c_composer *c, int32_t *out, size_t cap, size_t *out_n);
int nx2c_register_callback(struct nx2c_composer *c, const struct nx2c_callbacks *cb);

int nx2c_create_layer(struct nx2c_composer *c, int64_t display, int32_t slot_count, int64_t *out_layer);
int nx2c_destroy_layer(struct nx2c_composer *c, int64_t display, int64_t layer);

int nx2c_get_active_config(struct nx2c_composer *c, int64_t display, int32_t *out_config);
int nx2c_set_active_config(struct nx2c_composer *c, int64_t display, int32_t config);
int nx2c_get_display_configs(struct nx2c_composer *c, int64_t display, int32_t *out, size_t cap, size_t *out_n);
int nx2c_get_display_configurations(struct nx2c_composer *c, int64_t display,
				    struct nx2c_display_config *out, size_t cap, size_t *out_n);
int nx2c_get_display_attribute(struct nx2c_composer *c, int64_t display, int32_t config,
				 int32_t attr, int32_t *out_val);
int nx2c_get_display_capabilities(struct nx2c_composer *c, int64_t display,
				  int32_t *out, size_t cap, size_t *out_n);
int nx2c_get_display_connection_type(struct nx2c_composer *c, int64_t display, int32_t *out_type);
int nx2c_get_display_name(struct nx2c_composer *c, int64_t display, char *buf, size_t size);
int nx2c_get_display_vsync_period(struct nx2c_composer *c, int64_t display, int32_t *out_ns);
int nx2c_get_color_modes(struct nx2c_composer *c, int64_t display, int32_t *out, size_t cap, size_t *out_n);
int nx2c_get_render_intents(struct nx2c_composer *c, int64_t display, int32_t mode,
			    int32_t *out, size_t cap, size_t *out_n);
int nx2c_set_color_mode(struct nx2c_composer *c, int64_t display, int32_t mode, int32_t intent);
int nx2c_get_max_virtual_display_count(struct nx2c_composer *c, int32_t *out_count);
int nx2c_set_power_mode(struct nx2c_composer *c, int64_t display, int32_t mode);
int nx2c_set_vsync_enabled(struct nx2c_composer *c, int64_t display, int enabled);
int nx2c_set_client_target_slot_count(struct nx2c_composer *c, int64_t display, int32_t count);
int nx2c_get_client_target_support(struct nx2c_composer *c, int64_t display,
				   int32_t w, int32_t h, uint32_t fmt, int32_t dataspace);
int nx2c_get_known_vsync_sample(struct nx2c_composer *c, int64_t display,
				struct nx2c_vsync_sample *out);

/* Polls display status (e.g. docked change); triggers serialized on_refresh if changed. */
int nx2c_refresh_display_state(struct nx2c_composer *c, int *out_docked);

int nx2c_execute_command(struct nx2c_composer *c, const struct nx2c_display_cmd *cmd,
			 struct nx2c_exec_result *out);
void nx2c_free_exec_result(struct nx2c_exec_result *res);

void nx2c_dump(struct nx2c_composer *c, char *buf, size_t size);

#ifdef __cplusplus
}
#endif
#endif
