/* SPDX-License-Identifier: GPL-2.0-or-later
 * Known answers, manifest failures, latency ranks and artificial low address maps.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "env_manifest.h"
#include "env_sha256.h"
#include "mem_gaps.h"
#include "mem_stats.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define EMPTY "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
#define ABC "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
#define CHECK(expr) do { if (!(expr)) { \
	fprintf(stderr, "%s:%d: %s failed\n", __FILE__, __LINE__, #expr); \
	failures++; \
} } while (0)
static int failures;

static void vector(const char *text, const char *expected)
{
	size_t len = strlen(text);
	for (size_t split = 0; split <= len; split++) {
		struct env_sha256 s;
		char digest[65];
		env_sha256_init(&s);
		env_sha256_update(&s, text, split);
		env_sha256_update(&s, text + split, len - split);
		env_sha256_final(&s, digest);
		CHECK(!strcmp(digest, expected));
	}
}

static void test_sha256(void)
{
	vector("", EMPTY);
	vector("abc", ABC);
	vector("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
	       "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
	vector("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
	       "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
	       "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");
	struct env_sha256 s;
	char chunk[1000], digest[65];
	memset(chunk, 'a', sizeof(chunk));
	env_sha256_init(&s);
	for (int i = 0; i < 1000; i++)
		env_sha256_update(&s, chunk, sizeof(chunk));
	env_sha256_final(&s, digest);
	CHECK(!strcmp(digest, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

static void write_file(const char *path, const char *text)
{
	FILE *f = fopen(path, "wb");
	CHECK(f != NULL);
	if (!f)
		return;
	CHECK(fputs(text, f) >= 0);
	CHECK(!fclose(f));
}

static struct record { const char *name, *status; int error; } expected[] = {
	{ "file with spaces", "ok", 0 },
	{ "absent", "missing", ENOENT },
	{ "wrong.size", "size", EBADMSG },
	{ "bad.hash", "hash", EBADMSG },
	{ "zero", "ok", 0 },
};
static unsigned reports;
static int invalid, until_exit;

static void report(unsigned line, const char *name, const char *status, int error)
{
	CHECK(line == reports + 1);
	if (invalid) {
		CHECK(!status && error);
	} else if (reports < sizeof(expected) / sizeof(*expected)) {
		const struct record *item = &expected[reports];
		CHECK(!strcmp(name, item->name));
		CHECK(status && !strcmp(status, item->status));
		CHECK(error == item->error);
	} else {
		CHECK(0);
	}
	reports++;
}

static int poll_exit(void)
{
	return until_exit && !--until_exit;
}

static void test_manifest(void)
{
	char dir[] = "wp03-files-XXXXXX";
	if (!mkdtemp(dir) || chdir(dir)) {
		perror("manifest directory");
		failures++;
		return;
	}
	const char *path = "./app.nro";
	CHECK(env_check_manifest(path, poll_exit, report) == ENOENT);
	CHECK(env_check_manifest(NULL, poll_exit, report) == EINVAL);
	write_file("file with spaces", "abc");
	write_file("wrong.size", "ab");
	write_file("bad.hash", "abd");
	write_file("zero", "");
	write_file("manifest.sha256", ABC "  3  file with spaces\r\n");
	CHECK(!env_check_manifest(path, poll_exit, report));
	CHECK(reports == 1);
	reports = 0;
	write_file("manifest.sha256", ABC "  3  file with spaces\n" ABC "  3  absent\n" ABC "  3  wrong.size\n"
		   ABC "  3  bad.hash\n" EMPTY "  0  zero");
	CHECK(env_check_manifest("app.nro", poll_exit, report) == ENOENT);
	CHECK(reports == 5);
	invalid = 1;
	reports = 0;
	until_exit = 2;
	CHECK(env_check_manifest(path, poll_exit, report) == ECANCELED);
	CHECK(reports == 1);
	reports = 0;
	write_file("manifest.sha256", ABC "  3  ../outside\n" ABC "  1  sdmc:/elsewhere\n" ABC "  -3  x\n"
		   ABC "  18446744073709551616  x\nshort\n" ABC "  0  \n");
	CHECK(env_check_manifest(path, poll_exit, report) == EINVAL);
	CHECK(reports == 6);
	char oversized[1200];
	memset(oversized, 'x', sizeof(oversized) - 1);
	oversized[sizeof(oversized) - 1] = 0;
	write_file("manifest.sha256", oversized);
	FILE *tail = fopen("manifest.sha256", "ab");
	CHECK(tail != NULL);
	if (tail) {
		CHECK(fputs("\n" ABC "  3  ../still-invalid\n", tail) >= 0);
		CHECK(!fclose(tail));
		reports = 0;
		CHECK(env_check_manifest(path, poll_exit, report) == EOVERFLOW);
		CHECK(reports == 2);
	}
	write_file("manifest.sha256", "");
	CHECK(env_check_manifest(path, poll_exit, report) == EINVAL);
	CHECK(!unlink("manifest.sha256"));
	CHECK(!unlink("file with spaces"));
	CHECK(!unlink("wrong.size"));
	CHECK(!unlink("bad.hash"));
	CHECK(!unlink("zero"));
	CHECK(!chdir(".."));
	CHECK(!rmdir(dir));
}

static void test_percentiles(void)
{
	struct mem_latency l;
	uint64_t values[] = { UINT64_MAX, 0, 100, 1, 1 };
	CHECK(mem_latency_summary(values, 0, &l) < 0);
	CHECK(!mem_latency_summary(values, 1, &l));
	CHECK(l.p50 == UINT64_MAX && l.p99 == UINT64_MAX && l.max == UINT64_MAX);
	CHECK(!mem_latency_summary(values, 5, &l));
	CHECK(l.p50 == 1 && l.p99 == UINT64_MAX && l.max == UINT64_MAX);
	static uint64_t ns[10000];
	for (unsigned n = 200; n <= 10000; n *= 50) {
		for (unsigned i = 0; i < n; i++)
			ns[i] = n - i;
		CHECK(!mem_latency_summary(ns, n, &l));
		CHECK(l.p50 == n / 2 && l.p99 == n * 99 / 100 && l.max == n);
	}
}

static void gap(uint64_t begin, uint64_t end, void *arg)
{
	CHECK(begin < end && end <= MEM_LOW_END);
	mem_plan_gap(arg, begin, end);
}

static void test_gaps(void)
{
	struct mem_gaps map = { 0 };
	struct mem_plan plan = { 0 };
	mem_finish(&map, gap, &plan);
	CHECK(map.count == 1 && map.first == 0 && map.total == MEM_LOW_END);
	CHECK(map.largest == MEM_LOW_END && map.largest_base == 0);
	CHECK(plan.code && plan.small && plan.count == MEM_CHUNKS);
	for (unsigned i = 0; i < plan.count; i++) {
		CHECK(plan.chunk[i] && !(plan.chunk[i] % 65536));
		CHECK(plan.chunk[i] + MEM_CHUNK <= MEM_LOW_END);
		CHECK(!i || plan.chunk[i] > plan.chunk[i - 1] + MEM_CHUNK);
	}

	map = (struct mem_gaps){ 0 };
	plan = (struct mem_plan){ 0 };
	CHECK(!mem_occupied(&map, 0, UINT64_MAX, gap, &plan));
	mem_finish(&map, gap, &plan);
	CHECK(!map.total && !map.count && !map.largest && !plan.count);

	map = (struct mem_gaps){ 0 };
	CHECK(!mem_occupied(&map, 0, 4096, gap, &plan));
	CHECK(!mem_occupied(&map, 8192, 16384, gap, &plan));
	CHECK(!mem_occupied(&map, 16384, 32768, gap, &plan));
	CHECK(!mem_occupied(&map, 65536, MEM_LOW_END - 4096, gap, &plan));
	mem_finish(&map, gap, &plan);
	CHECK(map.first == 4096 && map.count == 3 && map.total == 40960);
	CHECK(map.largest == 32768 && map.largest_base == 32768);
	CHECK(!plan.code && !plan.small && !plan.count);

	map = (struct mem_gaps){ 0 };
	CHECK(mem_occupied(&map, 1, 1, gap, &plan) < 0);
	CHECK(!mem_occupied(&map, MEM_CHUNK * 2, MEM_CHUNK * 3, gap, &plan));
	CHECK(mem_occupied(&map, MEM_CHUNK * 2, MEM_CHUNK * 4, gap, &plan) < 0);
	CHECK(!mem_occupied(&map, MEM_LOW_END - 100, MEM_LOW_END + 100, gap, &plan));
	mem_finish(&map, gap, &plan);
	CHECK(map.count == 2 && map.total == MEM_LOW_END - MEM_CHUNK - 100);
	CHECK(plan.count == MEM_CHUNKS && plan.chunk[0] + MEM_CHUNK <= MEM_CHUNK * 2);
	CHECK(plan.chunk[1] >= 3 * MEM_CHUNK);

	struct mem_interval aslr = { MEM_CHUNK, 9 * MEM_CHUNK };
	struct mem_interval heap = { MEM_CHUNK, 3 * MEM_CHUNK };
	struct mem_interval alias = { 5 * MEM_CHUNK, 7 * MEM_CHUNK };
	plan = (struct mem_plan){ 0 };
	mem_plan_code(&plan, 0, MEM_LOW_END, aslr, alias, heap);
	CHECK(plan.count == 2 && plan.chunk[0] > heap.end && plan.chunk[0] + MEM_CHUNK < alias.begin);
	CHECK(plan.code > heap.end && plan.small > heap.end);
	CHECK(plan.chunk[1] > alias.end && plan.chunk[1] + MEM_CHUNK < aslr.end);
	plan = (struct mem_plan){ 0 };
	mem_plan_code(&plan, 0, 3 * MEM_CHUNK, aslr, heap, alias);
	CHECK(!plan.count && !plan.small && !plan.code);
}

int main(int argc, char **argv)
{
	if (argc != 2)
		return 2;
	if (!strcmp(argv[1], "sha256"))
		test_sha256();
	else if (!strcmp(argv[1], "manifest"))
		test_manifest();
	else if (!strcmp(argv[1], "percentiles"))
		test_percentiles();
	else if (!strcmp(argv[1], "gaps"))
		test_gaps();
	else
		return 2;
	return failures ? 1 : 0;
}
