/* SPDX-License-Identifier: GPL-2.0-or-later
 * The start animation (animation.h). tools/disk/animation.py makes the
 * file: a head, for each picture its place on the screen, then the pictures,
 * each of them packed. A beginning, a part that goes round until the start
 * page is loading, and an end with the finished sign, which stays until the
 * start page is there.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "animation.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "buffers.h"
#include "nx2host.h"
#include "nx2p_log.h"
#include "pack.h"
#include "stage.h"

#define PH(x) NX2P_STAGE "." x
enum { W = NX2P_SCR_DEFAULT_W, H = NX2P_SCR_DEFAULT_H, BUFFERS = 3, MOST = 2000,
       DARK = 14 /* pictures until it is gone */ };
#define PERIOD_NS 16666667ULL
#ifdef NX2_SIM
#define PATIENCE_NS 150000000000ULL    /* a PC that plays a console takes its time */
#else
#define PATIENCE_NS 60000000000ULL
#endif

struct head {
	char magic[8];
	uint32_t pictures, first, end;   /* first to end - 1 go round */
	uint32_t stays;                  /* this one stays when all are through */
	uint32_t largest, size;          /* bytes of the largest picture unpacked, and of the file */
};
struct picture { uint16_t x, y, w, h; uint32_t at, packed; };

static nx2h_thread_t thread;
static int runs;
static _Atomic int go, last, leave, on;    /* start playing; go on to the end; get dark and end; it is on the screen */
static _Atomic int over;                   /* the curtain is open, and the thread is about to end */
static uint64_t drawn_since;

static const struct head *load(void)
{
	char path[512];
	struct stat sb;
	stage_disk_path(path, sizeof(path), "start.ani");
	const int fd = open(path, O_RDONLY);
	if (fd < 0)
		return NULL;
	const char *why = "it cannot be read";
	const size_t size = !fstat(fd, &sb) && sb.st_size > (off_t)sizeof(struct head) && sb.st_size < 64 << 20 ? (size_t)sb.st_size : 0;
	char *file = size ? malloc(size) : NULL;
	size_t have = 0;
	for (ssize_t r; file && have < size && (r = read(fd, file + have, size - have)) > 0;)
		have += (size_t)r;
	close(fd);
	const struct head *h = (const struct head *)file;
	if (have && have == size) {
		const uint64_t table = sizeof(*h) + (uint64_t)h->pictures * sizeof(struct picture);
		why = "it is damaged";
		if (!memcmp(h->magic, "NX2ANIM1", 8) && h->size == size && h->pictures && h->pictures <= MOST && table <= size &&
		    h->first < h->end && h->end < h->pictures && h->stays >= h->end && h->stays < h->pictures && h->largest <= W * H * 4)
			why = NULL;
		const struct picture *p = (const struct picture *)(h + 1);
		for (unsigned i = 0; !why && i < h->pictures; i++)
			if (!p[i].w || !p[i].h || p[i].x + p[i].w > W || p[i].y + p[i].h > H || (uint32_t)p[i].w * p[i].h * 4 > h->largest ||
			    p[i].at < table || p[i].at > size || p[i].packed > size - p[i].at)
				why = "it is damaged";
	}
	if (!why)
		return h;
	nx2p_log(NX2P_GPU, NX2P_K, PH("ANIMATION"), "ERROR", "%s is not used: %s", path, why);
	free(file);
	return NULL;
}

struct canvas {
	uint64_t id;
	uint32_t row;
	struct picture had;    /* what is on it: the rest is black */
};

/* light: 0 to DARK */
static int draw(struct canvas *c, const struct picture *p, const uint32_t *px, unsigned light)
{
	uint64_t at = 0;
	int rc = nx2h_buf_access(c->id, 1, NX2P_ACCESS_WRITE, &at);
	if (rc || !at)
		return rc ? rc : -1;
	uint32_t *to = (uint32_t *)(uintptr_t)at;
	for (unsigned y = 0; y < c->had.h; y++)
		for (unsigned x = 0; x < c->had.w; x++)
			to[(c->had.y + y) * c->row + c->had.x + x] = 0xff000000U;
	for (unsigned y = 0; y < p->h; y++) {
		uint32_t *line = to + (p->y + y) * c->row + p->x;
		if (light == DARK) {
			memcpy(line, px + (size_t)y * p->w, p->w * 4UL);
			continue;
		}
		for (unsigned x = 0; x < p->w; x++) {
			const uint32_t v = px[(size_t)y * p->w + x];
			line[x] = 0xff000000U | ((v & 0xff00ffU) * light / DARK & 0xff00ffU) | ((v >> 8 & 0xffU) * light / DARK) << 8;
		}
	}
	c->had = *p;
	return nx2h_buf_access(c->id, 0, NX2P_ACCESS_WRITE, &at);
}

