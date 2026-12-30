/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Test the actual virtio callback against a private, unmounted segment. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <lkl.h>
#include <lkl_host.h>
#include "nx2blk.h"
#include "nx2host.h"
#include "pack.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static int submit(struct nx2_blk *b, unsigned type, void *data)
{
	struct iovec vec[] = { {data, 512}, {data ? (char *)data + 512 : NULL, 3584} };
	struct lkl_blk_req req = { .type = type, .count = data ? 2 : 0, .buf = vec };
	struct lkl_disk disk = { .handle = b, .ops = &lkl_dev_blk_ops };
	return lkl_dev_blk_ops.request(disk, &req);
}

static int access_disk(struct nx2_blk *b, unsigned type, uint64_t sector, void *data, size_t len)
{
	struct iovec vec = { data, len };
	struct lkl_blk_req req = { .type = type, .sector = sector, .count = 1, .buf = &vec };
	struct lkl_disk disk = { .handle = b, .ops = &lkl_dev_blk_ops };
	return lkl_dev_blk_ops.request(disk, &req);
}

#define READ LKL_DEV_BLK_TYPE_READ
#define WRITE LKL_DEV_BLK_TYPE_WRITE
struct worker { struct nx2_blk *b; int failed; volatile int done; };
static void run_io(void *arg)
{
	struct worker *w = arg;
	unsigned char block[4096];
	for (int i = 1; i <= 100; i++) {
		memset(block, i, sizeof(block));
		if (submit(w->b, WRITE, block) || submit(w->b, READ, block))
			w->failed = 1;
		for (unsigned j = 1; j < sizeof(block); j++)
			if (block[j] != block[0])
				w->failed = 1;
	}
}

static int cache_test(const char *base, const char *path, int enabled)
{
	char last[80];
	snprintf(last, sizeof(last), "%s.001", base);
	FILE *f = fopen(last, "wx");
	CHECK(f && !ftruncate(fileno(f), 4096) && !fclose(f));
	struct nx2_blk *b = nx2_blk_open(base, 0);
	CHECK(b);
	unsigned char data[4096] = {0};
	struct nx2_blk_stats io;
	CHECK(!submit(b, READ, data) && !submit(b, READ, data));
	nx2_blk_stats(b, &io);
	CHECK(io.cache_size == (enabled ? 1 << 20 : 0));
	CHECK(io.card_reads == (enabled ? 1 : 4));
	CHECK(io.misses == (enabled ? 1 : 0) && io.hits == (enabled ? 3 : 0));
	/* Sequential 4 KiB requests, followed by a hit in the prefetched tail. */
	CHECK(!access_disk(b, READ, 8, data, 4096));
	CHECK(!access_disk(b, READ, 16, data, 4096));
	nx2_blk_stats(b, &io);
	CHECK(io.card_reads == (enabled ? 2 : 6));
	for (int i = 1; i < 16; i++)
		CHECK(!access_disk(b, READ, i * 128, data, 4096));
	CHECK(!access_disk(b, READ, 0, data, 4096));
	CHECK(!access_disk(b, READ, 16 * 128, data, 4096));
	nx2_blk_stats(b, &io);
	uint64_t count = io.card_reads;
	CHECK(!access_disk(b, READ, 0, data, 4096));
	CHECK(!access_disk(b, READ, 512, data, 4096)); /* chunk 1 evicted, unlike chunk 0 */
	nx2_blk_stats(b, &io);
	CHECK(io.card_reads == count + (enabled ? 1 : 2));

	/* Span two segments, overwrite a sector in each and flush. */
	int sector = 17 * 128 - 4;
	CHECK(!access_disk(b, READ, sector, data, 4096));
	memset(data, 0xa5, 1024);
	CHECK(!access_disk(b, WRITE, sector + 3, data, 1024));
	CHECK(!submit(b, LKL_DEV_BLK_TYPE_FLUSH_OUT, NULL));
	CHECK(!access_disk(b, READ, sector, data, 4096));
	for (int i = 0; i < 4096; i++)
		CHECK(data[i] == (i >= 1536 && i < 2560 ? 0xa5 : 0));
	CHECK(access_disk(b, WRITE, sector + 5, data, 4096) == LKL_DEV_BLK_STATUS_IOERR);
	CHECK(access_disk(b, READ, UINT64_MAX, data, 512) == LKL_DEV_BLK_STATUS_IOERR);
	struct worker workers[2] = {{b, 0, 0}, {b, 0, 0}};
	nx2h_thread_t t[2];
	for (int i = 0; i < 2; i++)
		CHECK(!nx2h_thread_create(&t[i], run_io, workers + i, NULL, 131072, -1));
	for (int i = 0; i < 2; i++)
		CHECK(!nx2h_thread_join(t[i]) && !workers[i].failed);
	nx2_blk_close(b);
	b = nx2_blk_open(base, 1);
	CHECK(b && !access_disk(b, READ, sector + 3, data, 1024));
	CHECK(data[0] == 0xa5 && data[1023] == 0xa5);
	CHECK(submit(b, WRITE, data) == LKL_DEV_BLK_STATUS_IOERR);
	nx2_blk_close(b);
	struct nx2h_stats st;
	nx2h_stats(&st);
	CHECK(!st.mem_used);
	CHECK(!unlink(last) && !unlink(path));
	return 0;
}

