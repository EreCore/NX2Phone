/* SPDX-License-Identifier: GPL-2.0-or-later
 * The host side behind /dev/nx2gfx (common/nx2p_gfx.h).
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * gfx/buffers.c implements it for the console and for the simulator. The
 * kernel's device calls it on whatever thread made the system call; the EGL
 * driver of the guest calls nx2h_buf_image() through nx2_hostcall.
 * Results: 0 or a negative Linux errno.
 */
#ifndef NX2P_GFX_HOST_H
#define NX2P_GFX_HOST_H
#include <stdint.h>
#include "../../common/nx2p_gfx.h"

#ifdef __cplusplus
extern "C" {
#endif

/* fills stride, size, planes and id; the memory is zeroed */
int nx2h_buf_alloc(struct nx2p_gfx_buffer *b);
void nx2h_buf_free(uint64_t id);                 /* the last descriptor is closed */
/* begin: brings the newest contents to the CPU copy if mode has READ, and
 * gives its address. end after WRITE: the texture is stale, the next GPU use
 * brings it up to date. */
int nx2h_buf_access(uint64_t id, int begin, uint32_t mode, uint64_t *address);
uint32_t nx2h_buf_state(uint64_t id);

/* For the EGL driver, on a thread with a current context: the host's
 * EGLImageKHR of the buffer (NULL: none, eglGetError says why). It stays valid
 * as long as the buffer. gpu_begin/gpu_end enclose every use: begin uploads
 * what the CPU wrote, end with write=1 marks the CPU copy stale. */
void *nx2h_buf_image(uint64_t id);
/* Where the host has no EGLImage, contexts share their textures instead: the
 * driver creates all of its contexts as partners of this one (NULL: images
 * work, or nothing but copies does) and uses the buffer's texture itself,
 * with the same rules as the image. 0: none. */
void *nx2h_buf_share_context(void);
uint32_t nx2h_buf_texture(uint64_t id);
int nx2h_buf_gpu_begin(uint64_t id, int write);
int nx2h_buf_gpu_end(uint64_t id, int write);

/* the screen */
int nx2h_scr_info(struct nx2p_gfx_display *d);
int nx2h_scr_present(uint64_t id, uint64_t expected_ns, uint64_t *frame);
/* blocks until the next refresh; the time and the number of refreshes so far */
int nx2h_scr_vsync(uint64_t *ns, uint64_t *count);
/* the last picture that was on the screen (or was given up), and when; never blocks */
/* how much light the screen gives, 0 to 1000; pictures are dimmed when they are drawn */
int nx2h_scr_brightness(uint32_t permille);

#ifdef __cplusplus
}
#endif
#endif
