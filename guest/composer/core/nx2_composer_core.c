/* SPDX-License-Identifier: GPL-2.0-or-later
 * Pure C11 display composer core implementation (WP32).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "nx2_composer.h"
#include "../../../common/nx2p_gfx.h"

struct nx2c_slot {
	int occupied;
	int fd;
	uint64_t buf_id;
	uint32_t width;
	uint32_t height;
	uint32_t format;
};

struct nx2c_layer {
	int active;
	int64_t id;
	int32_t requested_comp;
	int32_t validated_comp;
	struct nx2c_rect display_frame;
	struct nx2c_frect source_crop;
	int32_t transform;
	int32_t blend_mode;
	float plane_alpha;
	int32_t z_order;
	int32_t dataspace;
	int has_color_xform;
	uint32_t geom_w;
	uint32_t geom_h;
	uint32_t geom_fmt;
	int has_geom;
	struct nx2c_slot slots[NX2C_MAX_BUFFER_SLOTS];
	int32_t slot_cap;
	int32_t current_slot;
	int acquire_fence;
	int has_latched_prev;
	int prev_presented_fd;
};

struct nx2c_composer {
	pthread_mutex_t lock;
	pthread_mutex_t cb_lock;

	struct nx2c_ops ops;
	struct nx2c_callbacks cb;
	int cb_registered;

	int dev_fd;
	struct nx2c_display_config cfg;
	uint32_t docked;
	int32_t power_mode;
	int32_t color_mode;
	int32_t render_intent;
	int has_color_xform;

	int vsync_enabled;
	int vsync_thread_up;
	int vsync_stop;
	pthread_t vsync_thread;
	int64_t last_vsync_ns;
	uint64_t last_vsync_count;

	int64_t next_layer_id;
	struct nx2c_layer layers[NX2C_MAX_LAYERS];

	struct nx2c_slot ct_slots[NX2C_MAX_BUFFER_SLOTS];
	int32_t ct_slot_cap;
	int32_t ct_current_slot;
	int ct_acquire_fence;

	int dirty;
	int validated;
	int has_pending_changes;
	int64_t device_fastpath_layer;
	uint64_t presented_frames;
	uint64_t direct_scanout_frames;
};

/* ---- default /dev/nx2gfx backend ---- */

static int dev_open_default(void *user)
{
	(void)user;
	return open(NX2P_GFX_DEVICE, O_RDWR | O_CLOEXEC);
}

static void dev_close_default(void *user, int fd)
{
	(void)user;
	if (fd >= 0)
		close(fd);
}

static int dev_get_display_default(void *user, int fd, int32_t *w, int32_t *h,
				   uint32_t *refresh_mhz, uint32_t *dpi, uint32_t *docked)
{
	(void)user;
	if (fd < 0)
		return -ENODEV;
	struct nx2p_gfx_display d;
	memset(&d, 0, sizeof(d));
	if (ioctl(fd, NX2P_GFX_DISPLAY, &d) != 0)
		return -errno;
	if (w) *w = (int32_t)d.width;
	if (h) *h = (int32_t)d.height;
	if (refresh_mhz) *refresh_mhz = d.refresh_mhz;
	if (dpi) *dpi = d.dpi;
	if (docked) *docked = d.docked;
	return 0;
}

static int dev_buf_info_default(void *user, int buf_fd, uint64_t *id,
				uint32_t *w, uint32_t *h, uint32_t *fmt)
{
	(void)user;
	if (buf_fd < 0)
		return -EBADF;
	struct nx2p_gfx_buffer b;
	memset(&b, 0, sizeof(b));
	if (ioctl(buf_fd, NX2P_BUF_INFO, &b) != 0)
		return -errno;
	if (id) *id = b.id;
	if (w) *w = b.width;
	if (h) *h = b.height;
	if (fmt) *fmt = b.format;
	return 0;
}

static int dev_present_default(void *user, int dev_fd, int buf_fd, int acquire_fence,
			       uint64_t expected_ns, uint64_t *frame,
			       int *out_present_fence, int *out_release_fence)
{
	(void)user;
	if (dev_fd < 0)
		return -ENODEV;
	struct nx2p_gfx_present p;
	memset(&p, 0, sizeof(p));
	p.buffer = buf_fd;
	p.acquire_fence = acquire_fence;
	p.expected_ns = expected_ns;
	p.present_fence = -1;
	p.release_fence = -1;
	if (ioctl(dev_fd, NX2P_GFX_PRESENT, &p) != 0)
		return -errno;
	if (frame) *frame = p.frame;
	if (out_present_fence) *out_present_fence = p.present_fence;
	else if (p.present_fence >= 0) close(p.present_fence);
	if (out_release_fence) *out_release_fence = p.release_fence;
	else if (p.release_fence >= 0) close(p.release_fence);
	return 0;
}

static int dev_set_vsync_default(void *user, int dev_fd, int enabled)
{
	(void)user;
	if (dev_fd < 0)
		return -ENODEV;
	uint32_t on = enabled ? 1U : 0U;
	if (ioctl(dev_fd, NX2P_GFX_VSYNC, &on) != 0)
		return -errno;
	return 0;
}

static int dev_set_brightness_default(void *user, int dev_fd, uint32_t permille)
{
	(void)user;
	if (dev_fd < 0)
		return -ENODEV;
	return ioctl(dev_fd, NX2P_GFX_BRIGHTNESS, &permille) != 0 ? -errno : 0;
}

