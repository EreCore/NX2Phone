/* SPDX-License-Identifier: GPL-2.0-or-later
 * Two disks at once, as the phone has them: vda the system, vdb what the user
 * has. Each gets its own contents from a thread of its own at the same time.
 * Project maintainer: EreCore (Dean Schroeder)
 *   test_disks <scratch folder>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <lkl.h>
#include <lkl_host.h>

#include "nx2blk.h"
#include "nx2host.h"
#include "nx2kernel.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "line %d: %s\n", __LINE__, #c); return 1; } } while (0)
enum { PIECE = 64 << 10, WORDS = PIECE / 4 };
static const uint64_t sizes[2] = { 16 << 20, 24 << 20 };
static const char *const names[2] = { "root", "data" };
static int bad[2];

static uint32_t word(int disk, uint32_t piece, uint32_t i) { return (piece * WORDS + i) * 2654435761u + (uint32_t)disk; }

/* every piece once, not in order; then all of it from the card again */
static void use(void *arg)
{
	const int disk = (int)(intptr_t)arg;
	const uint32_t pieces = (uint32_t)(sizes[disk] / PIECE);
	uint32_t *b = malloc(PIECE);
	char dev[] = "/dev/vda";
	uint64_t size = 0;
	dev[7] += (char)disk;
	long fd = lkl_sys_open(dev, LKL_O_RDWR, 0);
	bad[disk] = fd < 0 || lkl_sys_ioctl((unsigned)fd, 0x80081272 /* BLKGETSIZE64 */, (long)&size) || size != sizes[disk];
	for (uint32_t n = 0; n < pieces && !bad[disk]; n++) {
		const uint32_t p = n * 37 % pieces;
		for (uint32_t i = 0; i < WORDS; i++)
			b[i] = word(disk, p, i);
		bad[disk] |= lkl_sys_pwrite64((unsigned)fd, (char *)b, PIECE, (lkl_loff_t)p * PIECE) != PIECE;
		if (n % 50 == 49)
			bad[disk] |= lkl_sys_fsync((unsigned)fd) != 0;
	}
	bad[disk] |= lkl_sys_fsync((unsigned)fd) || lkl_sys_ioctl((unsigned)fd, 0x1261 /* BLKFLSBUF */, 0);
	for (uint32_t p = 0; p < pieces && !bad[disk]; p++) {
		bad[disk] |= lkl_sys_pread64((unsigned)fd, (char *)b, PIECE, (lkl_loff_t)p * PIECE) != PIECE;
		for (uint32_t i = 0; i < WORDS; i++)
			bad[disk] |= b[i] != word(disk, p, i);
	}
	bad[disk] |= lkl_sys_close((unsigned)fd) != 0;
	free(b);
}

int main(int argc, char **argv)
{
	CHECK(argc == 2);
	char base[2][512], file[600];
	struct nx2_blk *b[2], *third;
	mkdir(argv[1], 0755);
	CHECK(!nx2h_init());
	for (int d = 0; d < 2; d++) {
		snprintf(base[d], sizeof(base[d]), "%s/%s", argv[1], names[d]);
		snprintf(file, sizeof(file), "%s.000", base[d]);
		unlink(file);
		FILE *f = fopen(file, "wb");
		CHECK(f && !ftruncate(fileno(f), (off_t)sizes[d]) && !fclose(f));
		CHECK((b[d] = nx2_blk_open(base[d], d ? NX2_BLK_CACHE(4) : 0)) && nx2_blk_add(b[d]) == d);
	}
	CHECK(nx2_blk_primary() == b[0]);
	CHECK((third = nx2_blk_open(base[1], NX2_BLK_READONLY)) && nx2_blk_add(third) < 0);   /* there is no third place */
	snprintf(file, sizeof(file), "%s/none", argv[1]);
	CHECK(!nx2_blk_open(file, 0) && strstr(nx2_blk_problem(), "none.000"));
	CHECK(!nx2k_start(64ULL << 20, NULL));
	CHECK(lkl_sys_mkdir("/dev", 0755) == 0 || lkl_sys_access("/dev", 0) == 0);
	CHECK(!lkl_sys_mount("devtmpfs", "/dev", "devtmpfs", 0, NULL));
	nx2h_thread_t t[2];
	for (int d = 0; d < 2; d++)
		CHECK(!nx2h_thread_create(&t[d], use, (void *)(intptr_t)d, NULL, 256 * 1024, -1));
	for (int d = 0; d < 2; d++)
		nx2h_thread_join(t[d]);
	CHECK(!bad[0] && !bad[1]);
	for (int d = 0; d < 2; d++) {
		struct nx2_blk_stats s;
		nx2_blk_stats(b[d], &s);
		CHECK(s.wbytes >= sizes[d] && s.flushes && !s.errors);
	}
	CHECK(!lkl_sys_umount("/dev", 0));
	nx2k_stop();
	for (int d = 0; d < 2; d++)
		nx2_blk_close(b[d]);
	for (int d = 0; d < 2; d++) {   /* and on the card */
		static uint32_t v[WORDS];
		snprintf(file, sizeof(file), "%s.000", base[d]);
		FILE *f = fopen(file, "rb");
		CHECK(f);
		for (uint32_t p = 0; p < sizes[d] / PIECE; p++) {
			CHECK(fread(v, PIECE, 1, f) == 1);
			for (uint32_t i = 0; i < WORDS; i++)
				CHECK(v[i] == word(d, p, i));
		}
		fclose(f);
	}
	nx2h_fini();
	puts("two disks, each with what was written to it");
	return 0;
}
