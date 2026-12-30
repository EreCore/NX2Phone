/* SPDX-License-Identifier: GPL-2.0-or-later
 * What is going on, as a picture (status.h).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "status.h"

#include <string.h>

#include "buffers.h"
#include "font.h"
#include "nx2host.h"
#include "nx2p_log.h"
#include "nx2p_plat.h"
#include "stage.h"

#define PH(x) NX2P_STAGE "." x

/* One text that scrolls from the first line to the last, as a Linux PC shows its start. */
enum { W = NX2P_SCR_DEFAULT_W, H = NX2P_SCR_DEFAULT_H, LEFT = 8, TOP = 8, PITCH = 17,
       LINES = 39, COLUMNS = (W - 2 * LEFT) / FONT_W, STAMP = 15 };
/* R in the lowest byte */
#define RGB(r, g, b) (0xff000000u | (uint32_t)(b) << 16 | (uint32_t)(g) << 8 | (uint32_t)(r))
#define BACK  RGB(0, 0, 0)
#define PLAIN RGB(204, 204, 204)
#define DIM   RGB(128, 128, 128)
#define GREEN RGB(85, 214, 85)
#define RED   RGB(255, 85, 85)

enum kind { INFO, START, OK, FAIL, BAD };   /* BAD: a program's own line about a mistake */
struct entry {
	enum kind kind;
	char body[COLUMNS + 1];
};
static struct entry lines[LINES], fatal;
static uint32_t seen;
static uint64_t began;

static uint64_t ids[2];
static uint32_t stride[2];
static int turn, news;
static unsigned count;

static void record(struct entry *dst, enum kind k, const char *before, const char *s, const char *after)
{
	char b[COLUMNS + 1];
	if (k == INFO || k == BAD) {
		const uint64_t us = (nx2h_monotonic_ns() - began) / 1000;
		nx2p_snprintf(b, sizeof(b), "[%5u.%06u] %s", (unsigned)(us / 1000000), (unsigned)(us % 1000000), s);
	} else {
		nx2p_snprintf(b, sizeof(b), "%s%s%s", before, s, after);
	}
	size_t n = 0;
	dst->kind = k;
	for (; b[n]; n++)
		dst->body[n] = b[n] >= FONT_FIRST && b[n] <= FONT_LAST ? b[n] : '?';
	dst->body[n] = 0;
	news = 1;
}

static void add(enum kind k, const char *before, const char *s, const char *after)
{
	record(&lines[count++ % LINES], k, before, s, after);
}

int status_open(const char *title)
{
	struct nx2p_step s;
	int rc = 0;
	nx2p_begin(&s, NX2P_GPU, PH("STATUS"), "two pictures of %dx%d", W, H);
	for (int i = 0; i < 2 && !rc; i++) {
		struct nx2p_gfx_buffer b = { .width = W, .height = H, .layers = 1, .format = NX2P_FMT_RGBA_8888, .usage = 0x33 /* CPU often */ };
		nx2p_snprintf(b.name, sizeof(b.name), "status %d", i);
		rc = nx2h_buf_alloc(&b);
		if (!rc) {
			stride[i] = b.stride;
			ids[i] = b.id;
		}
	}
	count = seen = 0;
	fatal.body[0] = 0;
	began = nx2h_monotonic_ns();
	turn = 0;
	news = 1;
	if (nx2p_end(&s, !rc, (uint64_t)(int64_t)rc, NULL)) {
		status_close();
		return -1;
	}
	add(INFO, "", title, "");
	return 0;
}

/* These messages come from the running services. Do not infer completion
 * from the clock. Unfiltered output still goes into the diagnostic log. */
static const struct {
	const char *marker, *label;
	enum kind kind;
} milestones[] = {
	{ "modules, on with init", "Load Kernel Modules", OK },
	{ "prng_seeder: main: Starting listen loop", "Random Seed", START },
	{ "lowmemorykiller: Using psi monitors", "Low Memory Monitor", OK },
	{ "vold: VoldNativeService::start() completed OK", "Volume Daemon", OK },
	{ "Keystore2 is starting.", "Keystore", START },
	{ "Joining thread pool now.", "Keystore", OK },
	{ "SurfaceFlinger is starting", "SurfaceFlinger Display Server", START },
	{ "SurfaceFlinger: OpenGL ES informations:", "OpenGL ES", OK },
	{ "SurfaceFlinger: Loaded AIDL composer3", "Hardware Composer", OK },
	{ "SurfaceFlinger: Display 0 is the pacesetter", "Built-in Display", OK },
	{ "Zygote: begin preload", "Zygote Java Runtime", START },
};
enum { EVENTS = sizeof(milestones) / sizeof(*milestones) };
_Static_assert(EVENTS <= 32, "milestone mask");