/* The start pack: what is in it is in the cache before anybody asks, also when this start leaves out a part of
 * it, everything is as it is on the disk whoever fetched it, and a damaged or foreign one changes nothing. The disk has 24 MiB of all kinds. */
enum { AHEAD_CHUNK = 256 * 1024, AHEAD_CHUNKS = 96 };
static unsigned char whole[AHEAD_CHUNKS][AHEAD_CHUNK];

static void make_disk(void)
{
	uint32_t x = 12345;
	for (unsigned c = 0; c < AHEAD_CHUNKS; c++) {
		for (unsigned i = 0; i < AHEAD_CHUNK; i++) {
			x = x * 1664525U + 1013904223U;
			const unsigned char noise = (unsigned char)(x >> 24);
			whole[c][i] = c % 5 == 0 ? noise                                 /* cannot be packed */
				    : c % 5 == 1 ? 0
				    : c % 5 == 2 ? (unsigned char)(i / 7 + c)            /* runs of seven, distances below 16 */
				    : c % 5 == 3 ? (noise < 8 ? noise : i ? whole[c][i - 1] : 1)
				    : (unsigned char)(i % 4096 * 31 / 16 + c + (noise == 3));
		}
	}
	/* as much of an ext4 as the disk's code looks at */
	unsigned char *sb = whole[0] + 1024;
	memset(sb, 0, 1024);
	memcpy(sb + 4, &(uint32_t){ AHEAD_CHUNKS * (AHEAD_CHUNK / 4096) }, 4);
	sb[0x18] = 2;
	sb[0x38] = 0x53;
	sb[0x39] = 0xef;
}

static int same(struct nx2_blk *b, unsigned chunk)
{
	static unsigned char got[AHEAD_CHUNK];
	return !access_disk(b, READ, (uint64_t)chunk * (AHEAD_CHUNK / 512), got, sizeof(got)) && !memcmp(got, whole[chunk], sizeof(got));
}

static int change(const char *path, long at, int whence)   /* one byte */
{
	FILE *f = fopen(path, "r+b");
	CHECK(f && !fseek(f, at, whence));
	const int c = getc(f);
	CHECK(c != EOF && !fseek(f, at, whence) && putc(c ^ 0x40, f) != EOF && !fclose(f));
	return 0;
}

static void slow_read(void *arg)
{
	struct worker *w = arg;
	w->failed = !same(w->b, 1);
	w->done = 1;
}

