/* SPDX-License-Identifier: GPL-2.0-or-later
 * The first picture that comes out of our kernel: five seconds of a pattern,
 * written by a guest program into buffers of /dev/nx2gfx.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * What has to be seen: red top left, green top right, blue bottom left,
 * yellow bottom right, a white bar that moves evenly from left to right.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../../common/nx2p_gfx.h"

enum { BUFFERS = 3, FRAMES = 300 };

static uint64_t now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static int less(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return (x > y) - (x < y);
}

static int fail(const char *what)
{
	printf("%s: %s\n", what, strerror(errno));
	return 1;
}

static void draw(uint32_t *p, unsigned w, unsigned h, unsigned stride, unsigned frame)
{
	static const uint32_t corner[4] = { 0xff2030e0, 0xff40c040, 0xffe06020, 0xff20d0f0 };   /* A B G R */
	const unsigned bar = frame * (w - 40) / FRAMES;
	for (unsigned y = 0; y < h; y++) {
		uint32_t *row = p + (size_t)y * stride;
		const int edge = y < h / 4 ? 0 : y >= h - h / 4 ? 2 : -1;
		for (unsigned x = 0; x < w; x++) {
			unsigned g = 24 + 40 * y / h;
			row[x] = 0xff000000u | (g + 24) << 16 | g << 8 | 16;
		}
		for (unsigned x = 0; edge >= 0 && x < w / 5; x++) {
			row[x] = corner[edge];
			row[w - 1 - x] = corner[edge + 1];
		}
		for (unsigned x = bar; x < bar + 40; x++)
			row[x] = 0xffffffffu;
	}
}

int main(void)
{
	static uint64_t gap[FRAMES], paint[FRAMES];
	struct nx2p_gfx_display d;
	struct nx2p_gfx_buffer b[BUFFERS];
	setvbuf(stdout, NULL, _IOLBF, 0);
	int dev = open(NX2P_GFX_DEVICE, O_RDWR | O_CLOEXEC);
	if (dev < 0)
		return fail(NX2P_GFX_DEVICE);
	if (ioctl(dev, NX2P_GFX_DISPLAY, &d))
		return fail("DISPLAY");
	printf("display %ux%u, %u mHz, %u dpi, dock %u\n", d.width, d.height, d.refresh_mhz, d.dpi, d.docked);
	for (int i = 0; i < BUFFERS; i++) {
		memset(&b[i], 0, sizeof(b[i]));
		b[i].width = d.width;
		b[i].height = d.height;
		b[i].layers = 1;
		b[i].format = NX2P_FMT_RGBA_8888;
		b[i].usage = 0x33 | 1 << 11;   /* CPU reads and writes often, composer overlay */
		snprintf(b[i].name, sizeof(b[i].name), "picture %d", i);
		if (ioctl(dev, NX2P_GFX_ALLOC, &b[i]))
			return fail("ALLOC");
	}
	uint64_t last = 0, first = now();
	int release[BUFFERS] = { -1, -1, -1 };
	for (unsigned f = 0; f < FRAMES; f++) {
		struct nx2p_gfx_buffer *c = &b[f % BUFFERS];
		struct nx2p_gfx_access a = { .begin = 1, .mode = NX2P_ACCESS_WRITE, .acquire_fence = release[f % BUFFERS], .release_fence = -1 };
		uint64_t t = now();
		if (ioctl(c->fd, NX2P_BUF_ACCESS, &a))
			return fail("ACCESS begin");
		if (release[f % BUFFERS] >= 0)
			close(release[f % BUFFERS]);
		release[f % BUFFERS] = -1;
		draw((uint32_t *)(uintptr_t)a.address, c->width, c->height, c->stride, f);
		a.begin = 0;
		a.acquire_fence = -1;
		if (ioctl(c->fd, NX2P_BUF_ACCESS, &a))
			return fail("ACCESS end");
		if (a.release_fence >= 0)
			close(a.release_fence);
		paint[f] = now() - t;
		struct nx2p_gfx_present p = { .buffer = c->fd, .acquire_fence = -1 };
		if (ioctl(dev, NX2P_GFX_PRESENT, &p))
			return fail("PRESENT");
		if (p.present_fence >= 0)
			close(p.present_fence);
		if (p.release_fence >= 0)   /* the buffer before this one is free after it */
			release[(f + BUFFERS - 1) % BUFFERS] = p.release_fence;
		t = now();
		gap[f] = last ? t - last : 0;
		last = t;
	}
	uint64_t all = now() - first;
	for (int i = 0; i < BUFFERS; i++) {
		if (release[i] >= 0)
			close(release[i]);
		close(b[i].fd);
	}
	close(dev);
	int late = 0;
	for (int i = 1; i < FRAMES; i++)
		late += gap[i] > 20000000;
	qsort(gap + 1, FRAMES - 1, sizeof(gap[0]), less);
	qsort(paint, FRAMES, sizeof(paint[0]), less);
	printf("VALUE s1.picture_gap_ns_p50 %llu ns\nVALUE s1.picture_gap_ns_p99 %llu ns\nVALUE s1.picture_late %d\n", (unsigned long long)gap[FRAMES / 2],
	       (unsigned long long)gap[FRAMES * 99 / 100], late);
	printf("VALUE s1.picture_paint_ns_p50 %llu ns\nVALUE s1.picture_mfps %llu\n", (unsigned long long)paint[FRAMES / 2],
	       (unsigned long long)(FRAMES * 1000000000000ull / all));
	return 0;
}
