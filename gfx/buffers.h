/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host-side buffer table, CPU/GPU coherency state machine, presenter queue
 * and VSync pacing behind host/include/nx2p_gfx_host.h (WP32).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_GFX_BUFFERS_H
#define NX2_GFX_BUFFERS_H

#include <stddef.h>
#include <stdint.h>

#include "../host/include/nx2p_gfx_host.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX2P_SCR_DEFAULT_W      1280U
#define NX2P_SCR_DEFAULT_H      720U
#define NX2P_SCR_REFRESH_MHZ    60000U
#define NX2P_SCR_DPI            240U
#define NX2P_SCR_PERIOD_NS      16666667ULL
#define NX2P_PRESENT_MAX_AHEAD  2U

enum nx2_buf_backend {
	NX2_BUF_BACKEND_AUTO = 0,
	NX2_BUF_BACKEND_SIM,
	NX2_BUF_BACKEND_GL_EGLIMAGE,
	NX2_BUF_BACKEND_GL_CPU_FALLBACK,
	NX2_BUF_BACKEND_GL_SHARED,   /* shared contexts even where images work */
};

typedef void (*nx2_buf_present_cb)(uint64_t frame_seq, uint64_t buf_id,
				   uint32_t crc32, uint64_t present_ns,
				   void *userdata);

struct nx2_buffers_config {
	uint64_t max_cpu_bytes;      /* 0: unlimited */
	uint64_t max_tex_bytes;      /* 0: unlimited */
	uint32_t max_buffers;        /* 0: default (2048) */
	int backend;                 /* enum nx2_buf_backend */
	int force_cpu_fallback;      /* 1: simulate m8.image_share_ok=false on GL */
	int headless_gl;             /* 1: Mesa surfaceless presenter FBO (no NWindow) */
	int pace_60hz;               /* -1: auto (sim/switch2=1, host=0), 0=off, 1=on */
	int use_external_egl_dpy;    /* 1: acquire host_egl_dpy via nx2gpu_egl_acquire */
	int enable_present_log;      /* 1: log checksum per presented frame */
	int capture_presented;       /* 1: mirror GL presented pixels for read_presented() */
	const char *ppm_dir;         /* non-NULL: write binary P6 frame-%06llu.ppm */
	nx2_buf_present_cb on_present;
	void *on_present_user;
};

struct nx2_buffers_stats {
	uint64_t cpu_bytes;
	uint64_t cpu_bytes_peak;
	uint64_t tex_bytes;
	uint64_t tex_bytes_peak;
	uint64_t alloc_count;
	uint64_t free_count;
	uint64_t live_count;
	uint64_t live_peak;
	uint64_t uploads;
	uint64_t downloads;
	uint64_t skipped_uploads;
	uint64_t skipped_downloads;
	uint64_t presents_acked;
	uint64_t presents_shown;
	uint64_t presents_dropped;
	uint64_t presents_hidden;    /* behind the curtain */
	uint32_t queue_depth;
	uint32_t queue_depth_max;
	uint64_t vsync_ticks;
	uint64_t invalid_transitions;
	uint64_t last_frame_seq;
	uint32_t last_frame_crc32;
	int has_egl_image;
	int has_khr_fence;
	int using_cpu_fallback;
	int using_shared_contexts;   /* no EGLImage, but one group for all contexts */
	int gl_active;
	int docked;
};

int nx2_buffers_init(const struct nx2_buffers_config *cfg);
void nx2_buffers_fini(void);

void nx2_buffers_set_docked(int docked);
void nx2_buffers_stats(struct nx2_buffers_stats *st);
uint32_t nx2_buffers_crc32(const void *data, size_t len);

/* Copies the most recently presented frame (1280x720x4 RGBA, row 0 on top).
 * Returns 0 on success or negative errno if no frame was presented yet. */
int nx2_buffers_read_presented(uint32_t *out_rgba, size_t out_bytes,
			       uint64_t *out_frame, uint32_t *out_crc32);
/* The next picture is copied for nx2_buffers_read_presented(), also from the
 * console's window. It costs that picture some milliseconds. */
void nx2_buffers_capture_next(void);
/* The same, and the present one is shown once more: when nothing moves, no
 * next one comes. read_presented() has none until then. */
void nx2_buffers_capture_now(void);

/* Pictures of the host itself, from a buffer as the phone has them. They are
 * not counted among the phone's and do not call on_present. */
int nx2_buffers_show_own(uint64_t id, uint64_t expected_ns);
/* A curtain in front of what the phone draws. While it is closed only the
 * host's own pictures are on the screen; for the phone its pictures are shown
 * at once. When it opens, the latest of them comes up out of the dark. */
void nx2_buffers_curtain(int closed);

#ifdef __cplusplus
}
#endif
#endif