static int ahead_test(const char *base, const char *path, const char *dir)
{
	char list[80], pack[80], line[400];
	make_disk();
	FILE *f = fopen(path, "r+b");
	CHECK(f && fwrite(whole, sizeof(whole), 1, f) == 1 && !fclose(f));
	/* backwards in pairs, as no other reading ahead would do it */
	uint32_t order[AHEAD_CHUNKS - 2];   /* all but 0 and 1 */
	for (unsigned i = 0; i < AHEAD_CHUNKS - 2; i++)
		order[i] = AHEAD_CHUNKS - 2 - i / 2 * 2 + i % 2;
	snprintf(list, sizeof(list), "%s/order", dir);
	snprintf(pack, sizeof(pack), "%s/start.pak", dir);
	f = fopen(list, "wb");
	CHECK(f && fwrite(order, sizeof(order), 1, f) == 1 && !fclose(f));
	snprintf(line, sizeof(line), "python3 -I %s/tools/disk/startpack.py %s %s > /dev/null", NX2P_SOURCE, dir, list);
	enum { GOOD, GAPS, GAME, DAMAGED, SHORT, FOREIGN, ALL };
	for (int kind = GOOD; kind < ALL; kind++) {
		CHECK(!system(line));
		if (kind == DAMAGED)
			CHECK(!change(pack, -9, SEEK_END));   /* in the last piece */
		if (kind == SHORT) {
			struct stat sb;
			CHECK(!stat(pack, &sb) && !truncate(pack, sb.st_size - 1));
		}
		if (kind == FOREIGN) {   /* the name of the file system */
			whole[0][1024 + 0x68] ^= 0x40;
			CHECK(!change(path, 1024 + 0x68, SEEK_SET));
		}
		CHECK(!setenv("NX2SIM_SD_READ_US", kind ? "0" : "40000", 1));   /* the first time with a slow card */
		struct nx2_blk *b = nx2_blk_open(base, NX2_BLK_CACHE(8) | NX2_BLK_BOOT_CACHE | NX2_BLK_READONLY);
		struct nx2_blk_stats io;
		CHECK(b && nx2_blk_readonly(b));
		const int used = kind < SHORT;
		if (used) {   /* the first ones come by themselves, and no more than the window has */
			struct iovec v = { line + 300, 64 };
			int there = 0;
			for (int i = 0; i < 1000 && !there; i++, nx2h_sleep_ns(2000000))
				there = nx2_blk_read_cached(b, (uint64_t)order[19] * (AHEAD_CHUNK / 512), &v, 1);
			CHECK(there && !memcmp(line + 300, whole[order[19]], 64));
			nx2h_sleep_ns(kind ? 50000000 : 400000000);     /* twenty beyond the furthest that was asked for, and no more */
			CHECK(nx2_blk_read_cached(b, (uint64_t)order[37] * (AHEAD_CHUNK / 512), &v, 1) || kind);
			CHECK(!nx2_blk_read_cached(b, (uint64_t)order[70] * (AHEAD_CHUNK / 512), &v, 1));
			/* while one waits for the card, another one gets what is there */
			struct worker w = { b, 0, 0 };
			nx2h_thread_t t;
			CHECK(!nx2h_thread_create(&t, slow_read, &w, NULL, 131072, -1));
			nx2h_sleep_ns(10000000);
			CHECK(nx2_blk_read_cached(b, (uint64_t)order[36] * (AHEAD_CHUNK / 512), &v, 1) && (kind || !w.done));
			CHECK(!memcmp(line + 300, whole[order[36]], 64));
			CHECK(!nx2h_thread_join(t) && !w.failed);
		}
		if (kind == GAME) {   /* the first game, while it still reads ahead */
			struct nx2h_stats before, after;
			nx2h_stats(&before);
			for (int i = 0; i < 500 && !nx2_blk_trim_boot(b); i++)
				nx2h_sleep_ns(2000000);
			CHECK(nx2_blk_trim_boot(b));   /* idempotent */
			nx2h_stats(&after);
			nx2_blk_stats(b, &io);
			CHECK(io.cache_size == (2ULL << 20) && before.mem_used == after.mem_used + (6ULL << 20));
		}
		nx2_blk_stats(b, &io);
		const uint64_t misses = io.misses;
		/* from about where it was asked for something before; what lies further behind may be gone again */
		for (unsigned i = used ? 30 : 0; i < AHEAD_CHUNKS - 2; i++) {
			if (kind == GAPS && i % 3 == 0)         /* a third of it nobody needs this time */
				continue;
			if (kind == GOOD || kind == GAPS || kind == DAMAGED)
				nx2h_sleep_ns(10000000);   /* a phone does something with it, too */
			CHECK(same(b, order[i]));
		}
		nx2_blk_stats(b, &io);
		const uint64_t missed = io.misses - misses;
		if (kind == GOOD || kind == GAPS || kind == DAMAGED ? missed > 14 : missed < AHEAD_CHUNKS / 2) {
			fprintf(stderr, "pack %d: %llu misses, %llu hits, %llu reads of the card\n", kind, (unsigned long long)missed,
				(unsigned long long)io.hits, (unsigned long long)io.card_reads);
			return 1;
		}
		for (unsigned c = 0; c < AHEAD_CHUNKS; c++)
			CHECK(same(b, c));
		CHECK(!io.errors && access_disk(b, WRITE, 0, line, 512) == LKL_DEV_BLK_STATUS_IOERR);
		nx2_blk_close(b);
	}
	CHECK(!unlink(list) && !unlink(pack) && !unlink(path));
	return 0;
}

