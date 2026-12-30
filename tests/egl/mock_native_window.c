/* SPDX-License-Identifier: GPL-2.0-or-later
 * Triple-buffered mock ANativeWindow backed by mock /dev/nx2gfx buffers for EGL tests.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "mock_host_gfx.h"
#include "mock_native_window.h"

enum {
	SLOT_FREE = 0,
	SLOT_DEQUEUED = 1,
	SLOT_QUEUED = 2,
};

static void slot_free_buf(struct mock_win_slot *sl)
{
	if (sl->handle_storage.fd >= 0) {
		mock_buf_close_fd(sl->handle_storage.fd);
		sl->handle_storage.fd = -1;
	}
	sl->buf_id = 0;
	sl->w = 0;
	sl->h = 0;
}

static int slot_ensure_buf(struct mock_win_slot *sl, uint32_t w, uint32_t h, uint32_t fmt)
{
	if (sl->buf_id && sl->w == w && sl->h == h)
		return 0;
	slot_free_buf(sl);
	uint64_t id = 0;
	int fd = mock_buf_alloc(w, h, fmt, &id);
	if (fd < 0)
		return -ENOMEM;
	sl->handle_storage.hdr.version = (int)sizeof(struct nx2_native_handle);
	sl->handle_storage.hdr.numFds = 1;
	sl->handle_storage.hdr.numInts = 0;
	sl->handle_storage.fd = fd;
	memset(&sl->nbuf, 0, sizeof(sl->nbuf));
	sl->nbuf.common.magic = (int)NX2_BUF_MAGIC;
	sl->nbuf.common.version = (int)sizeof(struct nx2_native_buffer);
	sl->nbuf.width = (int)w;
	sl->nbuf.height = (int)h;
	sl->nbuf.stride = (int)w;
	sl->nbuf.format = (int)fmt;
	sl->nbuf.layerCount = 1;
	sl->nbuf.handle = &sl->handle_storage.hdr;
	sl->buf_id = id;
	sl->w = w;
	sl->h = h;
	return 0;
}

static void win_inc_ref(struct nx2_native_base *b)
{
	struct mock_native_window *mw = (struct mock_native_window *)b;
	mw->refs++;
}

static void win_dec_ref(struct nx2_native_base *b)
{
	struct mock_native_window *mw = (struct mock_native_window *)b;
	if (--mw->refs <= 0) {
		for (int i = 0; i < MOCK_WIN_SLOTS; i++)
			slot_free_buf(&mw->slots[i]);
		if (mw->inject_acquire_fd >= 0)
			close(mw->inject_acquire_fd);
		free(mw);
	}
}

static int win_set_swap_interval(struct nx2_native_window *w, int interval)
{
	struct mock_native_window *mw = (struct mock_native_window *)w;
	mw->swap_interval = interval;
	return 0;
}

static int win_query(const struct nx2_native_window *w, int what, int *value)
{
	const struct mock_native_window *mw = (const struct mock_native_window *)w;
	if (!value)
		return -EINVAL;
	switch (what) {
	case NX2_WIN_Q_WIDTH:
	case NX2_WIN_Q_DEFAULT_WIDTH:
		*value = (int)mw->width;
		return 0;
	case NX2_WIN_Q_HEIGHT:
	case NX2_WIN_Q_DEFAULT_HEIGHT:
		*value = (int)mw->height;
		return 0;
	case NX2_WIN_Q_FORMAT:
		*value = (int)mw->format;
		return 0;
	case NX2_WIN_Q_MIN_UNDEQUEUED:
		*value = 1;
		return 0;
	case NX2_WIN_Q_IS_VALID:
		*value = 1;
		return 0;
	default:
		return -EINVAL;
	}
}

static int win_perform(struct nx2_native_window *w, int op, ...)
{
	struct mock_native_window *mw = (struct mock_native_window *)w;
	va_list ap;
	va_start(ap, op);
	int rc = 0;
	switch (op) {
	case NX2_WIN_OP_SET_USAGE:
		mw->usage = (uint64_t)(unsigned int)va_arg(ap, int);
		break;
	case NX2_WIN_OP_SET_USAGE64:
		mw->usage = va_arg(ap, uint64_t);
		break;
	case NX2_WIN_OP_SET_BUFFERS_FORMAT: {
		int fmt = va_arg(ap, int);
		if (fmt > 0)
			mw->format = (uint32_t)fmt;
		break;
	}
	case NX2_WIN_OP_SET_BUFFERS_DIMENSIONS: {
		int nw = va_arg(ap, int);
		int nh = va_arg(ap, int);
		if (nw > 0 && nh > 0) {
			mw->width = (uint32_t)nw;
			mw->height = (uint32_t)nh;
		}
		break;
	}
	default:
		rc = -ENOENT;
		break;
	}
	va_end(ap);
	return rc;
}

static int win_dequeue(struct nx2_native_window *w, struct nx2_native_buffer **out_buf, int *out_fence)
{
	struct mock_native_window *mw = (struct mock_native_window *)w;
	if (!out_buf || !out_fence)
		return -EINVAL;
	int pick = -1;
	for (int n = 0; n < MOCK_WIN_SLOTS; n++) {
		int idx = (mw->next_dequeue + n) % MOCK_WIN_SLOTS;
		if (mw->slots[idx].state == SLOT_FREE) {
			pick = idx;
			break;
		}
	}
	if (pick < 0)
		return -EBUSY;
	int rc = slot_ensure_buf(&mw->slots[pick], mw->width, mw->height, mw->format);
	if (rc != 0)
		return rc;
	mw->slots[pick].state = SLOT_DEQUEUED;
	mw->next_dequeue = (pick + 1) % MOCK_WIN_SLOTS;
	mw->dequeue_count++;
	*out_buf = &mw->slots[pick].nbuf;
	*out_fence = mw->inject_acquire_fd;
	mw->inject_acquire_fd = -1;
	return 0;
}

static int win_queue(struct nx2_native_window *w, struct nx2_native_buffer *buf, int fence_fd)
{
	struct mock_native_window *mw = (struct mock_native_window *)w;
	if (fence_fd >= 0)
		close(fence_fd);
	int found = -1;
	for (int i = 0; i < MOCK_WIN_SLOTS; i++) {
		if (&mw->slots[i].nbuf == buf && mw->slots[i].state == SLOT_DEQUEUED) {
			found = i;
			break;
		}
	}
	if (found < 0)
		return -EINVAL;
	/* Compositor releases the previously displayed slot when the new frame is queued. */
	if (mw->last_queued_slot >= 0 && mw->last_queued_slot != found &&
	    mw->slots[mw->last_queued_slot].state == SLOT_QUEUED) {
		mw->slots[mw->last_queued_slot].state = SLOT_FREE;
	}
	mw->slots[found].state = SLOT_QUEUED;
	mw->last_queued_slot = found;
	mw->queue_count++;
	return 0;
}

