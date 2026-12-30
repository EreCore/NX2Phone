/* SPDX-License-Identifier: GPL-2.0-or-later
 * Binary-compatible C11 definitions for native windows, native buffers and handles.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_WIN_ABI_H
#define NX2_WIN_ABI_H

#include <stddef.h>
#include <stdint.h>

#define NX2_MAKE_MAGIC(a, b, c, d) \
	(((uint32_t)(unsigned char)(a) << 24) | ((uint32_t)(unsigned char)(b) << 16) | \
	 ((uint32_t)(unsigned char)(c) << 8)  |  (uint32_t)(unsigned char)(d))

#define NX2_WIN_MAGIC	NX2_MAKE_MAGIC('_', 'w', 'n', 'd')
#define NX2_BUF_MAGIC	NX2_MAKE_MAGIC('_', 'b', 'f', 'r')

/* Window query() selectors (system/window.h) */
enum {
	NX2_WIN_Q_WIDTH = 0,
	NX2_WIN_Q_HEIGHT = 1,
	NX2_WIN_Q_FORMAT = 2,
	NX2_WIN_Q_MIN_UNDEQUEUED = 3,
	NX2_WIN_Q_DEFAULT_WIDTH = 6,
	NX2_WIN_Q_DEFAULT_HEIGHT = 7,
	NX2_WIN_Q_TRANSFORM_HINT = 8,
	NX2_WIN_Q_BUFFER_AGE = 13,
	NX2_WIN_Q_IS_VALID = 17,
};

/* Window perform() operations (system/window.h) */
enum {
	NX2_WIN_OP_SET_USAGE = 0,
	NX2_WIN_OP_SET_BUFFER_COUNT = 4,
	NX2_WIN_OP_SET_BUFFERS_DIMENSIONS = 8,
	NX2_WIN_OP_SET_BUFFERS_FORMAT = 9,
	NX2_WIN_OP_SET_USAGE64 = 30,
};

/* Gralloc usage bits (hardware_buffer.h) */
#define NX2_USAGE_GPU_SAMPLED_IMAGE	(1ULL << 8)
#define NX2_USAGE_GPU_FRAMEBUFFER	(1ULL << 9)

/* Binary-exact layout of native_handle_t (cutils/native_handle.h) */
struct nx2_native_handle {
	int version;
	int numFds;
	int numInts;
	int data[];
};

/* Binary-exact layout of android_native_base_t (nativebase/nativebase.h) */
struct nx2_native_base {
	int magic;
	int version;
	void *reserved[4];
	void (*incRef)(struct nx2_native_base *base);
	void (*decRef)(struct nx2_native_base *base);
};

/* Binary-exact layout of ANativeWindowBuffer (nativebase/nativebase.h, LP64) */
struct nx2_native_buffer {
	struct nx2_native_base common;
	int width;
	int height;
	int stride;
	int format;
	int usage_deprecated;
	uintptr_t layerCount;
	void *reserved[1];
	const struct nx2_native_handle *handle;
	uint64_t usage;
	void *reserved_proc[8 - (sizeof(uint64_t) / sizeof(void *))];
};

/* Binary-exact layout of ANativeWindow (system/window.h, LP64) */
struct nx2_native_window {
	struct nx2_native_base common;
	uint32_t flags;
	int minSwapInterval;
	int maxSwapInterval;
	float xdpi;
	float ydpi;
	intptr_t oem[4];
	int (*setSwapInterval)(struct nx2_native_window *window, int interval);
	int (*dequeueBuffer_DEPRECATED)(struct nx2_native_window *window, struct nx2_native_buffer **buffer);
	int (*lockBuffer_DEPRECATED)(struct nx2_native_window *window, struct nx2_native_buffer *buffer);
	int (*queueBuffer_DEPRECATED)(struct nx2_native_window *window, struct nx2_native_buffer *buffer);
	int (*query)(const struct nx2_native_window *window, int what, int *value);
	int (*perform)(struct nx2_native_window *window, int operation, ...);
	int (*cancelBuffer_DEPRECATED)(struct nx2_native_window *window, struct nx2_native_buffer *buffer);
	int (*dequeueBuffer)(struct nx2_native_window *window, struct nx2_native_buffer **buffer, int *fenceFd);
	int (*queueBuffer)(struct nx2_native_window *window, struct nx2_native_buffer *buffer, int fenceFd);
	int (*cancelBuffer)(struct nx2_native_window *window, struct nx2_native_buffer *buffer, int fenceFd);
};

_Static_assert(sizeof(struct nx2_native_handle) == 12, "native_handle_t ABI mismatch");
_Static_assert(sizeof(struct nx2_native_base) == 56, "native_base ABI mismatch");
_Static_assert(offsetof(struct nx2_native_buffer, handle) == 96, "native_buffer.handle offset mismatch");
_Static_assert(sizeof(struct nx2_native_buffer) == 168, "native_buffer size mismatch");
_Static_assert(offsetof(struct nx2_native_window, setSwapInterval) == 112, "native_window.setSwapInterval offset");
_Static_assert(offsetof(struct nx2_native_window, query) == 144, "native_window.query offset");
_Static_assert(offsetof(struct nx2_native_window, dequeueBuffer) == 168, "native_window.dequeueBuffer offset");
_Static_assert(offsetof(struct nx2_native_window, queueBuffer) == 176, "native_window.queueBuffer offset");
_Static_assert(offsetof(struct nx2_native_window, cancelBuffer) == 184, "native_window.cancelBuffer offset");
_Static_assert(sizeof(struct nx2_native_window) == 192, "native_window size mismatch");

#endif
