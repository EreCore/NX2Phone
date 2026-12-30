/* SPDX-License-Identifier: GPL-2.0-or-later
 * The disks of the guest kernel: virtio-mmio block devices (virtio 1.x, one
 * split queue each) whose requests are served by a thread for each of them.
 *
 * Why not upstream's tools/lkl/lib/virtio_blk.c: it serves a request inside
 * the driver's queue notify, that is with LKL's only CPU held. For the time
 * of every card access - 1 to 70 ms, 1.5 GiB while KDE and Firefox load -
 * no other guest thread could do a system call: the whole desktop stood
 * still whenever a program started. It also offered one segment per request
 * (4 KiB pieces, as the page cache has no large folios without an MMU).
 *
 * Here the notify only notes the request (kernel side, LKL CPU held), the
 * thread talks to the card and reports completion with an interrupt. What
 * the block cache holds is copied at once.
 *
 * Both sides run on different cores and the guest kernel is a uniprocessor
 * build without hardware barriers, so nothing here depends on them:
 *  - the available ring is read on the kernel side only;
 *  - the used ring has one lock, and every completion of the thread raises
 *    the interrupt whether the driver asked for one or not;
 *  - the interrupt status always reads "queue"; "configuration" is added when
 *    the disk has become larger, until the driver acknowledges it.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>

#include <lkl.h>
#include <lkl_host.h>
#include <lkl/linux/virtio_blk.h>
#include <lkl/linux/virtio_config.h>
#include <lkl/linux/virtio_ids.h>
#include <lkl/linux/virtio_ring.h>

#include "nx2flight.h"
#include "nx2blk.h"
#include "nx2diag.h"
#include "nx2host.h"
#include "../rt/sync/sync.h"

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "virtio rings are little endian"
#endif

/* tools/lkl/lib/iomem.c */
struct lkl_iomem_ops {
	int (*read)(void *data, int offset, void *res, int size);
	int (*write)(void *data, int offset, void *value, int size);
};
void *register_iomem(void *data, int size, const struct lkl_iomem_ops *ops);
void unregister_iomem(void *base);

#define QNUM 256           /* descriptors */
#define SEGS 126           /* data segments of a request, plus header and status */
#define STACK (256 * 1024) /* the completion interrupt may run on it */
#define DISKS 2            /* vda is the system, vdb what the user has */

enum {
	R_MAGIC = 0x000, R_VERSION = 0x004, R_DEVICE_ID = 0x008, R_VENDOR_ID = 0x00c,
	R_DEV_FEATURES = 0x010, R_DEV_FEATURES_SEL = 0x014, R_DRV_FEATURES = 0x020, R_DRV_FEATURES_SEL = 0x024,
	R_QUEUE_SEL = 0x030, R_QUEUE_NUM_MAX = 0x034, R_QUEUE_NUM = 0x038, R_QUEUE_READY = 0x044,
	R_QUEUE_NOTIFY = 0x050, R_INT_STATUS = 0x060, R_INT_ACK = 0x064, R_STATUS = 0x070,
	R_DESC = 0x080, R_AVAIL = 0x090, R_USED = 0x0a0, R_CONFIG_GEN = 0x0fc, R_CONFIG = 0x100
};

static struct vblk {
	struct lkl_disk disk;
	struct lkl_virtio_blk_config config;
	uint64_t offered, accepted;
	uint32_t offered_sel, accepted_sel, queue_sel, status, num, ready;
	uint64_t ring[3];                   /* descriptor, driver (avail) and device (used) area */
	struct lkl_vring_desc *desc;
	struct lkl_vring_avail *avail;
	struct lkl_vring_used *used;
	uint16_t seen;                      /* next entry of the available ring */
	struct nx2_mutex used_lock;
	int irq;
	volatile uint32_t resized, generation;   /* a new size to tell; how many there were */
	void *base;
	/* requests for the thread: heads of descriptor chains */
	uint16_t fifo[QNUM];
	volatile uint32_t put, done;
	volatile int stop;
	nx2h_thread_t thread;
	int running;
	uint64_t served, at_once, bad;
} disks[DISKS];