static int dev_wait_vsync_default(void *user, int dev_fd, int timeout_ms,
				  int64_t *ns, uint64_t *count)
{
	(void)user;
	if (dev_fd < 0)
		return -ENODEV;
	struct pollfd pfd = { .fd = dev_fd, .events = POLLIN };
	int pr = poll(&pfd, 1, timeout_ms);
	if (pr <= 0)
		return pr == 0 ? -EAGAIN : -errno;
	if (!(pfd.revents & POLLIN))
		return -EAGAIN;
	struct nx2p_gfx_event ev[8];
	ssize_t r = read(dev_fd, ev, sizeof(ev));
	if (r < (ssize_t)sizeof(ev[0]))
		return r < 0 ? -errno : -EAGAIN;
	size_t n = (size_t)r / sizeof(ev[0]);
	for (size_t i = n; i > 0; i--) {
		if (ev[i - 1].type == NX2P_EV_VSYNC) {
			if (ns) *ns = (int64_t)ev[i - 1].ns;
			if (count) *count = ev[i - 1].count;
			return 0;
		}
	}
	return -EAGAIN;
}

/* ---- internal slot & layer helpers ---- */

static void close_fd_safe(int *fd)
{
	if (fd && *fd >= 0) {
		close(*fd);
		*fd = -1;
	}
}

static int dup_cloexec(int fd)
{
	if (fd < 0)
		return -1;
	return fcntl(fd, F_DUPFD_CLOEXEC, 0);
}

static void clear_slot(struct nx2c_slot *s)
{
	if (!s)
		return;
	close_fd_safe(&s->fd);
	memset(s, 0, sizeof(*s));
	s->fd = -1;
}

static void free_layer_resources(struct nx2c_layer *l)
{
	for (size_t i = 0; i < NX2C_MAX_BUFFER_SLOTS; i++)
		clear_slot(&l->slots[i]);
	close_fd_safe(&l->acquire_fence);
	close_fd_safe(&l->prev_presented_fd);
	memset(l, 0, sizeof(*l));
	l->acquire_fence = -1;
	l->prev_presented_fd = -1;
	l->current_slot = -1;
}

static struct nx2c_layer *find_layer_locked(struct nx2c_composer *c, int64_t layer_id)
{
	if (layer_id <= 0)
		return NULL;
	for (size_t i = 0; i < NX2C_MAX_LAYERS; i++) {
		if (c->layers[i].active && c->layers[i].id == layer_id)
			return &c->layers[i];
	}
	return NULL;
}

static int refresh_display_locked(struct nx2c_composer *c, int *dock_changed)
{
	int32_t w = NX2C_DEFAULT_W, h = NX2C_DEFAULT_H;
	uint32_t mhz = 60000U, dpi = 240U, docked = c->docked;
	if (c->ops.get_display && c->dev_fd >= 0) {
		int rc = c->ops.get_display(c->ops.user, c->dev_fd, &w, &h, &mhz, &dpi, &docked);
		if (rc < 0)
			return rc;
	}
	if (dock_changed)
		*dock_changed = (docked != c->docked);
	c->docked = docked;
	c->cfg.config_id = NX2C_CONFIG_ID;
	c->cfg.width = w > 0 ? w : NX2C_DEFAULT_W;
	c->cfg.height = h > 0 ? h : NX2C_DEFAULT_H;
	c->cfg.config_group = 0;
	c->cfg.hdr_output_type = NX2C_OUTPUT_SDR;
	c->cfg.dpi_x = dpi > 0 ? (float)dpi : NX2C_DEFAULT_DPI;
	c->cfg.dpi_y = dpi > 0 ? (float)dpi : NX2C_DEFAULT_DPI;
	if (mhz > 0)
		c->cfg.vsync_period_ns = (int32_t)(1000000000000ULL / mhz);
	else
		c->cfg.vsync_period_ns = NX2C_DEFAULT_PERIOD_NS;
	return 0;
}

static void *vsync_thread_main(void *arg)
{
	struct nx2c_composer *c = (struct nx2c_composer *)arg;
	for (;;) {
		pthread_mutex_lock(&c->lock);
		int stop = c->vsync_stop;
		int enabled = c->vsync_enabled;
		int dev_fd = c->dev_fd;
		int32_t period = c->cfg.vsync_period_ns;
		pthread_mutex_unlock(&c->lock);

		if (stop)
			break;
		if (!enabled || dev_fd < 0 || !c->ops.wait_vsync) {
			struct timespec ts = { 0, 10000000L };
			nanosleep(&ts, NULL);
			continue;
		}
		int64_t ts_ns = 0;
		uint64_t cnt = 0;
		int rc = c->ops.wait_vsync(c->ops.user, dev_fd, 100, &ts_ns, &cnt);
		if (rc != 0)
			continue;

		void (*on_vsync)(void *, int64_t, int64_t, int32_t) = NULL;
		void *cb_user = NULL;
		int fire = 0;
		pthread_mutex_lock(&c->lock);
		if (c->vsync_enabled && !c->vsync_stop && c->cb_registered && c->cb.on_vsync) {
			/* SurfaceFlinger logs a warning if two consecutive VSync timestamps match. */
			if (ts_ns <= c->last_vsync_ns)
				ts_ns = c->last_vsync_ns + 1;
			c->last_vsync_ns = ts_ns;
			c->last_vsync_count = cnt;
			on_vsync = c->cb.on_vsync;
			cb_user = c->cb.user;
			fire = 1;
		}
		pthread_mutex_unlock(&c->lock);
		if (fire) {
			pthread_mutex_lock(&c->cb_lock);
			on_vsync(cb_user, NX2C_PRIMARY_DISPLAY, ts_ns, period);
			pthread_mutex_unlock(&c->cb_lock);
		}
	}
	return NULL;
}

