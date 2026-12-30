/* SPDX-License-Identifier: GPL-2.0-or-later
 * PC Mesa surfaceless host replacement providing real EGLImage-backed /dev/nx2gfx buffers for tests.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_MOCK_HOST_GFX_H
#define NX2_MOCK_HOST_GFX_H

#include <stdint.h>
#include "../../common/nx2p_gfx.h"
#include "../../guest/egl/nx2_egl_abi.h"

struct mock_buf_stats {
	int gpu_begin_reads;
	int gpu_begin_writes;
	int gpu_end_reads;
	int gpu_end_writes;
	int image_calls;
	uint32_t state;
};

int mock_host_init(void);
void mock_host_fini(void);
const struct nx2_host_ops *mock_host_ops(void);

/* Allocates a /dev/nx2gfx buffer with row-0-top CPU shadow storage and returns its synthetic fd. */
int mock_buf_alloc(uint32_t w, uint32_t h, uint32_t format, uint64_t *out_id);
void mock_buf_close_fd(int fd);
int mock_buf_live_fds(void);
int mock_buf_live_count(void);

/* CPU writes to row-0-top RGBA8888 buffer (marks CPU_VALID, clears GPU_VALID). */
int mock_buf_write_cpu(uint64_t id, const uint32_t *rgba_top_down, uint32_t w, uint32_t h);

/* Reads back actual row-0-top RGBA8888 pixels from GPU EGLImage (requires a current host GL context
 * or uses an internal readback context when none is current). */
int mock_buf_read_pixels(uint64_t id, uint32_t *out_rgba_top_down, uint32_t w, uint32_t h);

int mock_buf_get_stats(uint64_t id, struct mock_buf_stats *out);

#endif