/* What the card gives may be anything: nothing outside of the buffer is touched, and every length is bounded. */
static int lz4_test(void)
{
	static unsigned char in[4096], out[70000 + 64];
	/* "abc", then 20 bytes from three before (it reads what it writes), then "xyz" */
	const unsigned char small[] = { 0x3f, 'a', 'b', 'c', 3, 0, 1, 0x30, 'x', 'y', 'z' };
	CHECK(nx2_lz4(small, sizeof(small), out, 64) == 26);
	CHECK(!memcmp(out, "abcabcabcabcabcabcabcab", 23) && !memcmp(out + 23, "xyz", 3));
	CHECK(nx2_lz4(small, sizeof(small), out, 25) == -1 && nx2_lz4(small, sizeof(small) - 1, out, 64) == -1);
	const unsigned char before[] = { 0x10, 'a', 2, 0, 0x10, 'b' };   /* from in front of the first byte */
	CHECK(nx2_lz4(before, sizeof(before), out, 64) == -1 && nx2_lz4(small, 0, out, 64) == -1);
	uint32_t x = 99;
	unsigned good = 0;
	for (unsigned round = 0; round < 60000; round++) {
		const unsigned n = 1 + round % 97 + (round % 1000 ? 0 : 3000), room = round % 3 ? 300 : 70000;
		for (unsigned i = 0; i < n; i++) {
			x = x * 1664525U + 1013904223U;
			in[i] = round % 2 ? (unsigned char)(x >> 24) : (unsigned char)(x >> 30);   /* small numbers: valid more often */
		}
		memset(out + room, 0xa5, 64);
		const long r = nx2_lz4(in, n, out, room);
		CHECK(r >= -1 && r <= (long)room);
		good += r > 0;
		for (unsigned i = 0; i < 64; i++)
			CHECK(out[room + i] == 0xa5);
	}
	CHECK(good > 100);
	return 0;
}

/* What is in apps.pak never comes from its place on the card again (nx2_blk_settle) */
static int kept_test(const char *base, const char *path, const char *dir)
{
	char list[80], pack[80], line[400];
	struct nx2_blk_stats before, after;
	make_disk();
	FILE *f = fopen(path, "r+b");
	CHECK(f && fwrite(whole, sizeof(whole), 1, f) == 1 && !fclose(f));
	uint32_t in[24];
	for (unsigned i = 0; i < 24; i++)
		in[i] = 60 - 2 * i;                           /* 14 to 60, all kinds of contents */
	snprintf(list, sizeof(list), "%s/order", dir);
	snprintf(pack, sizeof(pack), "%s/apps.pak", dir);
	f = fopen(list, "wb");
	CHECK(f && fwrite(in, sizeof(in), 1, f) == 1 && !fclose(f));
	snprintf(line, sizeof(line), "python3 -I %s/tools/disk/startpack.py %s %s apps.pak > /dev/null", NX2P_SOURCE, dir, list);
	enum { GOOD, DAMAGED, NONE, ALL };
	for (int kind = GOOD; kind < ALL; kind++) {
		CHECK(!system(line));
		if (kind == DAMAGED)
			CHECK(!change(pack, -9, SEEK_END));
		if (kind == NONE)
			CHECK(!unlink(pack));
		struct nx2_blk *b = nx2_blk_open(base, NX2_BLK_CACHE(8) | NX2_BLK_BOOT_CACHE | NX2_BLK_READONLY);
		CHECK(b && same(b, 14) && same(b, 5));
		for (int i = 0; i < 500 && !nx2_blk_settle(b); i++)
			nx2h_sleep_ns(2000000);
		CHECK(nx2_blk_settle(b));                     /* idempotent */
		nx2h_sleep_ns(400000000);                     /* the thread reads it */
		nx2_blk_stats(b, &before);
		CHECK(before.cache_size == (2ULL << 20));     /* eight chunks */
		for (int round = 0; round < 3; round++)
			for (unsigned i = 0; i < 24; i++)
				CHECK(same(b, in[(i * 7 + (unsigned)round) % 24]));
		nx2_blk_stats(b, &after);
		CHECK(kind == GOOD ? after.card_reads == before.card_reads : after.card_reads >= before.card_reads + 24);
		/* together with others, in parts and across the borders */
		static unsigned char got[3 * AHEAD_CHUNK];
		for (unsigned c = 0; c + 4 < AHEAD_CHUNKS; c++) {
			const uint64_t from = (uint64_t)c * AHEAD_CHUNK + 4096 * (c % 7);
			CHECK(!access_disk(b, READ, from / 512, got, sizeof(got)) && !memcmp(got, (unsigned char *)whole + from, sizeof(got)));
		}
		/* given back, and fetched again */
		CHECK(nx2_blk_let_go(b) == (kind == GOOD) && !nx2_blk_let_go(b));
		CHECK(same(b, 14) && same(b, 60) && nx2_blk_settle(b));
		nx2h_sleep_ns(400000000);
		for (unsigned c = 0; c < AHEAD_CHUNKS; c++)
			CHECK(same(b, c));
		nx2_blk_stats(b, &before);
		CHECK(same(b, 30));
		nx2_blk_stats(b, &after);
		CHECK(kind != GOOD || after.card_reads == before.card_reads);
		nx2_blk_report(b);
		nx2_blk_close(b);
	}
	return unlink(list) || unlink(path);
}