static int apply_slot_update(struct nx2c_composer *c, struct nx2c_slot *slots,
			     int32_t slot_cap, int32_t *cur_slot, int *fence_dst,
			     const struct nx2c_buffer_update *upd, struct nx2c_layer *geom_layer,
			     int *geom_changed)
{
	if (!upd || !upd->present)
		return NX2C_OK;
	if (upd->slot < 0 || upd->slot >= slot_cap || (size_t)upd->slot >= NX2C_MAX_BUFFER_SLOTS)
		return NX2C_ERR_BAD_PARAMETER;

	struct nx2c_slot *s = &slots[upd->slot];
	if (upd->has_handle) {
		if (upd->buf_fd < 0)
			return NX2C_ERR_BAD_PARAMETER;
		int dup_fd = dup_cloexec(upd->buf_fd);
		if (dup_fd < 0)
			return NX2C_ERR_BAD_PARAMETER;
		uint64_t bid = 0;
		uint32_t bw = 0, bh = 0, bfmt = 0;
		if (c->ops.buf_info) {
			if (c->ops.buf_info(c->ops.user, dup_fd, &bid, &bw, &bh, &bfmt) < 0) {
				close(dup_fd);
				return NX2C_ERR_BAD_PARAMETER;
			}
		}
		if (geom_changed && geom_layer) {
			if (!geom_layer->has_geom || geom_layer->geom_w != bw ||
			    geom_layer->geom_h != bh || geom_layer->geom_fmt != bfmt)
				*geom_changed = 1;
			geom_layer->has_geom = 1;
			geom_layer->geom_w = bw;
			geom_layer->geom_h = bh;
			geom_layer->geom_fmt = bfmt;
		}
		clear_slot(s);
		s->occupied = 1;
		s->fd = dup_fd;
		s->buf_id = bid;
		s->width = bw;
		s->height = bh;
		s->format = bfmt;
	} else if (!s->occupied) {
		return NX2C_ERR_BAD_PARAMETER;
	}

	*cur_slot = upd->slot;
	close_fd_safe(fence_dst);
	if (upd->acquire_fence >= 0)
		*fence_dst = dup_cloexec(upd->acquire_fence);
	return NX2C_OK;
}

/* ---- fast-path predicate & validate ---- */

static int rect_covers_screen(const struct nx2c_rect *r, int32_t w, int32_t h)
{
	return r->left == 0 && r->top == 0 && r->right == w && r->bottom == h;
}

static int frect_eq_screen(const struct nx2c_frect *r, int32_t w, int32_t h)
{
	return fabsf(r->left - 0.0f) < 1e-4f && fabsf(r->top - 0.0f) < 1e-4f &&
	       fabsf(r->right - (float)w) < 1e-4f && fabsf(r->bottom - (float)h) < 1e-4f;
}

static int layer_eligible_for_device(const struct nx2c_composer *c, const struct nx2c_layer *l)
{
	if (!l->active || l->has_color_xform || l->transform != NX2C_TRANSFORM_NONE)
		return 0;
	if (fabsf(l->plane_alpha - 1.0f) > 1e-4f)
		return 0;
	if (l->current_slot < 0 || !l->slots[l->current_slot].occupied)
		return 0;

	const struct nx2c_slot *s = &l->slots[l->current_slot];
	if ((int32_t)s->width != c->cfg.width || (int32_t)s->height != c->cfg.height)
		return 0;
	if (s->format != NX2P_FMT_RGBA_8888 && s->format != NX2P_FMT_RGBX_8888)
		return 0;
	if (s->format == NX2P_FMT_RGBA_8888 && l->blend_mode != NX2C_BLEND_NONE)
		return 0;
	if (s->format == NX2P_FMT_RGBX_8888 &&
	    l->blend_mode != NX2C_BLEND_NONE && l->blend_mode != NX2C_BLEND_PREMULTIPLIED)
		return 0;
	if (!rect_covers_screen(&l->display_frame, c->cfg.width, c->cfg.height))
		return 0;
	if (!frect_eq_screen(&l->source_crop, c->cfg.width, c->cfg.height))
		return 0;
	return 1;
}

static int validate_display_locked(struct nx2c_composer *c, struct nx2c_exec_result *out)
{
	size_t active_idx[NX2C_MAX_LAYERS];
	size_t active_n = 0;
	for (size_t i = 0; i < NX2C_MAX_LAYERS; i++) {
		if (c->layers[i].active)
			active_idx[active_n++] = i;
	}

	/* Sort ascending by z_order (tie-broken cleanly by layer id). */
	for (size_t i = 1; i < active_n; i++) {
		size_t key = active_idx[i];
		size_t j = i;
		while (j > 0) {
			const struct nx2c_layer *a = &c->layers[active_idx[j - 1]];
			const struct nx2c_layer *b = &c->layers[key];
			if (a->z_order < b->z_order ||
			    (a->z_order == b->z_order && a->id <= b->id))
				break;
			active_idx[j] = active_idx[j - 1];
			j--;
		}
		active_idx[j] = key;
	}

	/* Determine if a single top opaque full-screen untransformed RGBA layer covers the frame. */
	int64_t fastpath_id = 0;
	if (!c->has_color_xform && active_n > 0) {
		const struct nx2c_layer *top = &c->layers[active_idx[active_n - 1]];
		int only_or_occludes = (active_n == 1 ||
					(rect_covers_screen(&top->display_frame, c->cfg.width, c->cfg.height) &&
					 top->blend_mode == NX2C_BLEND_NONE));
		if (only_or_occludes && top->requested_comp != NX2C_COMP_CLIENT &&
		    top->requested_comp != NX2C_COMP_SOLID_COLOR &&
		    top->requested_comp != NX2C_COMP_SIDEBAND &&
		    layer_eligible_for_device(c, top)) {
			fastpath_id = top->id;
		}
	}

	struct nx2c_changed_layer *chg = NULL;
	size_t chg_n = 0;
	if (active_n > 0) {
		chg = (struct nx2c_changed_layer *)calloc(active_n, sizeof(*chg));
		if (!chg)
			return NX2C_ERR_NO_RESOURCES;
	}

	for (size_t k = 0; k < active_n; k++) {
		struct nx2c_layer *l = &c->layers[active_idx[k]];
		int32_t target_comp = (l->id == fastpath_id) ? NX2C_COMP_DEVICE : NX2C_COMP_CLIENT;
		l->validated_comp = target_comp;
		/* Spec rule: never request a composition type change for a layer requested as CLIENT. */
		if (l->requested_comp != NX2C_COMP_CLIENT && l->requested_comp != target_comp) {
			chg[chg_n].layer = l->id;
			chg[chg_n].composition = target_comp;
			chg_n++;
		}
	}

	c->device_fastpath_layer = fastpath_id;
	c->dirty = 0;
	c->validated = 1;
	c->has_pending_changes = (chg_n > 0);
	out->has_changed = (chg_n > 0);
	out->changed = chg;
	out->changed_count = chg_n;
	out->used_device_fastpath = (fastpath_id != 0);
	return NX2C_OK;
}

