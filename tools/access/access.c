/* SPDX-License-Identifier: GPL-2.0-or-later
 * QEMU plugin: every access of a guest program is looked up in our own table
 * of the pages it may use (host/common/pages.c). The simulator lets a program
 * touch whatever is mapped anywhere in the process; the console may have
 * nothing there and ends the game.
 * Project maintainer: EreCore (Dean Schroeder)
 *   -plugin access.so,bucket=<address of bucket[] in nx2run>,host=<end of nx2run>
 */
#include <glib.h>
#include <inttypes.h>
#include <qemu-plugin.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

static uint64_t bucket, host_end;
static int only_tags;   /* tags=1: without looking up the pages, much faster */
static uint64_t checked, bad;
static GMutex lock;
static struct { uint64_t pc, page; int write; uint64_t n; } seen[4096];
static int nseen;
static __thread GByteArray *buf;

static uint64_t word(uint64_t at, int *ok)
{
	uint64_t v = 0;
	if (!buf)
		buf = g_byte_array_new();
	*ok = qemu_plugin_read_memory_vaddr(at, buf, 8) && buf->len == 8;
	if (*ok)
		memcpy(&v, buf->data, 8);
	return v;
}

/* rights of the page: 1 read, 2 write; -1: not in the table */
static int rights(uint64_t addr)
{
	uint64_t base = addr >> 21;
	int ok;
	for (uint64_t l = word(bucket + 8 * ((base ^ base >> 12 ^ base >> 24) % 4096), &ok); ok && l; l = word(l + 8, &ok))
		if (word(l, &ok) == base && ok)
			return (int)(word(l + 16 + 8 * (addr >> 12 & 511), &ok) & 3);
	return -1;
}

static void access(unsigned int cpu, qemu_plugin_meminfo_t info, uint64_t addr, void *pc)
{
	int write = qemu_plugin_mem_is_store(info), r = rights(addr);
	__atomic_fetch_add(&checked, 1, __ATOMIC_RELAXED);
	if (r > 0 && (r & (write ? 2 : 1)))
		return;
	__atomic_fetch_add(&bad, 1, __ATOMIC_RELAXED);
	g_mutex_lock(&lock);
	int i = 0;
	while (i < nseen && !(seen[i].pc == (uint64_t)pc && seen[i].page == addr >> 12 && seen[i].write == write))
		i++;
	if (i == nseen && nseen < 4096) {
		seen[nseen].pc = (uint64_t)pc;
		seen[nseen].page = addr >> 12;
		seen[nseen++].write = write;
		fprintf(stderr, "ACCESS %s %#" PRIx64 " from pc %#" PRIx64 ", the page has %s\n", write ? "writes" : "reads", addr, (uint64_t)pc,
			r < 0 ? "no entry" : r == 0 ? "no rights" : r == 1 ? "only read rights" : "other rights");
	}
	if (i < nseen)
		seen[i].n++;
	g_mutex_unlock(&lock);
}

/* ---- addresses with something in the top byte: the processor of the simulator
 * ignores it and QEMU reports the address without it, so the register that
 * holds the address is read before the instruction runs ---- */
#define CPUS 512
static struct qemu_plugin_register *xreg[CPUS][31];
static uint64_t tagged, tagged_base, offset_only, index_only, unreadable;
static int ntag;
static uint64_t tagpc[256];

static void cpu_starts(unsigned int cpu, void *p)
{
	GArray *all = qemu_plugin_get_registers();
	for (guint i = 0; cpu < CPUS && i < all->len; i++) {
		const qemu_plugin_reg_descriptor *d = &g_array_index(all, qemu_plugin_reg_descriptor, i);
		int n = d->name[0] == 'x' ? atoi(d->name + 1) : -1;
		if (n >= 0 && n < 31 && d->name[1] >= '0' && d->name[1] <= '9')
			xreg[cpu][n] = d->handle;
	}
	g_array_free(all, TRUE);
}

struct use { uint64_t pc; uint32_t insn; };

static int read_x(unsigned int cpu, unsigned reg, uint64_t *v)
{
	if (reg == 31) { /* XZR in the index field */
		*v = 0;
		return 1;
	}
	if (cpu >= CPUS || !xreg[cpu][reg])
		return 0;
	if (!buf)
		buf = g_byte_array_new();
	g_byte_array_set_size(buf, 0);
	if (!qemu_plugin_read_register(xreg[cpu][reg], buf) || buf->len < 8)
		return 0;
	memcpy(v, buf->data, 8);
	return 1;
}

