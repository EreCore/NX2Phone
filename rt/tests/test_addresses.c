/* SPDX-License-Identifier: GPL-2.0-or-later
 * Do web views get their addresses, however the console has laid out the game? With the free ranges of three real starts,
 * and with what a web view in a game asked for (05_flight.bin of run 0069).
 * Project maintainer: EreCore (Dean Schroeder) */
#include "../mm/va.c"
#include <stdarg.h>
#include <stdio.h>
#include "../../host/ranges.h"

#define GB (1ULL << 30)
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

/* what va.c needs around it */
static struct nx2h_info host;
const struct nx2h_info *nx2h_info(void) { return &host; }
int nx2p_low_init(uint64_t min) { (void)min; return 0; }
void nx2_mutex_init(struct nx2_mutex *m, int r) { (void)m; (void)r; }
void nx2_mutex_lock(struct nx2_mutex *m) { (void)m; }
void nx2_mutex_unlock(struct nx2_mutex *m) { (void)m; }
void nx2diag_log(int level, int comp, int code, const char *fmt, ...) { (void)level; (void)comp; (void)code; (void)fmt; }

/* a web view: what it asks for in this order, and what it keeps of it */
static const struct { uint64_t kib, keeps; } wants[] = {
	{ 4195264, 4195264 }, { 16777216, 16777216 }, { 8388608, 8388608 }, { 33554432, 16777216 }, { 20971516, 16777216 }, { 5242876, 4194304 }, { 1048576, 1048576 },
};
enum { WANTS = sizeof(wants) / sizeof(wants[0]) };
struct view { uint64_t at[WANTS]; };

static int start(struct view *v)
{
	memset(v, 0, sizeof(*v));
	for (int i = 0; i < WANTS; i++) {
		const uint64_t len = wants[i].kib << 10, keeps = wants[i].keeps << 10;
		const uint64_t whole = len & (len - 1) ? 2 << 20 : len < NX2_VA_MOST_ALIGNED ? len : NX2_VA_MOST_ALIGNED;   /* reserve(), mm.c */
		uint64_t a = nx2_va_alloc(NX2_VA_IMAGE, len, whole, 0);
		if (!a && !(a = nx2_va_alloc(NX2_VA_IMAGE, len, 2 << 20, 0)))
			return -1;
		if (keeps < len)
			nx2_va_free(NX2_VA_IMAGE, a + keeps, len - keeps);
		v->at[i] = a;
	}
	return 0;
}
static void stop(struct view *v)
{
	for (int i = 0; i < WANTS; i++)
		if (v->at[i])
			nx2_va_free(NX2_VA_IMAGE, v->at[i], wants[i].keeps << 10);
}

struct layout { const char *run; struct nx2_range free[8], others[3]; };
static const struct layout real[] = {
	{ "0002", { { 0x92a2000, 0x1fbcc3000 }, { 0x1fbcc4000, 0x1e84800000 }, { 0x1e8492b000, 0x24271b3000 }, { 0x24271f3000, 0x271729a000 },
		    { 0x271729b000, 0x6a53cba000 }, { 0x6a691ec000, 0x6d5f800000 }, { 0x6f8f200000, 0x8000000000 } },
	  { { 0x3092e00000, 0x3092e00000 + 128 * GB }, { 0x6d5f800000, 0x6d5f800000 + 12 * GB }, { 0x6a36600000, 0x6a36600000 + 2 * GB } } },
	{ "0003", { { 0x92a2000, 0x2dc7800000 }, { 0x2df1248000, 0x4c32d72000 }, { 0x4c81b4c000, 0x5173600000 }, { 0x52f6a00000, 0x64a5e66000 },
		    { 0x64a5e67000, 0x69935e2000 }, { 0x69935e3000, 0x7ef994f000 }, { 0x7ef998f000, 0x8000000000 } },
	  { { 0x32aa800000, 0x32aa800000 + 64 * GB }, { 0x5173600000, 0x5173600000 + 12 * GB }, { 0x4c1f800000, 0x4c1f800000 + 2 * GB } } },
	{ "0005", { { 0x92a2000, 0xec600000 }, { 0x31c000000, 0x9a5cf0000 }, { 0x9a5df0000, 0x9ebebb000 }, { 0xa06fdf000, 0x297e9a5000 },
		    { 0x297e9a6000, 0x2d1ae27000 }, { 0x2d1ae28000, 0x7341c00000 }, { 0x7341d2b000, 0x77d2936000 }, { 0x77d2976000, 0x8000000000 } },
	  { { 0x4d21a00000, 0x4d21a00000 + 128 * GB }, { 0xec600000, 0xec600000 + 12 * GB }, { 0x998c00000, 0x998c00000 + 2 * GB } } },
};