static int present_display_locked(struct nx2c_composer *c, const struct nx2c_display_cmd *cmd,
				  struct nx2c_exec_result *out)
{
	if (!c->validated || c->dirty || c->has_pending_changes)
		return NX2C_ERR_NOT_VALIDATED;

	int buf_fd = -1;
	int acq_fence = -1;
	struct nx2c_layer *fast_l = NULL;

	if (c->device_fastpath_layer != 0) {
		fast_l = find_layer_locked(c, c->device_fastpath_layer);
		if (!fast_l || fast_l->current_slot < 0 ||
		    !fast_l->slots[fast_l->current_slot].occupied)
			return NX2C_ERR_NOT_VALIDATED;
		buf_fd = fast_l->slots[fast_l->current_slot].fd;
		acq_fence = fast_l->acquire_fence;
		fast_l->acquire_fence = -1;
	} else {
		if (c->ct_current_slot < 0 || !c->ct_slots[c->ct_current_slot].occupied)
			return NX2C_ERR_BAD_PARAMETER;
		buf_fd = c->ct_slots[c->ct_current_slot].fd;
		acq_fence = c->ct_acquire_fence;
		c->ct_acquire_fence = -1;
	}

	uint64_t expected_ns = cmd->has_expected_present_time ? (uint64_t)cmd->expected_present_ns : 0ULL;
	uint64_t frame_seq = 0;
	int present_fence = -1;
	int release_fence = -1;

	if (c->power_mode == NX2C_POWER_ON && c->ops.present && c->dev_fd >= 0) {
		int rc = c->ops.present(c->ops.user, c->dev_fd, buf_fd, acq_fence,
					expected_ns, &frame_seq,
					&present_fence, &release_fence);
		close_fd_safe(&acq_fence);
		if (rc < 0)
			return rc == -EBADF ? NX2C_ERR_BAD_PARAMETER : NX2C_ERR_NO_RESOURCES;
	} else {
		close_fd_safe(&acq_fence);
		frame_seq = c->presented_frames + 1ULL;
	}

	c->presented_frames = frame_seq;
	if (fast_l)
		c->direct_scanout_frames++;
	out->used_device_fastpath = (fast_l != NULL);
	out->present_fence_fd = present_fence;

	if (release_fence >= 0) {
		if (fast_l) {
			out->releases = (struct nx2c_release_fence *)calloc(1, sizeof(*out->releases));
			if (out->releases) {
				out->releases[0].layer = fast_l->id;
				out->releases[0].fence_fd = release_fence;
				out->release_count = 1U;
			} else {
				close(release_fence);
			}
		} else {
			close(release_fence);
		}
	}
	return NX2C_OK;
}

/* ---- public API ---- */

struct nx2c_composer *nx2c_create(const struct nx2c_ops *ops)
{
	struct nx2c_composer *c = (struct nx2c_composer *)calloc(1, sizeof(*c));
	if (!c)
		return NULL;
	pthread_mutex_init(&c->lock, NULL);
	pthread_mutex_init(&c->cb_lock, NULL);
	c->dev_fd = -1;
	c->power_mode = NX2C_POWER_OFF;
	c->color_mode = NX2C_COLOR_MODE_NATIVE;
	c->render_intent = NX2C_INTENT_COLORIMETRIC;
	c->next_layer_id = 1;
	c->ct_slot_cap = NX2C_MAX_BUFFER_SLOTS;
	c->ct_current_slot = -1;
	c->ct_acquire_fence = -1;
	c->dirty = 1;

	for (size_t i = 0; i < NX2C_MAX_LAYERS; i++) {
		c->layers[i].acquire_fence = -1;
		c->layers[i].prev_presented_fd = -1;
		c->layers[i].current_slot = -1;
	}
	for (size_t i = 0; i < NX2C_MAX_BUFFER_SLOTS; i++)
		c->ct_slots[i].fd = -1;

	if (ops) {
		c->ops = *ops;
	} else {
		c->ops.open_dev = dev_open_default;
		c->ops.close_dev = dev_close_default;
		c->ops.get_display = dev_get_display_default;
		c->ops.buf_info = dev_buf_info_default;
		c->ops.present = dev_present_default;
		c->ops.set_vsync = dev_set_vsync_default;
		c->ops.set_brightness = dev_set_brightness_default;
		c->ops.wait_vsync = dev_wait_vsync_default;
	}

	if (c->ops.open_dev)
		c->dev_fd = c->ops.open_dev(c->ops.user);
	(void)refresh_display_locked(c, NULL);
	return c;
}