static void noop(void *arg) {}

int main(int argc, char **argv)
{
	CHECK(argc == 2 && !nx2h_init());
	if (!strcmp(argv[1], "lz4"))
		return lz4_test();
	char dir[] = "blk-XXXXXX", path[64], base[64];
	CHECK(mkdtemp(dir));
	snprintf(path, sizeof(path), "%s/root.000", dir);
	snprintf(base, sizeof(base), "%s/root", dir);
	FILE *f = fopen(path, "wx");
	int cache = !strcmp(argv[1], "cache"), uncached = !strcmp(argv[1], "uncached");
	CHECK(f && !ftruncate(fileno(f), cache || uncached ? 17 * 65536 : 4096) && !fclose(f));
	if (cache || uncached) {
		CHECK(!cache_test(base, path, cache));
		return rmdir(dir) != 0;
	}
	if (!strcmp(argv[1], "kept")) {
		CHECK(!kept_test(base, path, dir));
		return rmdir(dir) != 0;
	}
	if (!strcmp(argv[1], "ahead")) {
		CHECK(!ahead_test(base, path, dir));
		return rmdir(dir) != 0;
	}
	struct nx2_blk *b = nx2_blk_open(base, 0);
	CHECK(b);
	unlink(path);
	rmdir(dir);

	char data[4096] = {42};
	struct nx2_blk_stats io;
	uint64_t t = nx2h_monotonic_ns();
	CHECK(!submit(b, LKL_DEV_BLK_TYPE_WRITE, data));
	if (!strcmp(argv[1], "slow")) {
		/* 1 MB/s, 10 ms latency, two iovecs in a single request */
		CHECK(nx2h_monotonic_ns() - t >= 14096000);
		CHECK(!submit(b, LKL_DEV_BLK_TYPE_FLUSH, NULL));
		nx2_blk_stats(b, &io);
		CHECK(io.wbytes == 4096 && io.flushes == 1 && io.service_ns >= 24096000);
	} else {
		uint64_t a = 0;
		int reserve = !strcmp(argv[1], "reserve");
		if (reserve) {
			struct nx2h_stats st;
			nx2h_stats(&st);
			CHECK(nx2h_info()->sysres_total - st.sysres_used == 32768);
			/* The normal guards must refuse an image and a thread while
			 * a buffer IPC still works exactly at the boundary. */
			void *p = nx2h_stage_alloc(4096);
			struct nx2h_range range = {0, 4096, NX2H_PROT_R};
			CHECK(p && nx2h_image_map(nx2h_info()->image_lo, p, 4096, &range, 1) == NX2H_ERESOURCE);
			nx2h_stage_free(p, 4096);
			nx2h_thread_t t;
			CHECK(nx2h_thread_create(&t, noop, NULL, NULL, 65536, -1) == NX2H_ERESOURCE);
			nx2h_stats(&st);
			CHECK(st.failures_eresource == 2 && nx2h_info()->sysres_total - st.sysres_used == 32768);
			/* A data mapping charges page tables, leaving <32 KiB. */
			CHECK(!nx2h_data_map(&a, 4096));
		}
		data[0] = 77;
		CHECK(submit(b, LKL_DEV_BLK_TYPE_READ, data) == LKL_DEV_BLK_STATUS_IOERR && errno == EIO);
		CHECK(data[0] == 77);
		CHECK(submit(b, LKL_DEV_BLK_TYPE_WRITE, data) == LKL_DEV_BLK_STATUS_IOERR && errno == EIO);
		CHECK(submit(b, LKL_DEV_BLK_TYPE_FLUSH, NULL) == LKL_DEV_BLK_STATUS_IOERR && errno == EIO);
		nx2_blk_stats(b, &io);
		CHECK(io.errors == 3 && !io.rbytes && !io.flushes && io.wbytes == sizeof(data));
		if (reserve) {
			CHECK(!nx2h_data_unmap(a, 4096));
			CHECK(!submit(b, LKL_DEV_BLK_TYPE_FLUSH, NULL));
			CHECK(!submit(b, LKL_DEV_BLK_TYPE_READ, data) && data[0] == 42);
		}
	}
	printf("OK %s: %llu IOERR, %.3f ms service\n", argv[1], (unsigned long long)io.errors, io.service_ns / 1e6);
	nx2_blk_close(b);
	return 0;
}
