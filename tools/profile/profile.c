/* SPDX-License-Identifier: GPL-2.0-or-later
 * QEMU plugin: how many instructions each piece of code ran, and when. The
 * simulator's clock says little about the console; the number of
 * instructions says a lot. profiler.py makes a table of it.
 * Project maintainer: EreCore (Dean Schroeder)
 *   -plugin profile.so,file=<output>,step=<seconds of one column>
 */
#include <glib.h>
#include <inttypes.h>
#include <pthread.h>
#include <qemu-plugin.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

enum { COLUMNS = 24 };
struct block {
	uint64_t pc;
	uint32_t insns, pad;
	uint32_t runs[COLUMNS];    /* two threads at the same time may count once: good enough */
	struct block *next;
};
static struct block *all;
static GMutex lock;
static volatile unsigned column;
static unsigned step = 5;
static char file[512];
static struct timespec began;

static void ran(unsigned int cpu, void *p)
{
	((struct block *)p)->runs[column]++;
}

static void translated(struct qemu_plugin_tb *tb, void *p)
{
	struct block *b = g_new0(struct block, 1);
	b->pc = qemu_plugin_tb_vaddr(tb);
	b->insns = (uint32_t)qemu_plugin_tb_n_insns(tb);
	g_mutex_lock(&lock);
	b->next = all;
	all = b;
	g_mutex_unlock(&lock);
	qemu_plugin_register_vcpu_tb_exec_cb(tb, ran, QEMU_PLUGIN_CB_NO_REGS, b);
}

static void save(void)
{
	static int once;
	if (__atomic_exchange_n(&once, 1, __ATOMIC_ACQ_REL))
		return;
	FILE *f = fopen(file, "wb");
	uint32_t head[4] = { COLUMNS, step, (uint32_t)began.tv_sec, (uint32_t)(began.tv_nsec / 1000000) };
	if (!f)
		return;
	fwrite(head, sizeof(head), 1, f);
	g_mutex_lock(&lock);
	for (struct block *b = all; b; b = b->next)
		fwrite(b, offsetof(struct block, next), 1, f);
	g_mutex_unlock(&lock);
	fclose(f);
	/* where the libraries of the simulated computer lie: Mesa, the C library */
	char name[600];
	g_snprintf(name, sizeof(name), "%s.map", file);
	FILE *from = fopen("/proc/self/maps", "r"), *to = fopen(name, "w");
	for (int c; from && to && (c = getc(from)) != EOF;)
		putc(c, to);
	if (from)
		fclose(from);
	if (to)
		fclose(to);
}

/* The next column every few seconds. Behind the last one the table is written: enough of the start is known then. */
static void *clock_main(void *arg)
{
	for (unsigned s = 1;; s++) {
		sleep(step);
		if (s == COLUMNS)
			break;
		column = s;
	}
	save();
	return NULL;
}

static void end(void *p) { save(); }

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv)
{
	pthread_t t;
	for (int i = 0; i < argc; i++) {
		if (!strncmp(argv[i], "file=", 5))
			g_strlcpy(file, argv[i] + 6, sizeof(file));
		if (!strncmp(argv[i], "step=", 5))
			step = (unsigned)atoi(argv[i] + 8);
	}
	if (!file[0] || !step)
		return -1;
	clock_gettime(CLOCK_MONOTONIC, &began);
	qemu_plugin_register_vcpu_tb_trans_cb(id, translated, NULL);
	qemu_plugin_register_atexit_cb(id, end, NULL);
	return pthread_create(&t, NULL, clock_main, NULL) || pthread_detach(t) ? -1 : 0;
}