void nx2c_destroy(struct nx2c_composer *c)
{
	if (!c)
		return;
	pthread_mutex_lock(&c->lock);
	c->vsync_stop = 1;
	if (c->vsync_enabled && c->ops.set_vsync && c->dev_fd >= 0)
		(void)c->ops.set_vsync(c->ops.user, c->dev_fd, 0);
	c->vsync_enabled = 0;
	int thread_up = c->vsync_thread_up;
	pthread_t tid = c->vsync_thread;
	c->vsync_thread_up = 0;
	pthread_mutex_unlock(&c->lock);

	if (thread_up)
		pthread_join(tid, NULL);

	for (size_t i = 0; i < NX2C_MAX_LAYERS; i++) {
		if (c->layers[i].active)
			free_layer_resources(&c->layers[i]);
	}
	for (size_t i = 0; i < NX2C_MAX_BUFFER_SLOTS; i++)
		clear_slot(&c->ct_slots[i]);
	close_fd_safe(&c->ct_acquire_fence);

	if (c->dev_fd >= 0 && c->ops.close_dev) {
		c->ops.close_dev(c->ops.user, c->dev_fd);
		c->dev_fd = -1;
	}
	pthread_mutex_destroy(&c->cb_lock);
	pthread_mutex_destroy(&c->lock);
	free(c);
}

int nx2c_get_capabilities(struct nx2c_composer *c, int32_t *out, size_t cap, size_t *out_n)
{
	if (!c || !out_n)
		return NX2C_ERR_BAD_PARAMETER;
	static const int32_t caps[] = { NX2C_CAP_LAYER_LIFECYCLE_BATCH_COMMAND };
	*out_n = 1U;
	if (out && cap >= 1U)
		out[0] = caps[0];
	return NX2C_OK;
}

int nx2c_register_callback(struct nx2c_composer *c, const struct nx2c_callbacks *cb)
{
	if (!c || !cb || !cb->on_hotplug)
		return NX2C_ERR_BAD_PARAMETER;
	pthread_mutex_lock(&c->lock);
	c->cb = *cb;
	c->cb_registered = 1;
	pthread_mutex_unlock(&c->lock);

	pthread_mutex_lock(&c->cb_lock);
	cb->on_hotplug(cb->user, NX2C_PRIMARY_DISPLAY, 1);
	pthread_mutex_unlock(&c->cb_lock);
	return NX2C_OK;
}

static int create_layer_locked(struct nx2c_composer *c, int64_t display,
			       int32_t slot_count, int64_t *out_layer)
{
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;
	if (slot_count <= 0)
		slot_count = 3;
	if ((size_t)slot_count > NX2C_MAX_BUFFER_SLOTS)
		slot_count = NX2C_MAX_BUFFER_SLOTS;

	for (size_t i = 0; i < NX2C_MAX_LAYERS; i++) {
		if (!c->layers[i].active) {
			struct nx2c_layer *l = &c->layers[i];
			memset(l, 0, sizeof(*l));
			l->active = 1;
			l->id = c->next_layer_id++;
			l->requested_comp = NX2C_COMP_DEVICE;
			l->validated_comp = NX2C_COMP_CLIENT;
			l->plane_alpha = 1.0f;
			l->blend_mode = NX2C_BLEND_PREMULTIPLIED;
			l->slot_cap = slot_count;
			l->current_slot = -1;
			l->acquire_fence = -1;
			l->prev_presented_fd = -1;
			for (size_t s = 0; s < NX2C_MAX_BUFFER_SLOTS; s++)
				l->slots[s].fd = -1;
			c->dirty = 1;
			if (out_layer)
				*out_layer = l->id;
			return NX2C_OK;
		}
	}
	return NX2C_ERR_NO_RESOURCES;
}

int nx2c_create_layer(struct nx2c_composer *c, int64_t display, int32_t slot_count, int64_t *out_layer)
{
	if (!c || !out_layer)
		return NX2C_ERR_BAD_PARAMETER;
	pthread_mutex_lock(&c->lock);
	int rc = create_layer_locked(c, display, slot_count, out_layer);
	pthread_mutex_unlock(&c->lock);
	return rc;
}

int nx2c_destroy_layer(struct nx2c_composer *c, int64_t display, int64_t layer)
{
	if (!c)
		return NX2C_ERR_BAD_PARAMETER;
	pthread_mutex_lock(&c->lock);
	if (display != NX2C_PRIMARY_DISPLAY) {
		pthread_mutex_unlock(&c->lock);
		return NX2C_ERR_BAD_DISPLAY;
	}
	struct nx2c_layer *l = find_layer_locked(c, layer);
	if (!l) {
		pthread_mutex_unlock(&c->lock);
		return NX2C_ERR_BAD_LAYER;
	}
	free_layer_resources(l);
	c->dirty = 1;
	pthread_mutex_unlock(&c->lock);
	return NX2C_OK;
}

int nx2c_get_active_config(struct nx2c_composer *c, int64_t display, int32_t *out_config)
{
	if (!c || !out_config)
		return NX2C_ERR_BAD_PARAMETER;
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;
	*out_config = NX2C_CONFIG_ID;
	return NX2C_OK;
}

int nx2c_set_active_config(struct nx2c_composer *c, int64_t display, int32_t config)
{
	if (!c)
		return NX2C_ERR_BAD_PARAMETER;
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;
	if (config != NX2C_CONFIG_ID)
		return NX2C_ERR_BAD_CONFIG;
	return NX2C_OK;
}

int nx2c_get_display_configs(struct nx2c_composer *c, int64_t display,
			     int32_t *out, size_t cap, size_t *out_n)
{
	if (!c || !out_n)
		return NX2C_ERR_BAD_PARAMETER;
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;
	*out_n = 1U;
	if (out && cap >= 1U)
		out[0] = NX2C_CONFIG_ID;
	return NX2C_OK;
}

