/* SPDX-License-Identifier: GPL-2.0-or-later
 * Triple-buffered mock ANativeWindow backed by mock /dev/nx2gfx buffers for EGL tests.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_MOCK_NATIVE_WINDOW_H
#define NX2_MOCK_NATIVE_WINDOW_H

#include <stdint.h>
#include "../../guest/egl/nx2_win_abi.h"

#define MOCK_WIN_SLOTS 3

struct mock_win_slot {
	struct nx2_native_buffer nbuf;
	struct {
		struct nx2_native_handle hdr;
		int fd;
	} handle_storage;
	uint64_t buf_id;
	int state; /* 0=FREE, 1=DEQUEUED, 2=QUEUED */
	uint32_t w, h;
};

struct mock_native_window {
	struct nx2_native_window base;
	int refs;
	uint32_t width;
	uint32_t height;
	uint32_t format;
	uint64_t usage;
	int swap_interval;
	struct mock_win_slot slots[MOCK_WIN_SLOTS];
	int next_dequeue;
	int last_queued_slot;
	int dequeue_count;
	int queue_count;
	int cancel_count;
	int inject_acquire_fd; /* optional fence fd handed out on next dequeueBuffer */
};

struct mock_native_window *mock_win_create(uint32_t w, uint32_t h);
void mock_win_resize(struct mock_native_window *mw, uint32_t w, uint32_t h);
void mock_win_inject_acquire_fence(struct mock_native_window *mw, int fd);
uint64_t mock_win_last_queued_id(const struct mock_native_window *mw, uint32_t *out_w, uint32_t *out_h);
void mock_win_release(struct mock_native_window *mw);

#endif