static void before(unsigned int cpu, void *p)
{
	const struct use *u = p;
	uint32_t w = u->insn;
	uint64_t base, v;
	if (!read_x(cpu, w >> 5 & 31, &base)) {
		__atomic_fetch_add(&unreadable, 1, __ATOMIC_RELAXED);
		return;
	}
	v = base;
	/* A64 load/store (register offset). For [Xn, Xm] either operand
	 * may be the pointer. Account for the extend and scale before
	 * testing the top byte. Keep the old base-only count for comparison. */
	if ((w & 0x3b200c00u) == 0x38200800u) {
		uint64_t index;
		if (!read_x(cpu, w >> 16 & 31, &index)) {
			__atomic_fetch_add(&unreadable, 1, __ATOMIC_RELAXED);
			return;
		}
		switch (w >> 13 & 7) {
		case 2: index = (uint32_t)index; break; /* UXTW */
		case 6: index = (uint64_t)(int64_t)(int32_t)index; break; /* SXTW */
		default: break; /* LSL, SXTX */
		}
		if (w & (1u << 12)) {
			unsigned scale = w >> 30;
			if ((w & (1u << 26)) && (w & (1u << 23))) scale = 4; /* SIMD Q */
			index <<= scale;
		}
		v += index;
		if ((base >> 56) && !(v >> 56)) {
			if (!__atomic_fetch_add(&offset_only, 1, __ATOMIC_RELAXED))
				fprintf(stderr, "OFFSET pc=%#" PRIx64 " base=%#" PRIx64 " index=%#" PRIx64 " address=%#" PRIx64 "\n",
					u->pc, base, index, v);
		}
		if (!(base >> 56) && (v >> 56))
			__atomic_fetch_add(&index_only, 1, __ATOMIC_RELAXED);
	}
	if (base >> 56)
		__atomic_fetch_add(&tagged_base, 1, __ATOMIC_RELAXED);
	if (!(v >> 56))
		return;
	__atomic_fetch_add(&tagged, 1, __ATOMIC_RELAXED);
	g_mutex_lock(&lock);
	int i = 0;
	while (i < ntag && tagpc[i] != u->pc)
		i++;
	if (i == ntag && ntag < 256) {
		tagpc[ntag++] = u->pc;
		fprintf(stderr, "TAGGED %#" PRIx64 " used by pc %#" PRIx64 "\n", v, u->pc);
	}
	g_mutex_unlock(&lock);
}

static void translated(struct qemu_plugin_tb *tb, void *p)
{
	if (qemu_plugin_tb_vaddr(tb) < host_end)
		return;   /* our own runtime */
	for (size_t i = 0; i < qemu_plugin_tb_n_insns(tb); i++) {
		struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
		uint32_t w = 0;
		if (!only_tags)
			qemu_plugin_register_vcpu_mem_cb(insn, access, QEMU_PLUGIN_CB_NO_REGS, QEMU_PLUGIN_MEM_RW, (void *)qemu_plugin_insn_vaddr(insn));
		/* loads and stores with a base register other than sp; not literals */
		if (qemu_plugin_insn_data(insn, &w, 4) == 4 && (w & 0x0a000000) == 0x08000000 && (w & 0x3b000000) != 0x18000000 && (w >> 5 & 31) != 31) {
			struct use *u = g_new(struct use, 1);
			*u = (struct use){ qemu_plugin_insn_vaddr(insn), w };
			qemu_plugin_register_vcpu_insn_exec_cb(insn, before, QEMU_PLUGIN_CB_R_REGS, u);
		}
	}
}

static void end(void *p)
{
	fprintf(stderr, "BASE %" PRIu64 " tagged, of them %" PRIu64 " only the offset, %" PRIu64 " only with the index, %" PRIu64 " not readable\n",
		tagged_base, offset_only, index_only, unreadable);
	if (unreadable)
		fprintf(stderr, "TAGGED incomplete\n");
	else
		fprintf(stderr, "TAGGED %" PRIu64 " accesses through tagged addresses at %d places\n", tagged, ntag);
	fprintf(stderr, "ACCESSES checked %" PRIu64 ", outside %" PRIu64 " at %d places\n", checked, bad, nseen);
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv)
{
	for (int i = 0; i < argc; i++) {
		if (!strncmp(argv[i], "bucket=", 7))
			bucket = strtoull(argv[i] + 7, NULL, 0);
		if (!strncmp(argv[i], "tags=", 5))
			only_tags = 1;
		if (!strncmp(argv[i], "host=", 5))
			host_end = strtoull(argv[i] + 5, NULL, 0);
	}
	if (!bucket || !host_end)
		return -1;
	qemu_plugin_register_vcpu_init_cb(id, cpu_starts, NULL);
	qemu_plugin_register_vcpu_tb_trans_cb(id, translated, NULL);
	qemu_plugin_register_atexit_cb(id, end, NULL);
	return 0;
}