int nx2c_get_display_configurations(struct nx2c_composer *c, int64_t display,
				    struct nx2c_display_config *out, size_t cap, size_t *out_n)
{
	if (!c || !out_n)
		return NX2C_ERR_BAD_PARAMETER;
	pthread_mutex_lock(&c->lock);
	if (display != NX2C_PRIMARY_DISPLAY) {
		pthread_mutex_unlock(&c->lock);
		return NX2C_ERR_BAD_DISPLAY;
	}
	(void)refresh_display_locked(c, NULL);
	*out_n = 1U;
	if (out && cap >= 1U)
		out[0] = c->cfg;
	pthread_mutex_unlock(&c->lock);
	return NX2C_OK;
}

int nx2c_get_display_attribute(struct nx2c_composer *c, int64_t display, int32_t config,
				 int32_t attr, int32_t *out_val)
{
	if (!c || !out_val)
		return NX2C_ERR_BAD_PARAMETER;
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;
	if (config != NX2C_CONFIG_ID)
		return NX2C_ERR_BAD_CONFIG;
	pthread_mutex_lock(&c->lock);
	struct nx2c_display_config cfg = c->cfg;
	pthread_mutex_unlock(&c->lock);

	switch (attr) {
	case NX2C_ATTR_WIDTH:        *out_val = cfg.width; return NX2C_OK;
	case NX2C_ATTR_HEIGHT:       *out_val = cfg.height; return NX2C_OK;
	case NX2C_ATTR_VSYNC_PERIOD: *out_val = cfg.vsync_period_ns; return NX2C_OK;
	case NX2C_ATTR_DPI_X:        *out_val = (int32_t)(cfg.dpi_x * 1000.0f); return NX2C_OK;
	case NX2C_ATTR_DPI_Y:        *out_val = (int32_t)(cfg.dpi_y * 1000.0f); return NX2C_OK;
	case NX2C_ATTR_CONFIG_GROUP: *out_val = cfg.config_group; return NX2C_OK;
	default:                     return NX2C_ERR_BAD_PARAMETER;
	}
}

int nx2c_get_display_capabilities(struct nx2c_composer *c, int64_t display,
				  int32_t *out, size_t cap, size_t *out_n)
{
	if (!c || !out_n)
		return NX2C_ERR_BAD_PARAMETER;
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;
	*out_n = 0U; /* No doze, suspend, protected content, or idle timer. */
	if (c->ops.set_brightness && out && cap)
		out[(*out_n)++] = NX2C_DCAP_BRIGHTNESS;
	return NX2C_OK;
}

int nx2c_get_display_connection_type(struct nx2c_composer *c, int64_t display, int32_t *out_type)
{
	if (!c || !out_type)
		return NX2C_ERR_BAD_PARAMETER;
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;
	*out_type = NX2C_CONN_INTERNAL;
	return NX2C_OK;
}

int nx2c_get_display_name(struct nx2c_composer *c, int64_t display, char *buf, size_t size)
{
	if (!c || !buf || size == 0)
		return NX2C_ERR_BAD_PARAMETER;
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;
	pthread_mutex_lock(&c->lock);
	uint32_t docked = c->docked;
	pthread_mutex_unlock(&c->lock);
	snprintf(buf, size, docked ? "NX2Phone Display (Docked)" : "NX2Phone Display");
	return NX2C_OK;
}

int nx2c_get_display_vsync_period(struct nx2c_composer *c, int64_t display, int32_t *out_ns)
{
	if (!c || !out_ns)
		return NX2C_ERR_BAD_PARAMETER;
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;
	pthread_mutex_lock(&c->lock);
	*out_ns = c->cfg.vsync_period_ns;
	pthread_mutex_unlock(&c->lock);
	return NX2C_OK;
}

int nx2c_get_color_modes(struct nx2c_composer *c, int64_t display, int32_t *out, size_t cap, size_t *out_n)
{
	if (!c || !out_n)
		return NX2C_ERR_BAD_PARAMETER;
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;
	*out_n = 1U;
	if (out && cap >= 1U)
		out[0] = NX2C_COLOR_MODE_NATIVE;
	return NX2C_OK;
}

int nx2c_get_render_intents(struct nx2c_composer *c, int64_t display, int32_t mode,
			    int32_t *out, size_t cap, size_t *out_n)
{
	if (!c || !out_n)
		return NX2C_ERR_BAD_PARAMETER;
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;
	if (mode < 0 || mode > 9)
		return NX2C_ERR_BAD_PARAMETER;
	if (mode != NX2C_COLOR_MODE_NATIVE)
		return NX2C_ERR_UNSUPPORTED;
	*out_n = 1U;
	if (out && cap >= 1U)
		out[0] = NX2C_INTENT_COLORIMETRIC;
	return NX2C_OK;
}

int nx2c_set_color_mode(struct nx2c_composer *c, int64_t display, int32_t mode, int32_t intent)
{
	if (!c)
		return NX2C_ERR_BAD_PARAMETER;
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;
	if (mode < 0 || mode > 9 || intent < 0 || intent > 3)
		return NX2C_ERR_BAD_PARAMETER;
	if (mode != NX2C_COLOR_MODE_NATIVE || intent != NX2C_INTENT_COLORIMETRIC)
		return NX2C_ERR_UNSUPPORTED;
	pthread_mutex_lock(&c->lock);
	c->color_mode = mode;
	c->render_intent = intent;
	pthread_mutex_unlock(&c->lock);
	return NX2C_OK;
}

int nx2c_get_max_virtual_display_count(struct nx2c_composer *c, int32_t *out_count)
{
	if (!c || !out_count)
		return NX2C_ERR_BAD_PARAMETER;
	*out_count = 0;
	return NX2C_OK;
}

int nx2c_set_power_mode(struct nx2c_composer *c, int64_t display, int32_t mode)
{
	if (!c)
		return NX2C_ERR_BAD_PARAMETER;
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;
	if (mode < 0 || mode > NX2C_POWER_ON_SUSPEND)
		return NX2C_ERR_BAD_PARAMETER;
	if (mode != NX2C_POWER_OFF && mode != NX2C_POWER_ON)
		return NX2C_ERR_UNSUPPORTED;
	pthread_mutex_lock(&c->lock);
	c->power_mode = mode;
	pthread_mutex_unlock(&c->lock);
	return NX2C_OK;
}

