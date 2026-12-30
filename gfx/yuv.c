/* SPDX-License-Identifier: GPL-2.0-or-later
 * The pictures of a video to RGBA (yuv.h). With seven bits behind the point
 * everything fits into 16: luma up to 219 * 149, chroma up to 112 * 270. What
 * lies outside of the studio range is cut before. 1280x720: about 2 ms on the
 * console, on one core.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "yuv.h"

#include "gfx.h"
#include "../host/include/nx2p_gfx_host.h"
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

enum { LUMA = 149 };
struct matrix { int16_t cr_r, cb_g, cr_g, cb_b; };
static const struct matrix sd = { 204, 50, 104, 258 }, hd = { 230, 27, 68, 270 };

int nx2_yuv_layout(struct nx2_yuv *v, uint32_t format, uint32_t w, uint32_t h, uint32_t stride, const void *pixels)
{
	const uint8_t *p = pixels;
	const size_t luma = (size_t)stride * h;
	if (format == NX2P_FMT_YV12) {
		const size_t cs = (stride / 2U + 15U) & ~15U;
		*v = (struct nx2_yuv){ p, p + luma + cs * (h / 2U), p + luma, stride, cs, 1 };
		return 0;
	}
	if (format == NX2P_FMT_YCBCR_420_888) {
		*v = (struct nx2_yuv){ p, p + luma, p + luma + 1, stride, ((w + 1U) / 2U * 2U + 15U) & ~15U, 2 };
		return 0;
	}
	return -1;
}

static int limit(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static uint8_t bright(int v) { return (uint8_t)limit((v + 64) >> 7, 0, 255); }

static void some(const struct matrix *m, const uint8_t *y, const uint8_t *cb, const uint8_t *cr, int step, uint32_t from,
		 uint32_t w, uint8_t *out)
{
	for (uint32_t x = from; x < w; x++) {
		const int l = limit(y[x] - 16, 0, 219) * LUMA;
		const int b = limit(cb[x / 2 * (uint32_t)step] - 128, -112, 112), r = limit(cr[x / 2 * (uint32_t)step] - 128, -112, 112);
		out[4 * x] = bright(l + m->cr_r * r);
		out[4 * x + 1] = bright(l - m->cb_g * b - m->cr_g * r);
		out[4 * x + 2] = bright(l + m->cb_b * b);
		out[4 * x + 3] = 255;
	}
}

#if defined(__aarch64__)
static uint8x8x3_t eight(int16x8_t luma, int16x8_t r, int16x8_t g, int16x8_t b)
{
	return (uint8x8x3_t){ { vqrshrun_n_s16(vqaddq_s16(luma, r), 7), vqrshrun_n_s16(vqsubq_s16(luma, g), 7),
				vqrshrun_n_s16(vqaddq_s16(luma, b), 7) } };
}

/* sixteen at a time; how many were done */
static uint32_t row(const struct matrix *m, const uint8_t *y, const uint8_t *cb, const uint8_t *cr, int step, uint32_t w, uint8_t *out)
{
	const int16x8_t low = vdupq_n_s16(-112), high = vdupq_n_s16(112), half = vdupq_n_s16(128);
	uint32_t x = 0;
	/* beside each other the last Cr is read together with the byte behind it: not at the end of the line */
	for (; x + 16 + (step == 2 ? 2 : 0) <= w; x += 16) {
		uint8x8_t u, v;
		if (step == 2) {
			const uint8x8x2_t uv = vld2_u8(cb + x);
			u = uv.val[0];
			v = uv.val[1];
		} else {
			u = vld1_u8(cb + x / 2);
			v = vld1_u8(cr + x / 2);
		}
		const int16x8_t b = vmaxq_s16(low, vminq_s16(high, vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(u)), half)));
		const int16x8_t r = vmaxq_s16(low, vminq_s16(high, vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(v)), half)));
		const int16x8_t rr = vmulq_n_s16(r, m->cr_r), bb = vmulq_n_s16(b, m->cb_b);
		const int16x8_t gg = vmlaq_n_s16(vmulq_n_s16(b, m->cb_g), r, m->cr_g);
		const uint8x16_t l = vminq_u8(vqsubq_u8(vld1q_u8(y + x), vdupq_n_u8(16)), vdupq_n_u8(219));
		const int16x8_t l0 = vmulq_n_s16(vreinterpretq_s16_u16(vmovl_u8(vget_low_u8(l))), LUMA);
		const int16x8_t l1 = vmulq_n_s16(vreinterpretq_s16_u16(vmovl_high_u8(l)), LUMA);
		const uint8x8x3_t p = eight(l0, vzip1q_s16(rr, rr), vzip1q_s16(gg, gg), vzip1q_s16(bb, bb));
		const uint8x8x3_t q = eight(l1, vzip2q_s16(rr, rr), vzip2q_s16(gg, gg), vzip2q_s16(bb, bb));
		vst4q_u8(out + 4 * (size_t)x, ((uint8x16x4_t){ { vcombine_u8(p.val[0], q.val[0]), vcombine_u8(p.val[1], q.val[1]),
								  vcombine_u8(p.val[2], q.val[2]), vdupq_n_u8(255) } }));
	}
	return x;
}
#endif

void nx2_yuv_to_rgba(const struct nx2_yuv *v, uint32_t w, uint32_t h, uint8_t *out, size_t out_stride)
{
	const struct matrix *m = h > 576 ? &hd : &sd;
	for (uint32_t line = 0; line < h; line++) {
		const uint8_t *y = v->y + line * v->y_stride, *cb = v->cb + line / 2 * v->c_stride, *cr = v->cr + line / 2 * v->c_stride;
		uint32_t done = 0;
#if defined(__aarch64__)
		done = row(m, y, cb, cr, v->step, w, out + line * out_stride);
#endif
		some(m, y, cb, cr, v->step, done, w, out + line * out_stride);
	}
}
