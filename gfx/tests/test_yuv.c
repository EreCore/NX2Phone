/* SPDX-License-Identifier: GPL-2.0-or-later
 * The conversion of a video's pictures against the formulas of BT.601 and
 * BT.709, in both layouts, with odd sizes and with room at the end of the
 * lines that nobody may read as a picture or write to.
 * Project maintainer: EreCore (Dean Schroeder) */
#include "../yuv.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../gfx.h"
#include "nx2p_gfx_host.h"

static double cut(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

/* the largest difference of a channel */
static int compare(uint32_t format, uint32_t w, uint32_t h, uint32_t stride)
{
	const size_t bytes = (size_t)stride * h * 2 + 4096, line = (size_t)w * 4 + 12;
	uint8_t *in = malloc(bytes), *out = malloc(line * h);
	struct nx2_yuv v;
	int worst = 0;
	for (size_t i = 0; i < bytes; i++)
		in[i] = (uint8_t)rand();
	memset(out, 0xa5, line * h);
	if (nx2_yuv_layout(&v, format, w, h, stride, in))
		return 999;
	nx2_yuv_to_rgba(&v, w, h, out, line);
	const double kr = h > 576 ? 0.2126 : 0.299, kb = h > 576 ? 0.0722 : 0.114, kg = 1 - kr - kb;
	for (uint32_t y = 0; y < h; y++) {
		for (uint32_t x = 0; x < w; x++) {
			const size_t c = y / 2 * v.c_stride + x / 2 * (size_t)v.step;
			const double l = cut(v.y[y * v.y_stride + x] - 16.0, 0, 219) / 219;
			const double b = cut(v.cb[c] - 128.0, -112, 112) / 224, r = cut(v.cr[c] - 128.0, -112, 112) / 224;
			const double want[3] = { l + 2 * (1 - kr) * r, l - 2 * (1 - kb) * kb / kg * b - 2 * (1 - kr) * kr / kg * r, l + 2 * (1 - kb) * b };
			const uint8_t *is = out + y * line + 4 * x;
			for (int k = 0; k < 3; k++) {
				const int d = abs((int)lround(cut(want[k] * 255, 0, 255)) - is[k]);
				worst = d > worst ? d : worst;
			}
			if (is[3] != 255)
				worst = 998;
		}
		for (size_t k = (size_t)w * 4; k < line; k++)
			if (out[y * line + k] != 0xa5)
				worst = 997;
	}
	free(in);
	free(out);
	return worst;
}

int main(void)
{
	static const struct { uint32_t w, h, stride; } sizes[] = { { 1280, 720, 1280 }, { 1920, 1080, 1920 }, { 640, 360, 640 }, { 854, 480, 864 },
								   { 18, 2, 32 }, { 2, 2, 16 }, { 426, 240, 432 }, { 1274, 718, 1280 } };
	int bad = 0;
	srand(7);
	for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
		const int p = compare(NX2P_FMT_YV12, sizes[i].w, sizes[i].h, sizes[i].stride);
		const int s = compare(NX2P_FMT_YCBCR_420_888, sizes[i].w, sizes[i].h, sizes[i].stride);
		printf("%ux%u: off by %d in planes, %d side by side\n", sizes[i].w, sizes[i].h, p, s);
		bad |= p > 2 || s > 2;
	}
	/* in one piece of memory that ends with the picture: nothing behind it is read */
	struct nx2_yuv v;
	uint8_t *exact = malloc(1280 * 720 * 3 / 2), *out = malloc(1280 * 720 * 4);
	memset(exact, 128, 1280 * 720 * 3 / 2);
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	for (int i = 0; i < 20; i++) {
		bad |= nx2_yuv_layout(&v, i & 1 ? NX2P_FMT_YV12 : NX2P_FMT_YCBCR_420_888, 1280, 720, 1280, exact);
		nx2_yuv_to_rgba(&v, 1280, 720, out, 1280 * 4);
	}
	clock_gettime(CLOCK_MONOTONIC, &b);
	printf("1280x720: %.1f ms each\n", ((b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6) / 20);
	bad |= !nx2_yuv_layout(&v, NX2P_FMT_RGBA_8888, 16, 16, 16, exact);
	free(exact);
	free(out);
	printf("%s\n", bad ? "FAILED" : "all good");
	return bad;
}