int nx2c_set_vsync_enabled(struct nx2c_composer *c, int64_t display, int enabled)
{
	if (!c || (enabled != 0 && enabled != 1))
		return NX2C_ERR_BAD_PARAMETER;
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;

	pthread_mutex_lock(&c->lock);
	if (c->ops.set_vsync && c->dev_fd >= 0) {
		int rc = c->ops.set_vsync(c->ops.user, c->dev_fd, enabled);
		if (rc < 0) {
			pthread_mutex_unlock(&c->lock);
			return NX2C_ERR_UNSUPPORTED;
		}
	}
	c->vsync_enabled = enabled;
	if (enabled && !c->vsync_thread_up && c->ops.wait_vsync && c->dev_fd >= 0) {
		if (pthread_create(&c->vsync_thread, NULL, vsync_thread_main, c) == 0)
			c->vsync_thread_up = 1;
	}
	pthread_mutex_unlock(&c->lock);
	return NX2C_OK;
}

int nx2c_set_client_target_slot_count(struct nx2c_composer *c, int64_t display, int32_t count)
{
	if (!c || count <= 0)
		return NX2C_ERR_BAD_PARAMETER;
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;
	if ((size_t)count > NX2C_MAX_BUFFER_SLOTS)
		return NX2C_ERR_NO_RESOURCES;
	pthread_mutex_lock(&c->lock);
	c->ct_slot_cap = count;
	pthread_mutex_unlock(&c->lock);
	return NX2C_OK;
}

int nx2c_get_client_target_support(struct nx2c_composer *c, int64_t display,
				   int32_t w, int32_t h, uint32_t fmt, int32_t dataspace)
{
	(void)dataspace;
	if (!c)
		return NX2C_ERR_BAD_PARAMETER;
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;
	pthread_mutex_lock(&c->lock);
	int32_t dw = c->cfg.width, dh = c->cfg.height;
	pthread_mutex_unlock(&c->lock);
	if (w != dw || h != dh)
		return NX2C_ERR_UNSUPPORTED;
	if (fmt != NX2P_FMT_RGBA_8888 && fmt != NX2P_FMT_RGBX_8888 && fmt != NX2P_FMT_BGRA_8888)
		return NX2C_ERR_UNSUPPORTED;
	return NX2C_OK;
}

int nx2c_get_known_vsync_sample(struct nx2c_composer *c, int64_t display,
				struct nx2c_vsync_sample *out)
{
	if (!c || !out)
		return NX2C_ERR_BAD_PARAMETER;
	if (display != NX2C_PRIMARY_DISPLAY)
		return NX2C_ERR_BAD_DISPLAY;
	pthread_mutex_lock(&c->lock);
	if (c->last_vsync_ns <= 0) {
		pthread_mutex_unlock(&c->lock);
		return NX2C_ERR_UNSUPPORTED;
	}
	out->timestamp_ns = c->last_vsync_ns;
	out->period_ns = c->cfg.vsync_period_ns;
	pthread_mutex_unlock(&c->lock);
	return NX2C_OK;
}

int nx2c_refresh_display_state(struct nx2c_composer *c, int *out_docked)
{
	if (!c)
		return NX2C_ERR_BAD_PARAMETER;
	int changed = 0;
	int cb_ok = 0;
	void (*on_refresh)(void *, int64_t) = NULL;
	void *cb_user = NULL;

	pthread_mutex_lock(&c->lock);
	(void)refresh_display_locked(c, &changed);
	if (out_docked)
		*out_docked = (int)c->docked;
	if (changed && c->cb_registered && c->cb.on_refresh) {
		on_refresh = c->cb.on_refresh;
		cb_user = c->cb.user;
		cb_ok = 1;
	}
	pthread_mutex_unlock(&c->lock);

	if (cb_ok) {
		pthread_mutex_lock(&c->cb_lock);
		on_refresh(cb_user, NX2C_PRIMARY_DISPLAY);
		pthread_mutex_unlock(&c->cb_lock);
	}
	return NX2C_OK;
}

int nx2c_execute_command(struct nx2c_composer *c, const struct nx2c_display_cmd *cmd,
			 struct nx2c_exec_result *out)
{
	if (!c || !cmd || !out)
		return NX2C_ERR_BAD_PARAMETER;
	memset(out, 0, sizeof(*out));
	out->present_fence_fd = -1;

	pthread_mutex_lock(&c->lock);
	if (cmd->display != NX2C_PRIMARY_DISPLAY) {
		out->error_code = NX2C_ERR_BAD_DISPLAY;
		pthread_mutex_unlock(&c->lock);
		return out->error_code;
	}

