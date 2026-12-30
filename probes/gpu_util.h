/* SPDX-License-Identifier: GPL-2.0-or-later
 * Pure C helpers for M8 GPU measurements: percentiles, extensions, patterns.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_GPU_UTIL_H
#define NX2P_GPU_UTIL_H

#include <stddef.h>
#include <stdint.h>

/* Nearest-rank percentile over n samples in vals[] (does not modify vals).
 * pct in [0, 100]; returns 0 when n == 0 or vals == NULL. */
uint64_t gpu_percentile_u64(const uint64_t *vals, size_t n, unsigned pct);

/* Exact whitespace-delimited token lookup in an EGL/GL extension string. */
int gpu_has_ext(const char *ext_list, const char *name);

/* Logs every whitespace-delimited token in ext_list as its own INFO line on
 * NX2P_GPU and returns the number of extensions logged. */
size_t gpu_log_ext_list(const char *phase, const char *prefix, const char *ext_list);

/* Deterministic 4-quadrant RGBA8 color for a given round phase and quadrant
 * (0=bottom-left, 1=bottom-right, 2=top-left, 3=top-right). Each phase produces
 * distinct colors so stale buffer reads cannot pass verification. */
void gpu_pattern_rgba(unsigned phase, unsigned quadrant, uint8_t out[4]);

/* Returns 1 when every RGBA channel of got is within tol of want. */
int gpu_pixel_matches(const uint8_t got[4], const uint8_t want[4], uint8_t tol);

/* Human-readable names for common EGL and GLES error codes. */
const char *gpu_egl_err_str(unsigned err);
const char *gpu_gl_err_str(unsigned err);

#endif