static void play(void *arg)
{
	struct canvas c[BUFFERS] = { 0 };
	const struct head *h = load();
	const struct picture *p = (const struct picture *)(h + 1);
	uint32_t *px = h ? malloc(h->largest) : NULL;
	int rc = px ? 0 : -1;
	(void)arg;
	nx2h_thread_turn(nx2h_thread_self(), 1);
	for (int i = 0; i < BUFFERS && !rc; i++) {
		struct nx2p_gfx_buffer b = { .width = W, .height = H, .layers = 1, .format = NX2P_FMT_RGBA_8888, .usage = 0x33 /* CPU often */ };
		nx2p_snprintf(b.name, sizeof(b.name), "animation %d", i);
		rc = nx2h_buf_alloc(&b);
		if (!rc)
			c[i] = (struct canvas){ .id = b.id, .row = b.stride, .had = { .w = W, .h = H } };
	}
	while (!rc && !go && !leave)
		nx2h_sleep_ns(5000000);
	unsigned n = 0, light = DARK, shown = 0, lost = 0;
	uint64_t next = nx2h_monotonic_ns();
	const uint64_t t0 = next;
	for (; !rc && light && !(leave && !on); shown++) {
		const struct picture *now = p + n;
		light -= leave != 0;
		if (nx2_lz4((const unsigned char *)h + now->at, now->packed, (unsigned char *)px, h->largest) != (long)now->w * now->h * 4)
			rc = -2;
		struct canvas *to = &c[shown % BUFFERS];
		rc = rc ? rc : draw(to, now, px, light);
		rc = rc ? rc : nx2_buffers_show_own(to->id, next);   /* waits while two are on their way */
		on = 1;
		/* The picture that belongs to the time: whoever is late leaves some out, and it goes at its pace. */
		const uint64_t t = nx2h_monotonic_ns();
		unsigned steps = 0;
		do {
			next += PERIOD_NS;
			steps++;
			if (n < h->stays)
				n++;
			if (n == h->end && !last)
				n = h->first;
		} while (next + PERIOD_NS < t);
		lost += steps - 1;
		if (next > t + PERIOD_NS)
			nx2h_sleep_ns(next - t - PERIOD_NS);
	}
	if (rc != -1 || h)
		nx2p_log(NX2P_GPU, NX2P_K, PH("ANIMATION"), rc ? "ERROR" : "INFO", "%u pictures in %u ms, %u left out, status %d", shown,
			 (unsigned)((nx2h_monotonic_ns() - t0) / 1000000), lost, rc);
	for (int i = 0; i < BUFFERS; i++)
		if (c[i].id)
			nx2h_buf_free(c[i].id);
	free(px);
	free((void *)h);
	on = 0;
	nx2_buffers_curtain(0);
	over = 1;
}

int animation_open(void)
{
	char path[512];
	stage_disk_path(path, sizeof(path), "start.ani");
	if (access(path, R_OK))
		return -1;
	go = last = leave = on = over = 0;
	drawn_since = 0;
	nx2_buffers_curtain(1);
	if (nx2h_thread_create(&thread, play, NULL, NULL, 64 * 1024, -1)) {
		nx2p_log(NX2P_GPU, NX2P_K, PH("ANIMATION"), "ERROR", "no thread for it");
		nx2_buffers_curtain(0);
		return -1;
	}
	runs = 1;
	return 0;
}

void animation_line(const char *line)
{
	if (!runs)
		return;
	if (strstr(line, "Zygote: begin preload"))
		go = 1;
	else if (strstr(line, "Displayed nx2phone.wait/"))   /* the next one is the start page */
		last = 1;
	else if (strstr(line, "Displayed com.android.launcher3/"))
		leave = 1;
}

int animation_plays(void) { return on; }

void animation_poll(void)
{
	struct nx2_buffers_stats s;
	if (runs && over)
		animation_close();
	if (!runs)
		return;
	const uint64_t now = nx2h_monotonic_ns();
	if (!drawn_since) {
		nx2_buffers_stats(&s);
		drawn_since = s.presents_hidden ? now : 0;
	} else if (now - drawn_since > PATIENCE_NS && !leave) {
		nx2p_log(NX2P_GPU, NX2P_K, PH("ANIMATION"), "WARN", "the start page is not there, long after the first picture");
		leave = 1;
	}
}

void animation_close(void)
{
	leave = 1;
	if (runs)
		nx2h_thread_join(thread);
	runs = 0;
}
