/* SPDX-License-Identifier: GPL-2.0-or-later
 * Pure C helpers for M8 GPU measurements: percentiles, extensions, patterns.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "gpu_util.h"

#include <stdlib.h>
#include <string.h>

#include "nx2p_log.h"

static int cmp_u64(const void *a, const void *b)
{
	uint64_t va = *(const uint64_t *)a;
	uint64_t vb = *(const uint64_t *)b;
	return (va > vb) - (va < vb);
}

uint64_t gpu_percentile_u64(const uint64_t *vals, size_t n, unsigned pct)
{
	if (!vals || n == 0)
		return 0;
	if (pct > 100)
		pct = 100;
	uint64_t stack_buf[256];
	uint64_t *tmp = n <= (sizeof(stack_buf) / sizeof(stack_buf[0])) ? stack_buf : malloc(n * sizeof(*tmp));
	if (!tmp)
		return vals[0];
	memcpy(tmp, vals, n * sizeof(*tmp));
	qsort(tmp, n, sizeof(*tmp), cmp_u64);
	size_t idx = 0;
	if (pct > 0) {
		uint64_t rank = ((uint64_t)n * (uint64_t)pct + 99ULL) / 100ULL;
		if (rank > 0)
			idx = (size_t)(rank - 1ULL);
		if (idx >= n)
			idx = n - 1;
	}
	uint64_t res = tmp[idx];
	if (tmp != stack_buf)
		free(tmp);
	return res;
}

int gpu_has_ext(const char *ext_list, const char *name)
{
	if (!ext_list || !name || !name[0])
		return 0;
	size_t nlen = strlen(name);
	const char *p = ext_list;
	while (*p) {
		while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
			p++;
		if (!*p)
			break;
		const char *start = p;
		while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
			p++;
		size_t len = (size_t)(p - start);
		if (len == nlen && memcmp(start, name, nlen) == 0)
			return 1;
	}
	return 0;
}

size_t gpu_log_ext_list(const char *phase, const char *prefix, const char *ext_list)
{
	if (!ext_list || !ext_list[0])
		return 0;
	size_t count = 0;
	const char *p = ext_list;
	while (*p) {
		while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
			p++;
		if (!*p)
			break;
		const char *start = p;
		while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
			p++;
		size_t len = (size_t)(p - start);
		if (len > 0) {
			NX2P_INFO(NX2P_GPU, phase, "%s: %.*s", prefix, (int)len, start);
			count++;
			if ((count & 31u) == 0)
				nx2p_beat();
		}
	}
	return count;
}

void gpu_pattern_rgba(unsigned phase, unsigned quadrant, uint8_t out[4])
{
	/* Keep channels well away from 0 and 255 boundaries in distinct steps so
	 * rounding differences of +/-1 cannot alias adjacent quadrants or phases. */
	static const uint8_t base[4][3] = {
		{ 210,  40,  50 },
		{  40, 200,  60 },
		{  50,  70, 220 },
		{ 230, 190,  35 },
	};
	unsigned q = (quadrant + (phase % 4u)) & 3u;
	unsigned shift = (phase / 4u) % 6u;
	int delta = (int)(shift * 14u) - 35;
	for (int c = 0; c < 3; c++) {
		int v = (int)base[q][c] + delta;
		if (v < 16)
			v = 16;
		if (v > 240)
			v = 240;
		out[c] = (uint8_t)v;
	}
	out[3] = 255;
}

int gpu_pixel_matches(const uint8_t got[4], const uint8_t want[4], uint8_t tol)
{
	for (int c = 0; c < 4; c++) {
		int diff = (int)got[c] - (int)want[c];
		if (diff < 0)
			diff = -diff;
		if (diff > (int)tol)
			return 0;
	}
	return 1;
}

const char *gpu_egl_err_str(unsigned err)
{
	switch (err) {
	case 0x3000: return "EGL_SUCCESS";
	case 0x3001: return "EGL_NOT_INITIALIZED";
	case 0x3002: return "EGL_BAD_ACCESS";
	case 0x3003: return "EGL_BAD_ALLOC";
	case 0x3004: return "EGL_BAD_ATTRIBUTE";
	case 0x3005: return "EGL_BAD_CONFIG";
	case 0x3006: return "EGL_BAD_CONTEXT";
	case 0x3007: return "EGL_BAD_CURRENT_SURFACE";
	case 0x3008: return "EGL_BAD_DISPLAY";
	case 0x3009: return "EGL_BAD_MATCH";
	case 0x300A: return "EGL_BAD_NATIVE_PIXMAP";
	case 0x300B: return "EGL_BAD_NATIVE_WINDOW";
	case 0x300C: return "EGL_BAD_PARAMETER";
	case 0x300D: return "EGL_BAD_SURFACE";
	case 0x300E: return "EGL_CONTEXT_LOST";
	default: return "EGL_UNKNOWN";
	}
}

const char *gpu_gl_err_str(unsigned err)
{
	switch (err) {
	case 0x0000: return "GL_NO_ERROR";
	case 0x0500: return "GL_INVALID_ENUM";
	case 0x0501: return "GL_INVALID_VALUE";
	case 0x0502: return "GL_INVALID_OPERATION";
	case 0x0505: return "GL_OUT_OF_MEMORY";
	case 0x0506: return "GL_INVALID_FRAMEBUFFER_OPERATION";
	default: return "GL_UNKNOWN";
	}
}
