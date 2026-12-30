/* SPDX-License-Identifier: GPL-2.0-or-later
 * The pictures of a video as the software decoders make them (4:2:0), to RGBA.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_YUV_H
#define NX2_YUV_H
#include <stddef.h>
#include <stdint.h>

struct nx2_yuv {
	const uint8_t *y, *cb, *cr;
	size_t y_stride, c_stride;
	int step;                    /* from one Cb to the next: 1 in a plane of its own, 2 beside Cr */
};

/* What format (NX2P_FMT_YV12 or _YCBCR_420_888) at pixels looks like, laid out as in buffers.c. 0, or -1: neither */
int nx2_yuv_layout(struct nx2_yuv *v, uint32_t format, uint32_t w, uint32_t h, uint32_t stride, const void *pixels);
/* Studio range; the colours of HD (BT.709) above 576 lines, else those of SD (BT.601), as players assume it */
void nx2_yuv_to_rgba(const struct nx2_yuv *v, uint32_t w, uint32_t h, uint8_t *out, size_t out_stride);
#endif