void status_line(const char *line)
{
	if (!ids[0])
		return;
	if (!strncmp(line, "START ok ", 9)) {
		add(OK, "Finished ", line + 9, ".");
		return;
	}
	for (unsigned i = 0; i < EVENTS; i++) {
		if (!(seen & (1u << i)) && strstr(line, milestones[i].marker)) {
			seen |= 1u << i;
			if (milestones[i].kind == START)
				add(START, "Starting ", milestones[i].label, "...");
			else
				add(OK, "Started ", milestones[i].label, ".");
			break;
		}
	}
	if (!strncmp(line, "START ", 6)) {
		add(strstr(line, "crashed") ? FAIL : START, "", line + 6, "");
		return;
	}
	enum kind k = INFO;
	if (line[0] && line[1] == ' ') {
		k = *line == 'E' || *line == 'F' ? BAD : INFO;
		if (*line == 'F' && !fatal.body[0])
			record(&fatal, BAD, "", line + 2, "");
		line += 2;
	}
	if (strstr(line, "type=1400 audit(") || strstr(line, "avc:  denied") || !*line)
		return;
	add(k, "", line, "");
}

/* On black: every point of a letter's field is written, so nothing has to be cleared before */
static void text(uint32_t *px, uint32_t row, int x, int y, uint32_t colour, const char *s)
{
	for (; *s && x + FONT_W <= W; s++, x += FONT_W) {
		const int known = *s >= FONT_FIRST && *s <= FONT_LAST;
		for (int v = 0; v < FONT_H; v++) {
			uint32_t *to = px + (size_t)(y + v) * row + x;
			const uint32_t bits = known ? font[*s - FONT_FIRST][v] : 0;
			for (int u = 0; u < FONT_W; u++)
				to[u] = BACK | (colour & -(bits >> (7 - u) & 1));
		}
	}
}

static void draw_entry(uint32_t *px, uint32_t row, int y, const struct entry *e)
{
	if (e->kind == INFO || e->kind == BAD) {   /* the time as the kernel writes it */
		char at[STAMP + 1];
		nx2p_snprintf(at, sizeof(at), "%s", e->body);
		text(px, row, LEFT, y, GREEN, at);
		if (strlen(e->body) > STAMP)
			text(px, row, LEFT + STAMP * FONT_W, y, e->kind == BAD ? RED : PLAIN, e->body + STAMP);
		return;
	}
	if (e->kind != START) {
		text(px, row, LEFT, y, PLAIN, "[      ]");
		text(px, row, LEFT + FONT_W, y, e->kind == OK ? GREEN : RED, e->kind == OK ? "  OK  " : "FAILED");
	}
	text(px, row, LEFT + 9 * FONT_W, y, PLAIN, e->body);
}

void status_show(void)
{
	uint64_t at = 0;
	if (!ids[turn] || !news)
		return;
	int rc = nx2h_buf_access(ids[turn], 1, NX2P_ACCESS_WRITE, &at);
	if (!rc && at) {
		uint32_t *px = (uint32_t *)(uintptr_t)at, row = stride[turn];
		for (uint32_t y = 0; y < H; y++)
			for (uint32_t x = 0; x < W; x++)
				px[(size_t)y * row + x] = BACK;
		const unsigned start = count > LINES ? count - LINES : 0;
		for (unsigned i = start; i < count; i++)
			draw_entry(px, row, TOP + (int)(i - start) * PITCH, &lines[i % LINES]);
		if (fatal.body[0])
			draw_entry(px, row, TOP + LINES * PITCH, &fatal);
		text(px, row, LEFT, H - FONT_H - 4, DIM, nx2p_stage.control ? "Hold Plus for 3 s: quit" : "Plus: quit");
		rc = nx2h_buf_access(ids[turn], 0, NX2P_ACCESS_WRITE, &at);
	}
	if (!rc)
		rc = nx2_buffers_show_own(ids[turn], 0);
	if (rc) {
		nx2p_log(NX2P_GPU, NX2P_N, PH("STATUS"), "ERROR", "the status cannot be shown: %d", rc);
		status_close();
		return;
	}
	turn ^= 1;
	news = 0;
}

void status_close(void)
{
	for (int i = 0; i < 2; i++) {
		if (ids[i])
			nx2h_buf_free(ids[i]);
		ids[i] = 0;
	}
}
