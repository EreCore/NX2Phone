/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone log on Linux: tests on the PC and in the simulator.
 * Project maintainer: EreCore (Dean Schroeder) */
#define _GNU_SOURCE
#include "nx2p_plat.h"
#include "nx2p_log.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

uint64_t plat_now_ns(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000ULL + (uint64_t)t.tv_nsec;
}

static uint64_t first;
__attribute__((constructor(101))) static void remember_start(void) { first = plat_now_ns(); }
uint64_t plat_first_ns(void) { return first; }
int64_t plat_wall(void) { return (int64_t)time(NULL); }

void plat_sleep_ns(uint64_t ns)
{
	struct timespec t = { (time_t)(ns / 1000000000ULL), (long)(ns % 1000000000ULL) };
	while (nanosleep(&t, &t) && errno == EINTR) { }
}

uint64_t plat_thread_key(void) { return (uint64_t)syscall(SYS_gettid); }

uint32_t plat_open(struct plat_file *f, const char *path)
{
	f->fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	f->open = f->fd >= 0;
	return f->open ? 0 : (uint32_t)errno;
}

uint32_t plat_open_end(struct plat_file *f, const char *path, uint64_t *size)
{
	struct stat sb;
	f->fd = open(path, O_WRONLY | O_CLOEXEC);
	f->open = f->fd >= 0;
	if (!f->open || fstat(f->fd, &sb))
		return (uint32_t)errno;
	*size = (uint64_t)sb.st_size;
	return 0;
}

uint32_t plat_write(struct plat_file *f, uint64_t off, const void *p, size_t n, int flush)
{
	/* NX2SIM_CARD_US: as slow as the console's card, 3400 for a small write */
	static long wait = -1;
	if (wait < 0)
		wait = getenv("NX2SIM_CARD_US") ? atol(getenv("NX2SIM_CARD_US")) : 0;
	if (wait > 0)
		plat_sleep_ns((uint64_t)wait * 1000);
	const char *c = p;
	while (n) {
		ssize_t r = pwrite(f->fd, c, n, (off_t)off);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			return (uint32_t)errno;
		}
		c += r;
		off += (uint64_t)r;
		n -= (size_t)r;
	}
	return flush ? plat_flush(f) : 0;
}

uint32_t plat_flush(struct plat_file *f) { return fdatasync(f->fd) ? (uint32_t)errno : 0; }

void plat_close(struct plat_file *f)
{
	if (f->open)
		close(f->fd);
	f->open = 0;
}

uint32_t plat_read(const char *path, uint64_t off, void *p, size_t n, size_t *got)
{
	*got = 0;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return (uint32_t)errno;
	uint32_t err = 0;
	while (*got < n) {
		ssize_t r = pread(fd, (char *)p + *got, n - *got, (off_t)(off + *got));
		if (r < 0) {
			if (errno == EINTR)
				continue;
			err = (uint32_t)errno;
			break;
		}
		if (!r)
			break;
		*got += (size_t)r;
	}
	close(fd);
	return err;
}

uint32_t plat_mkdir(const char *path) { return mkdir(path, 0755) && errno != EEXIST ? (uint32_t)errno : 0; }
uint32_t plat_remove(const char *path) { return unlink(path) ? (uint32_t)errno : 0; }

uint32_t plat_list(const char *path, int (*fn)(const char *name, void *arg), void *arg)
{
	DIR *d = opendir(path);
	if (!d)
		return (uint32_t)errno;
	struct dirent *e;
	while ((e = readdir(d)))
		if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && fn(e->d_name, arg))
			break;
	closedir(d);
	return 0;
}

static pthread_t helper[2];
static int helper_on[2];
static struct { void (*fn)(void *); void *arg; } job[2];
static void *helper_main(void *p) { int which = (int)(intptr_t)p; job[which].fn(job[which].arg); return NULL; }

uint32_t plat_thread_start(int which, void (*fn)(void *), void *arg)
{
	job[which].fn = fn;
	job[which].arg = arg;
	int e = pthread_create(&helper[which], NULL, helper_main, (void *)(intptr_t)which);
	helper_on[which] = !e;
	return (uint32_t)e;
}

void plat_thread_wait(int which)
{
	if (helper_on[which])
		pthread_join(helper[which], NULL);
	helper_on[which] = 0;
}

void plat_memory(uint64_t *used, uint64_t *total, uint64_t *sysres_used, uint64_t *sysres_total)
{
	*used = *total = *sysres_used = *sysres_total = 0;
	unsigned long size = 0, rss = 0;
	FILE *f = fopen("/proc/self/statm", "r");
	if (f) {
		if (fscanf(f, "%lu %lu", &size, &rss) == 2)
			*used = (uint64_t)rss * (uint64_t)sysconf(_SC_PAGESIZE);
		fclose(f);
	}
	*total = (uint64_t)sysconf(_SC_PHYS_PAGES) * (uint64_t)sysconf(_SC_PAGESIZE);
}

int plat_readable(uint64_t addr, size_t len)
{
	/* the kernel looks for us: it cannot copy from a bad address into the pipe.
	 * (process_vm_readv would be simpler, QEMU does not offer it.) */
	int p[2];
	if (!len || len > 4096 || pipe2(p, O_CLOEXEC | O_NONBLOCK))
		return 0;
	int ok = write(p[1], (const void *)(uintptr_t)addr, len) == (ssize_t)len;
	close(p[0]);
	close(p[1]);
	return ok;
}

struct find { uint64_t addr; char *out; size_t size; int found; };
static int in_object(struct dl_phdr_info *i, size_t size, void *arg)
{
	(void)size;
	struct find *f = arg;
	for (int k = 0; k < i->dlpi_phnum; k++) {
		const ElfW(Phdr) *p = &i->dlpi_phdr[k];
		uint64_t lo = i->dlpi_addr + p->p_vaddr;
		if (p->p_type != PT_LOAD || f->addr < lo || f->addr >= lo + p->p_memsz)
			continue;
		const char *n = i->dlpi_name && i->dlpi_name[0] ? i->dlpi_name : NX2P_NAME;
		const char *s = strrchr(n, '/');
		nx2p_snprintf(f->out, f->size, "%s+%#llx", s ? s + 1 : n, (unsigned long long)(f->addr - i->dlpi_addr));
		f->found = 1;
		return 1;
	}
	return 0;
}

void plat_describe(uint64_t addr, char *out, size_t size)
{
	struct find f = { addr, out, size, 0 };
	dl_iterate_phdr(in_object, &f);
	if (!f.found)
		nx2p_snprintf(out, size, plat_readable(addr, 1) ? "memory" : "not mapped");
}

int plat_maps(void (*line)(const char *text, void *arg), void *arg)
{
	FILE *f = fopen("/proc/self/maps", "r");
	char b[400];
	int n = 0;
	if (!f)
		return 0;
	for (; fgets(b, sizeof(b), f); n++) {
		b[strcspn(b, "\n")] = 0;
		line(b, arg);
	}
	fclose(f);
	return n;
}