static int win_cancel(struct nx2_native_window *w, struct nx2_native_buffer *buf, int fence_fd)
{
	struct mock_native_window *mw = (struct mock_native_window *)w;
	if (fence_fd >= 0)
		close(fence_fd);
	for (int i = 0; i < MOCK_WIN_SLOTS; i++) {
		if (&mw->slots[i].nbuf == buf && mw->slots[i].state == SLOT_DEQUEUED) {
			mw->slots[i].state = SLOT_FREE;
			mw->cancel_count++;
			return 0;
		}
	}
	return -EINVAL;
}

struct mock_native_window *mock_win_create(uint32_t w, uint32_t h)
{
	struct mock_native_window *mw = calloc(1, sizeof(*mw));
	if (!mw)
		return NULL;
	mw->base.common.magic = (int)NX2_WIN_MAGIC;
	mw->base.common.version = (int)sizeof(struct nx2_native_window);
	mw->base.common.incRef = win_inc_ref;
	mw->base.common.decRef = win_dec_ref;
	mw->base.minSwapInterval = 0;
	mw->base.maxSwapInterval = 1;
	mw->base.xdpi = 236.0f;
	mw->base.ydpi = 236.0f;
	mw->base.setSwapInterval = win_set_swap_interval;
	mw->base.query = win_query;
	mw->base.perform = win_perform;
	mw->base.dequeueBuffer = win_dequeue;
	mw->base.queueBuffer = win_queue;
	mw->base.cancelBuffer = win_cancel;
	mw->refs = 1;
	mw->width = w;
	mw->height = h;
	mw->format = NX2P_FMT_RGBA_8888;
	mw->swap_interval = 1;
	mw->last_queued_slot = -1;
	mw->inject_acquire_fd = -1;
	for (int i = 0; i < MOCK_WIN_SLOTS; i++)
		mw->slots[i].handle_storage.fd = -1;
	return mw;
}

void mock_win_resize(struct mock_native_window *mw, uint32_t w, uint32_t h)
{
	mw->width = w;
	mw->height = h;
}

void mock_win_inject_acquire_fence(struct mock_native_window *mw, int fd)
{
	if (mw->inject_acquire_fd >= 0)
		close(mw->inject_acquire_fd);
	mw->inject_acquire_fd = fd;
}

uint64_t mock_win_last_queued_id(const struct mock_native_window *mw, uint32_t *out_w, uint32_t *out_h)
{
	if (mw->last_queued_slot < 0)
		return 0;
	const struct mock_win_slot *sl = &mw->slots[mw->last_queued_slot];
	if (out_w) *out_w = sl->w;
	if (out_h) *out_h = sl->h;
	return sl->buf_id;
}

void mock_win_release(struct mock_native_window *mw)
{
	if (mw)
		win_dec_ref(&mw->base.common);
}