/* One chain: header, data, status. 0 if it makes no sense. */
static int parse(const struct vblk *d, uint16_t head, struct lkl_virtio_blk_outhdr **hdr, struct iovec *v, uint8_t **status)
{
	struct iovec part[SEGS + 2];
	int n = 0;
	for (uint32_t i = head;;) {
		if (i >= d->num || n == SEGS + 2)
			return -1;
		const struct lkl_vring_desc *e = &d->desc[i];
		part[n].iov_base = (void *)(uintptr_t)e->addr;
		part[n++].iov_len = e->len;
		if (!(e->flags & LKL_VRING_DESC_F_NEXT))
			break;
		i = e->next;
	}
	if (n < 2 || part[0].iov_len != sizeof(**hdr) || part[n - 1].iov_len != 1)
		return -1;
	*hdr = part[0].iov_base;
	*status = part[n - 1].iov_base;
	memcpy(v, part + 1, (size_t)(n - 2) * sizeof(*v));
	return n - 2;
}

static void finish(struct vblk *d, uint16_t head, uint32_t written)
{
	nx2_mutex_lock(&d->used_lock);
	uint16_t idx = d->used->idx;
	d->used->ring[idx & (d->num - 1)] = (struct lkl_vring_used_elem){ .id = head, .len = written };
	__atomic_store_n(&d->used->idx, (uint16_t)(idx + 1), __ATOMIC_SEQ_CST);
	nx2_mutex_unlock(&d->used_lock);
	lkl_trigger_irq(d->irq);
}

static void serve(struct vblk *d, uint16_t head)
{
	struct lkl_virtio_blk_outhdr *h;
	struct iovec v[SEGS];
	uint8_t *status;
	uint32_t written = 1;
	int n = parse(d, head, &h, v, &status);
	if (n < 0) {
		/* no place to put a status: the driver's request times out */
		d->bad++;
		NX2_LOGE(BLK, 11040, "malformed request %u", head);
		finish(d, head, 0);
		return;
	}
	struct lkl_blk_req r = { .type = h->type, .prio = h->ioprio, .sector = h->sector, .buf = v, .count = n };
	int rc = d->disk.ops->request(d->disk, &r);
	if (h->type == LKL_DEV_BLK_TYPE_READ && rc == LKL_DEV_BLK_STATUS_OK)
		for (int i = 0; i < n; i++)
			written += (uint32_t)v[i].iov_len;
	*status = (uint8_t)rc;
	d->served++;
	finish(d, head, written);
}

static void run(void *arg)
{
	struct vblk *d = arg;
	const int which = (int)(d - disks);
	for (;;) {
		uint32_t put = __atomic_load_n(&d->put, __ATOMIC_ACQUIRE);
		if (d->done == put) {
			if (__atomic_load_n(&d->stop, __ATOMIC_ACQUIRE))
				return;
			nx2h_wait_on_address(&d->put, put, 1000000000LL);
			continue;
		}
		if (__builtin_expect(nx2flight_verbose, 0))
			nx2flight(NX2F_DISK, which, d->done);
		serve(d, d->fifo[d->done % QNUM]);
		if (__builtin_expect(nx2flight_verbose, 0))
			nx2flight(NX2F_DISKED, which, d->done);
		__atomic_store_n(&d->done, d->done + 1, __ATOMIC_RELEASE);
	}
}

/* Kernel side, LKL CPU held. What the block cache has is answered here;
 * everything else must not keep the kernel waiting. */
static void notify(struct vblk *d)
{
	int wake = 0;
	if (!d->ready)
		return;
	while (d->seen != __atomic_load_n(&d->avail->idx, __ATOMIC_ACQUIRE)) {
		uint16_t head = d->avail->ring[d->seen++ & (d->num - 1)];
		struct lkl_virtio_blk_outhdr *h;
		struct iovec v[SEGS];
		uint8_t *status;
		int n = parse(d, head, &h, v, &status);
		if (n > 0 && h->type == LKL_DEV_BLK_TYPE_READ && nx2_blk_read_cached(d->disk.handle, h->sector, v, n)) {
			uint32_t written = 1;
			for (int i = 0; i < n; i++)
				written += (uint32_t)v[i].iov_len;
			*status = LKL_DEV_BLK_STATUS_OK;
			d->at_once++;
			finish(d, head, written);
			continue;
		}
		if (!d->running) {   /* no thread: as upstream */
			serve(d, head);
			continue;
		}
		/* never full: a chain has two descriptors or more */
		d->fifo[d->put % QNUM] = head;
		__atomic_store_n(&d->put, d->put + 1, __ATOMIC_RELEASE);
		wake = 1;
	}
	/* the driver's kick_prepare compares with this: tell about the next one */
	*(volatile uint16_t *)&d->used->ring[d->num] = d->seen;
	if (wake)
		nx2h_wake_address(&d->put, 1);
}