/* What has been loaded so far lies at the beginning of the window for code, 11 to 18 GiB (code 3104). A game with Unity,
 * as some games are, keeps 20 times 512 MiB in it as well: that is why web views gave up in games. */
static void begin(uint64_t code_lo, uint64_t code_hi)
{
	nx2_va_init(0, 0, code_lo, code_hi);
	for (int i = 0; i < 300; i++)
		CHECK(nx2_va_alloc(NX2_VA_IMAGE, 60ULL << 20, 2 << 20, 0));
	for (int i = 0; i < 20; i++)
		CHECK(nx2_va_alloc(NX2_VA_IMAGE, 512ULL << 20, 2 << 20, 0));
}

static int count_views(void)
{
	static struct view v[16];
	int n = 0;
	while (n < 16 && !start(&v[n]))
		n++;
	return n;
}

int main(void)
{
	/* as it was in runs 0071 to 0074: one more piece of 64 GiB, and that at 31.5 GiB */
	host.huge_lo[0] = 0x7dedd7000;
	host.huge_hi[0] = 0x7dedd7000 + 64 * GB;
	begin(0x3abf06c000, 0x3abf06c000 + 64 * GB);
	const int before = count_views();
	printf("one piece found at random: %d web views\n", before);
	CHECK(before == 0);

	for (size_t l = 0; l < sizeof(real) / sizeof(real[0]); l++) {
		struct nx2_range gap[32], code, huge[NX2H_HUGE_MAX];
		struct nx2_range others[4] = { { 0, 4 * GB }, real[l].others[0], real[l].others[1], real[l].others[2] };
		uint64_t image = 64 * GB, all = 0, taken = 0;
		int n = 0;
		for (int i = 0; i < 8; i++)
			n += nx2_range_without(real[l].free[i].lo, real[l].free[i].hi, others, 4, gap + n, 32 - n);
		for (int i = 0; i < n; i++)
			all += gap[i].hi - gap[i].lo;
		const int k = nx2_ranges_divide(gap, n, &image, 16 * GB, 8 * GB, &code, huge, NX2H_HUGE_MAX);
		CHECK(image == 64 * GB && code.hi - code.lo == image && k > 2);
		memset(&host, 0, sizeof(host));
		for (int i = 0; i < k; i++) {
			CHECK(!i || huge[i].hi - huge[i].lo >= huge[i - 1].hi - huge[i - 1].lo);
			for (int j = 0; j < 4; j++)
				CHECK(huge[i].hi <= others[j].lo || huge[i].lo >= others[j].hi);
			for (int j = 0; j < i; j++)
				CHECK(huge[i].hi <= huge[j].lo || huge[i].lo >= huge[j].hi);
			CHECK(huge[i].hi <= code.lo || huge[i].lo >= code.hi);
			host.huge_lo[i] = huge[i].lo;
			host.huge_hi[i] = huge[i].hi;
			taken += huge[i].hi - huge[i].lo;
		}
		CHECK(all - taken - image >= 16 * GB);        /* somebody else looks for addresses, too */
		begin(code.lo, code.hi);
		const int most = count_views();
		printf("start %s: %llu GiB free, %llu in %d parts, %d web views at once\n", real[l].run, (unsigned long long)(all >> 30),
		       (unsigned long long)(taken >> 30), k, most);
		CHECK(most >= 3);
		/* programs come and go for a day, two at a time: the ranges must not fall to pieces */
		begin(code.lo, code.hi);
		struct view v[2];
		int on[2] = { 0 };
		srand(7);
		for (int i = 0; i < 20000; i++) {
			const int w = rand() & 1;
			if (on[w])
				stop(&v[w]);
			else
				CHECK(!start(&v[w]));
			on[w] = !on[w];
		}
	}
	/* no room at all, and little */
	struct nx2_range g[2] = { { 0, 3 << 20 }, { 1 * GB, 5 * GB } }, code, huge[2];
	uint64_t image = 64 * GB;
	CHECK(!nx2_ranges_divide(g, 0, &image, GB, 8 * GB, &code, huge, 2) && !image);
	image = 64 * GB;
	CHECK(!nx2_ranges_divide(g, 2, &image, GB, 8 * GB, &code, huge, 2) && image == 4 * GB && code.lo == GB);
	return 0;
}