	int err = NX2C_OK;
	for (size_t i = 0; i < cmd->layer_count; i++) {
		const struct nx2c_layer_cmd *lc = &cmd->layers[i];
		if (lc->lifecycle_op == NX2C_LAYER_CREATE) {
			if (lc->layer > 0 && find_layer_locked(c, lc->layer)) {
				err = NX2C_ERR_BAD_LAYER;
				break;
			}
			int64_t tmp = 0;
			int rc = create_layer_locked(c, cmd->display, lc->new_slot_count, &tmp);
			if (rc != NX2C_OK) {
				err = rc;
				break;
			}
			struct nx2c_layer *created = find_layer_locked(c, tmp);
			if (created && lc->layer > 0)
				created->id = lc->layer;
		} else if (lc->lifecycle_op == NX2C_LAYER_DESTROY) {
			struct nx2c_layer *l = find_layer_locked(c, lc->layer);
			if (!l) {
				err = NX2C_ERR_BAD_LAYER;
				break;
			}
			free_layer_resources(l);
			c->dirty = 1;
			continue;
		}

		struct nx2c_layer *l = find_layer_locked(c, lc->layer);
		if (!l) {
			err = NX2C_ERR_BAD_LAYER;
			break;
		}
		if (lc->has_composition && l->requested_comp != lc->composition) {
			l->requested_comp = lc->composition;
			c->dirty = 1;
		}
		if (lc->has_display_frame) {
			l->display_frame = lc->display_frame;
			c->dirty = 1;
		}
		if (lc->has_source_crop) {
			l->source_crop = lc->source_crop;
			c->dirty = 1;
		}
		if (lc->has_transform && l->transform != lc->transform) {
			l->transform = lc->transform;
			c->dirty = 1;
		}
		if (lc->has_blend_mode && l->blend_mode != lc->blend_mode) {
			l->blend_mode = lc->blend_mode;
			c->dirty = 1;
		}
		if (lc->has_plane_alpha && fabsf(l->plane_alpha - lc->plane_alpha) > 1e-4f) {
			l->plane_alpha = lc->plane_alpha;
			c->dirty = 1;
		}
		if (lc->has_z_order && l->z_order != lc->z_order) {
			l->z_order = lc->z_order;
			c->dirty = 1;
		}
		if (lc->has_dataspace && l->dataspace != lc->dataspace) {
			l->dataspace = lc->dataspace;
			c->dirty = 1;
		}
		if (lc->has_color_transform) {
			l->has_color_xform = lc->color_transform_non_identity;
			c->dirty = 1;
		}
		if (lc->slots_to_clear && lc->slots_to_clear_count > 0) {
			for (size_t s = 0; s < lc->slots_to_clear_count; s++) {
				int32_t sl = lc->slots_to_clear[s];
				if (sl >= 0 && sl < l->slot_cap)
					clear_slot(&l->slots[sl]);
			}
		}
		int geom_changed = 0;
		err = apply_slot_update(c, l->slots, l->slot_cap, &l->current_slot,
					&l->acquire_fence, &lc->buffer, l, &geom_changed);
		if (err != NX2C_OK)
			break;
		if (geom_changed)
			c->dirty = 1;
	}

	if (err == NX2C_OK && cmd->has_color_transform) {
		c->has_color_xform = cmd->color_transform_non_identity;
		c->dirty = 1;
	}
	if (err == NX2C_OK && cmd->client_target.present) {
		err = apply_slot_update(c, c->ct_slots, c->ct_slot_cap,
					&c->ct_current_slot, &c->ct_acquire_fence,
					&cmd->client_target, NULL, NULL);
	}
	if (err == NX2C_OK && cmd->has_brightness) {
		const float b = cmd->brightness;
		if (!(b >= 0.0f && b <= 1.0f) && b != -1.0f)
			err = NX2C_ERR_BAD_PARAMETER;
		else if (!c->ops.set_brightness)
			err = NX2C_ERR_UNSUPPORTED;
		else if (c->ops.set_brightness(c->ops.user, c->dev_fd, b < 0.0f ? 0U : (uint32_t)(b * 1000.0f + 0.5f)) < 0)
			err = NX2C_ERR_NO_RESOURCES;
	}
	if (err == NX2C_OK && cmd->do_accept_changes) {
		if (!c->validated) {
			err = NX2C_ERR_NOT_VALIDATED;
		} else {
			for (size_t i = 0; i < NX2C_MAX_LAYERS; i++) {
				if (c->layers[i].active)
					c->layers[i].requested_comp = c->layers[i].validated_comp;
			}
			c->has_pending_changes = 0;
		}
	}
	if (err == NX2C_OK && cmd->do_present_or_validate) {
		if (c->validated && !c->dirty && !c->has_pending_changes &&
		    c->device_fastpath_layer != 0) {
			err = present_display_locked(c, cmd, out);
			if (err == NX2C_OK) {
				out->pov_valid = 1;
				out->pov_result = NX2C_POV_PRESENTED;
			}
		} else {
			err = validate_display_locked(c, out);
			if (err == NX2C_OK) {
				out->pov_valid = 1;
				out->pov_result = NX2C_POV_VALIDATED;
			}
		}
	} else {
		if (err == NX2C_OK && cmd->do_validate)
			err = validate_display_locked(c, out);
		if (err == NX2C_OK && cmd->do_present)
			err = present_display_locked(c, cmd, out);
	}

	out->error_code = err;
	pthread_mutex_unlock(&c->lock);
	return err;
}

void nx2c_free_exec_result(struct nx2c_exec_result *res)
{
	if (!res)
		return;
	free(res->changed);
	close_fd_safe(&res->present_fence_fd);
	if (res->releases) {
		for (size_t i = 0; i < res->release_count; i++)
			close_fd_safe(&res->releases[i].fence_fd);
		free(res->releases);
	}
	memset(res, 0, sizeof(*res));
	res->present_fence_fd = -1;
}

void nx2c_dump(struct nx2c_composer *c, char *buf, size_t size)
{
	if (!c || !buf || size == 0)
		return;
	pthread_mutex_lock(&c->lock);
	size_t n_layers = 0;
	for (size_t i = 0; i < NX2C_MAX_LAYERS; i++)
		if (c->layers[i].active)
			n_layers++;
	snprintf(buf, size,
		 "NX2Phone Composer %dx%d @ %d ns docked=%u power=%d vsync=%d "
		 "layers=%zu frames=%llu fastpath=%llu\n",
		 c->cfg.width, c->cfg.height, c->cfg.vsync_period_ns,
		 c->docked, c->power_mode, c->vsync_enabled, n_layers,
		 (unsigned long long)c->presented_frames,
		 (unsigned long long)c->direct_scanout_frames);
	pthread_mutex_unlock(&c->lock);
}
