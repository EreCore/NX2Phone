/* SPDX-License-Identifier: GPL-2.0-or-later
 * M5 measures SD write latency, sequential throughput and data integrity.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "mem_common.h"
#include "mem_stats.h"
#include "sd_io.h"

#include <errno.h>
#include <string.h>

#define SMALL 4096
#define SAMPLES 200
#define CHUNKS 64

struct series {
	const char *operation, *p50, *p99, *max;
	int append, flush;
};

static int measure_latency(struct sd_file *file, const struct series *test, uint64_t *end)
{
	uint64_t times[SAMPLES];
	uint32_t buffer[SMALL / sizeof(uint32_t)];
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_PREBOOT, SD_PHASE, "%s, %d writes of 4 KiB", test->operation, SAMPLES);
	for (int i = 0; i < SAMPLES; i++) {
		if (mem_exit_wanted())
			return nx2p_end(&s, 0, ECANCELED, "exit requested after %d writes", i);
		for (size_t j = 0; j < MEM_LEN(buffer); j++)
			buffer[j] = (uint32_t)(i * MEM_LEN(buffer) + j) ^ 0x5a5aa5a5;
		uint64_t offset = test->append ? *end : 0;
		uint64_t start = nx2p_now_ns();
		int rc = sd_write(file, offset, buffer, sizeof(buffer), test->flush);
		times[i] = nx2p_now_ns() - start;
		if (rc)
			return nx2p_end(&s, 0, rc, "%s write %d at %llu", test->operation, i, MEM_U64(offset));
		if (test->append)
			*end += sizeof(buffer);
	}
	/* Keep the backlog of the first series out of the first timed flush. */
	if (!test->flush) {
		int rc = sd_flush(file);
		if (rc)
			return nx2p_end(&s, 0, rc, "flush after buffered writes");
	}
	struct mem_latency l;
	if (mem_latency_summary(times, SAMPLES, &l))
		return nx2p_end(&s, 0, EINVAL, "empty sample");
	nx2p_put_u64(SD_PHASE, test->p50, l.p50, "ns");
	nx2p_put_u64(SD_PHASE, test->p99, l.p99, "ns");
	nx2p_put_u64(SD_PHASE, test->max, l.max, "ns");
	return nx2p_end(&s, 1, 0, "%s", test->operation);
}

static int small_io(void)
{
	static const struct series tests[] = {
		{ "append", "m5.append_ns_p50", "m5.append_ns_p99", "m5.append_ns_max", 1, 0 },
		{ "append and flush", "m5.append_flush_ns_p50", "m5.append_flush_ns_p99", "m5.append_flush_ns_max", 1, 1 },
		{ "overwrite and flush", "m5.rewrite_flush_ns_p50", "m5.rewrite_flush_ns_p99", "m5.rewrite_flush_ns_max", 0, 1 },
	};
	struct sd_file file = { 0 };
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_PREBOOT, SD_PHASE, "create latency test file");
	int rc = sd_create(&file, "wp03-latency.bin");
	int bad = nx2p_end(&s, !rc, rc, "exclusive create and open");
	uint64_t end = 0;
	for (size_t i = 0; !bad && i < MEM_LEN(tests); i++)
		bad = measure_latency(&file, &tests[i], &end);
	int err = sd_cleanup(&file);
	return bad || err ? -1 : 0;
}

static void fill(uint32_t *buffer, unsigned index)
{
	/* A swapped chunk or repeated sector must differ even when the file size is correct. */
	for (size_t j = 0; j < MEM_MIB / sizeof(*buffer); j++) {
		uint32_t word = (uint32_t)(index * (MEM_MIB / sizeof(*buffer)) + j);
		buffer[j] = (word ^ 0x5ac36de1) * 0x9e3779b9u;
	}
}

static int transfer(struct sd_file *file, uint32_t *expected, void *actual, int reading)
{
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_PREBOOT, SD_PHASE, "%s %d MiB in 1 MiB chunks", reading ? "read and compare" : "write", CHUNKS);
	uint64_t ns = 0;
	for (unsigned i = 0; i < CHUNKS; i++) {
		if (mem_exit_wanted())
			return nx2p_end(&s, 0, ECANCELED, "exit requested after %u MiB", i);
		fill(expected, i);
		uint64_t start = nx2p_now_ns();
		int rc = reading ? sd_read(file, i * MEM_MIB, actual, MEM_MIB) :
				   sd_write(file, i * MEM_MIB, expected, MEM_MIB, i == CHUNKS - 1);
		ns += nx2p_now_ns() - start;
		if (rc)
			return nx2p_end(&s, 0, rc, "transfer at %u MiB", i);
		if (reading && memcmp(expected, actual, MEM_MIB))
			return nx2p_end(&s, 0, EBADMSG, "data mismatch at %u MiB", i);
	}
	if (!ns)
		return nx2p_end(&s, 0, ERANGE, "no measurable transfer time");
	nx2p_put_u64(SD_PHASE, reading ? "m5.read_bps" : "m5.write_bps", CHUNKS * MEM_MIB * 1000000000 / ns, "B/s");
	return nx2p_end(&s, 1, 0, "%llu ns in I/O calls", MEM_U64(ns));
}

static int large_io(void)
{
	struct sd_file file = { 0 };
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_PREBOOT, SD_PHASE, "prepare two buffers and a new throughput test file");
	unsigned char *buf = aligned_alloc(4096, 2 * MEM_MIB);
	int rc = buf ? sd_create(&file, "wp03-stream.bin") : ENOMEM;
	int bad = nx2p_end(&s, !rc, rc, "%s", buf ? "exclusive create and open" : "buffer allocation");
	if (!bad)
		bad = transfer(&file, (uint32_t *)buf, buf + MEM_MIB, 0);
	if (!bad) {
		nx2p_begin(&s, NX2P_PREBOOT, SD_PHASE, "close and reopen for reading");
		rc = sd_reopen_read(&file);
		bad = nx2p_end(&s, !rc, rc, NULL);
	}
	if (!bad)
		bad = transfer(&file, (uint32_t *)buf, buf + MEM_MIB, 1);
	int err = sd_cleanup(&file);
	free(buf);
	nx2p_put_bool(SD_PHASE, "m5.data_ok", !bad);
	return bad || err ? -1 : 0;
}

static int card(void)
{
	struct nx2p_step s;
	uint64_t total, left;
	nx2p_begin(&s, NX2P_PREBOOT, SD_PHASE, "query card space for the log directory");
	int rc = sd_space(&total, &left);
	if (nx2p_end(&s, !rc, (uint64_t)(int64_t)rc, "total and free space"))
		return -1;
	nx2p_put_u64(SD_PHASE, "m5.card_total", total, "B");
	nx2p_put_u64(SD_PHASE, "m5.card_free", left, "B");
	if (left < 512 * MEM_MIB) {
		mem_skip(NX2P_PREBOOT, SD_PHASE, "less than 512 MiB free, no test files created");
		return 0;
	}
	if (mem_exit_wanted())
		return -1;
	int bad = small_io();
	if (bad || mem_exit_wanted()) {
		mem_skip(NX2P_PREBOOT, SD_PHASE, bad ? "latency test failed" : "exit requested");
		return -1;
	}
	return large_io();
}

const struct nx2p_probe nx2p_probes_card[] = {
	{ "M5", SD_PHASE, "Memory card and safety of the data", NX2P_PREBOOT, card },
	{ 0 },
};