static void drain(struct vblk *d)
{
	/* The thread only tries to take the LKL CPU, so it gets through while
	 * the caller holds it. */
	while (d->running && __atomic_load_n(&d->done, __ATOMIC_ACQUIRE) != d->put)
		nx2h_sleep_ns(200000);
}

static int reg_read(void *data, int off, void *res, int size)
{
	struct vblk *d = data;
	if (off >= R_CONFIG) {
		off -= R_CONFIG;
		if (size < 0 || off + size > (int)sizeof(d->config))
			return -LKL_EINVAL;
		memcpy(res, (char *)&d->config + off, (size_t)size);
		return 0;
	}
	if (size != 4)
		return -LKL_EINVAL;
	uint32_t v;
	switch (off) {
	case R_MAGIC: v = 0x74726976; break;
	case R_VERSION: v = 2; break;
	case R_DEVICE_ID: v = LKL_VIRTIO_ID_BLOCK; break;
	case R_VENDOR_ID: v = 0; break;
	case R_DEV_FEATURES: v = (uint32_t)(d->offered >> (d->offered_sel ? 32 : 0)); break;
	case R_QUEUE_NUM_MAX: v = d->queue_sel ? 0 : QNUM; break;
	case R_QUEUE_READY: v = d->queue_sel ? 0 : d->ready; break;
	case R_INT_STATUS:   /* VIRTIO_MMIO_INT_VRING, VIRTIO_MMIO_INT_CONFIG */
		v = 1 | (__atomic_load_n(&d->resized, __ATOMIC_ACQUIRE) ? 2 : 0);
		break;
	case R_STATUS: v = d->status; break;
	case R_CONFIG_GEN: v = __atomic_load_n(&d->generation, __ATOMIC_ACQUIRE); break;
	default: return -1;
	}
	memcpy(res, &v, 4);
	return 0;
}

static int reg_write(void *data, int off, void *res, int size)
{
	struct vblk *d = data;
	if (off >= R_CONFIG || size != 4)
		return -LKL_EINVAL;
	uint32_t v;
	memcpy(&v, res, 4);
	switch (off) {
	case R_DEV_FEATURES_SEL: d->offered_sel = v; break;
	case R_DRV_FEATURES_SEL: d->accepted_sel = v; break;
	case R_DRV_FEATURES:
		d->accepted = d->accepted_sel ? (d->accepted & 0xffffffffu) | (uint64_t)v << 32
					    : (d->accepted & ~0xffffffffULL) | v;
		break;
	case R_QUEUE_SEL: d->queue_sel = v; break;
	case R_QUEUE_NUM:
		if (!d->queue_sel && v && v <= QNUM && !(v & (v - 1)))
			d->num = v;
		break;
	case R_DESC: case R_AVAIL: case R_USED:
		d->ring[(off - R_DESC) / 16] = (d->ring[(off - R_DESC) / 16] & ~0xffffffffULL) | v;
		break;
	case R_DESC + 4: case R_AVAIL + 4: case R_USED + 4:
		d->ring[(off - R_DESC) / 16] = (d->ring[(off - R_DESC) / 16] & 0xffffffffu) | (uint64_t)v << 32;
		break;
	case R_QUEUE_READY:
		if (d->queue_sel)
			break;
		if (!v)
			drain(d);
		d->desc = (void *)(uintptr_t)d->ring[0];
		d->avail = (void *)(uintptr_t)d->ring[1];
		d->used = (void *)(uintptr_t)d->ring[2];
		d->seen = 0;
		d->ready = v && d->num && d->desc && d->avail && d->used;
		break;
	case R_QUEUE_NOTIFY:
		if (!v)
			notify(d);
		break;
	case R_INT_ACK:
		if (v & 2)
			__atomic_store_n(&d->resized, 0, __ATOMIC_RELEASE);
		break;
	case R_STATUS:
		if (!v) {   /* reset: no request may touch guest memory afterwards */
			drain(d);
			d->ready = 0;
			d->accepted = 0;
		} else if ((v & LKL_VIRTIO_CONFIG_S_FEATURES_OK) &&
			   ((d->accepted & ~d->offered) || !(d->accepted & 1ULL << LKL_VIRTIO_F_VERSION_1) ||
			    !(d->accepted & 1ULL << LKL_VIRTIO_RING_F_EVENT_IDX))) {
			v &= ~(uint32_t)LKL_VIRTIO_CONFIG_S_FEATURES_OK;
		}
		d->status = v;
		break;
	default:
		return -1;
	}
	return 0;
}

static const struct lkl_iomem_ops vblk_regs = { .read = reg_read, .write = reg_write };

int nx2_vblk_add(struct lkl_disk disk)
{
	unsigned long long bytes;
	struct vblk *d = disks;
	while (d < disks + DISKS && d->base)
		d++;
	if (d == disks + DISKS || lkl_is_running() || disk.ops->get_capacity(disk, &bytes))
		return -LKL_EINVAL;
	memset(d, 0, sizeof(*d));
	d->disk = disk;
	nx2_mutex_init(&d->used_lock, 0);
	d->offered = 1ULL << LKL_VIRTIO_F_VERSION_1 | 1ULL << LKL_VIRTIO_RING_F_EVENT_IDX |
		    1ULL << LKL_VIRTIO_BLK_F_FLUSH |   /* a volatile cache: the kernel sends flushes */
		    1ULL << LKL_VIRTIO_BLK_F_SEG_MAX |
		    (nx2_blk_readonly(disk.handle) ? 1ULL << LKL_VIRTIO_BLK_F_RO : 0);
	d->config.capacity = bytes / 512;
	d->config.seg_max = SEGS;
	d->irq = lkl_get_free_irq("virtio");
	if (d->irq < 0)
		return d->irq;
	const int size = R_CONFIG + (int)sizeof(d->config);
	d->base = register_iomem(d, size, &vblk_regs);
	if (!d->base) {
		lkl_put_irq(d->irq, "virtio");
		return -LKL_ENOMEM;
	}
	size_t len = strlen(lkl_virtio_devs);
	int n = snprintf(lkl_virtio_devs + len, sizeof(lkl_virtio_devs) - len, " virtio_mmio.device=%d@0x%llx:%d", size,
			 (unsigned long long)(uintptr_t)d->base, d->irq);
	if (n < 0 || (size_t)n >= sizeof(lkl_virtio_devs) - len) {
		lkl_virtio_devs[len] = 0;
		unregister_iomem(d->base);
		lkl_put_irq(d->irq, "virtio");
		d->base = NULL;
		return -LKL_ENOMEM;
	}
	const char *e = getenv("NX2_BLK_SYNC");   /* comparison: as before, in the kernel's context */
	if (!(e && *e == '1')) {
		d->running = !nx2h_thread_create(&d->thread, run, d, NULL, STACK, -1);
		if (!d->running)
			NX2_LOGW(BLK, 11041, "no thread for the disk: requests run in the kernel's context");
	}
	return (int)(d - disks);
}

/* The driver reads the size again in a work item of its own, some time after
 * this returns. Any host thread, while the kernel runs. */
void nx2_vblk_resized(const struct nx2_blk *b, uint64_t bytes)
{
	struct vblk *d = disks;
	while (d < disks + DISKS && !(d->base && d->disk.handle == b))
		d++;
	if (d == disks + DISKS)
		return;
	d->config.capacity = bytes / 512;
	__atomic_add_fetch(&d->generation, 1, __ATOMIC_SEQ_CST);
	__atomic_store_n(&d->resized, 1, __ATOMIC_SEQ_CST);
	lkl_trigger_irq(d->irq);
}

/* After the kernel has stopped, before the segments are closed. */
void nx2_vblk_stop(void)
{
	for (struct vblk *d = disks; d < disks + DISKS; d++) {
		if (!d->base)
			continue;
		if (d->running) {
			__atomic_store_n(&d->stop, 1, __ATOMIC_RELEASE);
			nx2h_wake_address(&d->put, 1);
			nx2h_thread_join(d->thread);
			d->running = 0;
		}
		NX2_LOGI(BLK, 11042, "requests of disk %d: %llu by the thread, %llu from the cache at once, %llu malformed", (int)(d - disks),
			 (unsigned long long)d->served, (unsigned long long)d->at_once, (unsigned long long)d->bad);
		unregister_iomem(d->base);
		d->base = NULL;
	}
}
