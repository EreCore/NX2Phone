/* SPDX-License-Identifier: GPL-2.0-or-later
 * The system call dispatcher. aarch64 Linux and LKL both use the generic
 * system call table (asm-generic/unistd.h), with guest transfers checked under the mapping lock.
 *
 * Owned by the runtime: memory, threads/processes, futexes, signals' frames,
 * time (the host clock plus synchronisation), randomness, and the few places
 * where LKL's answer describes LKL rather than the guest (uname machine,
 * /proc/self/exe, CPU affinity).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <lkl.h>

#include "../rt.h"
#include "../proc/fiber.h"
#include "../elf/firefox.h"
#include "../sync/sync.h"
#include "../elf/rewrite.h"
#include "nx2diag.h"
#include "nx2prof.h"
#include "nx2hud.h"
#include "nx2gpu.h"
#include "nx2flight.h"
#include "nx2trace.h"
#include "nx2hw.h"
#include "nx2blk.h"
#include "nx2kernel.h"
#include "../mm/range.h"
#include "../mm/room.h"


extern int nx2_blk_global_stats(struct nx2_blk_stats *s) __attribute__((weak));
extern int nx2_gfx_scanout_state(unsigned long *kms_seq) __attribute__((weak));

void nx2_prof_collect_now(void)
{
	struct nx2prof_sample_in in;
	memset(&in, 0, sizeof(in));
	struct nx2h_stats hs;
	nx2h_stats(&hs);
	in.mem_used_mib = hs.mem_used >> 20;
	in.mem_free_mib = hs.mem_free >> 20;
	in.mem_peak_mib = hs.mem_peak >> 20;
	in.threads = (uint32_t)hs.threads;
	in.threads_peak = (uint32_t)hs.threads_peak;
	in.image_maps = (uint32_t)hs.image_maps;
	in.sysres_used_kib = (uint32_t)(hs.sysres_used >> 10);
	in.syscalls_total = nx2_live_syscalls();
	if (nx2_blk_global_stats) {
		struct nx2_blk_stats bs;
		memset(&bs, 0, sizeof(bs));
		if (nx2_blk_global_stats(&bs) == 0) {
			in.blk_reads = bs.reads;
			in.blk_writes = bs.writes;
			in.blk_hits = bs.hits;
			in.blk_misses = bs.misses;
			in.blk_card_bytes = bs.card_bytes;
			in.blk_cache_bytes = bs.cache_size;
		}
	}
	if (nx2_gfx_scanout_state) {
		unsigned long seq = 0;
		nx2_gfx_scanout_state(&seq);
		in.kms_flips = (uint64_t)seq;
	}
	typedef int (*gpu_prof_fn)(uint64_t *, uint64_t *, uint64_t *, uint64_t *);
	gpu_prof_fn gp = (gpu_prof_fn)nx2h_gpu_symbol("nx2gpu_read_profile");
	if (gp) {
		uint64_t cnt = 0;
		gp(&in.gpu_execs, &in.gpu_flushes, &in.gpu_submit_us, &cnt);
	}
	struct nx2_mn_stats ms;
	nx2_mn_stats(&ms);
	in.mn_guest = ms.active_guest;
	in.mn_guest_peak = ms.peak_guest;
	in.mn_parked = ms.parked_now;
	in.mn_parked_peak = ms.parked_peak;
	in.mn_workers = ms.pool_workers;
	in.mn_workers_peak = ms.pool_workers_peak;
	in.mn_parks_total = ms.parks_total;
	nx2prof_record_sample(&in);
}

extern void nx2_hostcall(void);
void nx2_note_gpu(const struct nx2_thread *t, uint64_t fn);
void nx2_note_gpu(const struct nx2_thread *t, uint64_t fn)
{
	if (__builtin_expect(nx2flight_verbose, 0))
		nx2flight(NX2F_GL, t->tid, fn);
#ifdef NX2_SIM
	/* the console's graphics may use x18, a program of the phone must not notice */
	__asm__ volatile("mov x18, #0x4e58" ::: "x18");
#endif
}

/* which name belongs to which address, for tools/flight.py */
static void note_symbol(int tid, const char *name, uint64_t fn)
{
	for (size_t n = strnlen(name, 40), i = 0; i < n; i += 8) {
		uint64_t v = 0;
		memcpy(&v, name + i, n - i < 8 ? n - i : 8);
		nx2flight(NX2F_NAME, tid, v);
	}
	nx2flight(NX2F_NAMED, tid, fn);
}
extern void nx2_gpu_missing_stub(void);

/* generic syscall numbers */
enum {
	SYS_getcwd = 17, SYS_ioctl = 29, SYS_reboot = 142, SYS_readlinkat = 78, SYS_exit = 93, SYS_exit_group = 94,
	SYS_set_tid_address = 96, SYS_futex = 98, SYS_set_robust_list = 99, SYS_nanosleep = 101,
	SYS_clock_settime = 112, SYS_clock_gettime = 113, SYS_clock_getres = 114, SYS_clock_nanosleep = 115,
	SYS_sched_setscheduler = 119, SYS_setpriority = 140,
	SYS_sched_setaffinity = 122, SYS_sched_getaffinity = 123, SYS_sched_yield = 124,
	SYS_kill = 129, SYS_tkill = 130, SYS_tgkill = 131,
	SYS_rt_sigreturn = 139, SYS_uname = 160, SYS_getcpu = 168, SYS_gettimeofday = 169,
	SYS_settimeofday = 170,
	SYS_brk = 214, SYS_munmap = 215, SYS_mremap = 216, SYS_clone = 220, SYS_execve = 221,
	SYS_mmap = 222, SYS_mprotect = 226, SYS_msync = 227, SYS_mlock = 228, SYS_munlock = 229,
	SYS_mlockall = 230, SYS_munlockall = 231, SYS_mincore = 232, SYS_madvise = 233,
	SYS_getrandom = 278, SYS_membarrier = 283, SYS_rseq = 293, SYS_clone3 = 435,
	SYS_execveat = 281, SYS_pkey_mprotect = 288, SYS_openat = 56, SYS_openat2 = 437,
	SYS_open_by_handle_at = 265, SYS_fcntl = 25,
};

#define NX2_SYS_TRAP_MARK 0xd503201fu   /* svc veneers end with a NOP at V+20 */

static const char *trap_name(uint32_t insn)
{
	if ((insn & 0xffe0001fu) == 0xd4200000u)
		return "brk";
	if ((insn & 0xff000000u) == 0xd4000000u)
		return "hvc/smc/hlt";
	return "privileged system register";
}

/* The guest thread's pc after the svc (or of the trap), from its veneer. */
static uint64_t site_pc(struct nx2_frame *f)
{
	uint32_t b;
	memcpy(&b, (void *)(f->resume + 4), 4);
	return nx2_dec_b_target(f->resume + 4, b);
}

static long now_time(int clk, uint64_t *ts)
{
	/* CLOCK_REALTIME(0), CLOCK_MONOTONIC(1), PROCESS/THREAD_CPUTIME (2,3),
	 * MONOTONIC_RAW(4), REALTIME_COARSE(5), MONOTONIC_COARSE(6), BOOTTIME(7) */
	uint64_t ns;
	switch (clk) {
	case 0: case 5: case 8: case 11:
		ns = (uint64_t)nx2k_wall_ns();
		break;
	case 1: case 4: case 6: case 7: case 9:
		ns = nx2k_mono_ns();   /* the kernel's time base (timerfd, DRM, evdev) */
		break;
	case 2: case 3:
		ns = nx2p_fiber_self() ? nx2p_fiber_cpu_ns(nx2p_fiber_self()) : nx2h_thread_cpu_ns(nx2h_thread_self());
		break;
	default:
		return -NX2_EINVAL;
	}
	ts[0] = ns / 1000000000ULL;
	ts[1] = ns % 1000000000ULL;
	return 0;
}

static long do_uname(struct nx2_thread *t, long *a)
{
	char data[6 * 65];
	long b[6] = { (long)data };
	long r = lkl_syscall(SYS_uname, b);
	if (r)
		return r;
	strcpy(data + 4 * 65, "aarch64");
	return nx2_range_copy(nx2_mm_owner(t->proc), data, a[0], sizeof(data), 1);
}

/* A text of the runtime as a file: a memfd of the calling process, read from
 * the start. Takes the text. */
static long text_file(const char *name, char *text, long len, long flags)
{
	long fd = lkl_sys_memfd_create(name, (flags & 0x80000) ? 1 /* O_CLOEXEC -> MFD_CLOEXEC */ : 0);
	for (long off = 0; fd >= 0 && off < len;) {
		long n = lkl_sys_write((unsigned int)fd, text + off, (size_t)(len - off));
		if (n <= 0) {
			lkl_sys_close((unsigned int)fd);
			fd = n < 0 ? n : -NX2_EIO;
			break;
		}
		off += n;
	}
	free(text);
	if (fd >= 0)
		lkl_sys_lseek((unsigned int)fd, 0, 0 /* SEEK_SET */);
	return fd;
}

/* openat of /proc/meminfo: the kernel's file tells of its own 512 MiB, of
 * which nearly all is always free. The memory of programs is the runtime's.
 * LibreWolf looks here every few seconds, to unload tabs and drop caches
 * before there is no memory left; it never saw a reason to, and its tabs
 * ended with the memory instead. The first three lines are the runtime's
 * now. MemAvailable leaves a twelfth out, as the kernel's leaves out its
 * reserves: the GPU driver lives in the same memory, and a page that is
 * loading takes a hundred MiB a second. 1 when the path is another one. */
static long open_proc_meminfo(const long *a)
{
	const char *path = (const char *)a[1];
	if (!path || strcmp(path, "/proc/meminfo") || (a[2] & 3) != 0)
		return 1;
	enum { MOST = 8192 };
	char *text = malloc(MOST), *kernel = malloc(MOST);
	long fd = text && kernel ? lkl_sys_open(path, LKL_O_RDONLY, 0) : -NX2_ENOMEM, n = 0;
	if (fd >= 0) {
		for (long r; n < MOST - 1 && (r = lkl_sys_read((unsigned int)fd, kernel + n, (size_t)(MOST - 1 - n))) > 0;)
			n += r;
		lkl_sys_close((unsigned int)fd);
	}
	char *rest = kernel;
	for (int i = 0; i < 3 && rest && n > 0; i++) {   /* MemTotal, MemFree, MemAvailable */
		kernel[n] = 0;
		if ((rest = strchr(rest, '\n')))
			rest++;
	}
	if (fd < 0 || n <= 0 || !rest) {
		free(text);
		free(kernel);
		return 1;   /* the kernel's file as it is */
	}
	struct nx2h_stats st;
	nx2h_stats(&st);
	uint64_t total = st.mem_used + st.mem_free, keep = total / 12;
	int len = snprintf(text, MOST, "MemTotal:       %8llu kB\nMemFree:        %8llu kB\nMemAvailable:   %8llu kB\n%s",
			   (unsigned long long)(total >> 10), (unsigned long long)(st.mem_free >> 10),
			   (unsigned long long)((st.mem_free > keep ? st.mem_free - keep : 0) >> 10), rest);
	free(kernel);
	return text_file("nx2-meminfo", text, len < MOST ? len : MOST - 1, a[2]);
}

/* a process number of the calling program as the runtime keeps it (0: gone) */
static int global_pid(long vpid)
{
	long g = lkl_syscall(NX2K_SYS_GLOBAL_PID, (long[6]){ vpid });
	return g > 0 ? (int)g : 0;
}

/* openat of /proc/self/maps (also thread-self and the own pid): LKL's procfs
 * has an empty maps file, the guest's memory is the runtime's. The text of
 * nx2_mm_maps_text() goes into a memfd of the calling process, read from the
 * start; 1 when the path is not such a file. The same for cmdline, also of
 * other processes: it is on their stacks, of which the kernel knows nothing. glibc's pthread_getattr_np()
 * needs it for the main thread's stack: Firefox ended the whole runtime
 * without it (its JavaScript engine aborts with a write to address 0). */
/* Patch field 28 (startstack) of LKL's /proc/.../stat with the guest's actual
 * main-stack address: LKL never exec'd the guest so its startstack is 0, which
 * makes bionic's __find_main_stack_limits() abort looking up 0 in /proc/self/maps. */
static long open_proc_stat(struct nx2_thread *t, const long *a, const char *path)
{
	uint64_t startstack = nx2_mm_owner(t->proc)->arg_start;
	if (!startstack)
		startstack = t->proc->arg_start;
	if (!startstack)
		return 1;
	long fd = lkl_sys_openat((int)a[0], path, LKL_O_RDONLY | LKL_O_CLOEXEC, 0);
	if (fd < 0)
		return 1;
	char buf[4096];
	long n = lkl_sys_read((int)fd, buf, sizeof(buf) - 1);
	lkl_sys_close((int)fd);
	if (n <= 0)
		return 1;
	buf[n] = '\0';
	char *rp = strrchr(buf, ')');
	if (!rp)
		return 1;
	char *p = rp + 1;
	for (int field = 3; field < 28; field++) {
		while (*p == ' ')
			p++;
		if (!*p)
			return 1;
		while (*p && *p != ' ')
			p++;
	}
	while (*p == ' ')
		p++;
	if (!*p)
		return 1;
	char *tok_end = p;
	while (*tok_end && *tok_end != ' ' && *tok_end != '\n')
		tok_end++;
	size_t out_cap = (size_t)n + 32;
	char *out = malloc(out_cap);
	if (!out)
		return -NX2_ENOMEM;
	size_t pre = (size_t)(p - buf);
	int mid = snprintf(out + pre, out_cap - pre, "%llu", (unsigned long long)startstack);
	if (mid < 0 || pre + (size_t)mid + (size_t)(buf + n - tok_end) >= out_cap) {
		free(out);
		return 1;
	}
	memcpy(out, buf, pre);
	size_t suf = (size_t)(buf + n - tok_end);
	memcpy(out + pre + (size_t)mid, tok_end, suf);
	return text_file("nx2-stat", out, (long)(pre + (size_t)mid + suf), a[2]);
}

static long open_proc_memory(struct nx2_thread *t, const long *a)
{
	const char *path = (const char *)a[1];
	if (!path || strncmp(path, "/proc/", 6))
		return 1;
	const char *rest = path + 6;
	long pid = 0;
	if (!strncmp(rest, "self/", 5)) {
		rest += 5;
	} else if (!strncmp(rest, "thread-self/", 12)) {
		rest += 12;
	} else {
		char *end;
		pid = strtol(rest, &end, 10);
		if (end == rest || *end != '/')
			return 1;
		rest = end + 1;
	}
	if (!strcmp(rest, "cmdline")) {
		enum { MOST = 32768 };
		char *args = malloc(MOST);
		if (!args)
			return -NX2_ENOMEM;
		long n = nx2_proc_cmdline(pid ? global_pid(pid) : t->proc->pid, args, MOST);
		if (n >= 0 && (a[2] & 3) == 0)
			return text_file("nx2-cmdline", args, n, a[2]);
		free(args);
		return n < 0 ? 1 : -NX2_EACCES;   /* 1: none of ours, the kernel knows it */
	}
	if (!strcmp(rest, "stat") && (!pid || pid == t->proc->vpid) && (a[2] & 3) == 0)
		return open_proc_stat(t, a, path);
	if (strcmp(rest, "maps") || (pid && pid != t->proc->vpid))
		return 1;
	if ((a[2] & 3) != 0)   /* O_RDONLY only */
		return -NX2_EACCES;
	char *text = NULL;
	long len = nx2_mm_maps_text(nx2_mm_owner(t->proc), &text);
	if (len < 0)
		return len;
	return text_file("nx2-maps", text, len, a[2]);
}

/* LKL has no MMU/extable, so passing NULL (or a low invalid pointer) to a
 * kernel path syscall dereferences address 0 inside getname_flags() and kills
 * the whole runtime. Return -EFAULT cleanly as standard Linux does.
 * Note: utimensat(fd, NULL, ...) intentionally accepts NULL and is excluded. */
static int bad_path_ptr(long p)
{
	return (uint64_t)p < 4096ULL;
}

static int path_syscall_bad(long nr, const long *a)
{
	switch (nr) {
	case 5: case 6: case 8: case 9: case 11: case 12: case 14: case 15: /* *xattr(path, ...) */
	case 43: case 49: case 51: /* statfs, chdir, chroot */
		return bad_path_ptr(a[0]);
	case 27: /* inotify_add_watch(fd, pathname, mask) */
	case 34: case 35: case 48: case 53: case 54: /* mkdirat, unlinkat, faccessat, fchmodat, fchownat */
	case 56: case 78: case 79: case 291: case 437: case 439: /* openat, readlinkat, newfstatat, statx, openat2, faccessat2 */
		return bad_path_ptr(a[1]);
	case 36: /* symlinkat(target, newdirfd, linkpath) */
		return bad_path_ptr(a[0]) || bad_path_ptr(a[2]);
	case 37: case 38: case 276: /* linkat, renameat, renameat2 (olddirfd, oldpath, newdirfd, newpath) */
		return bad_path_ptr(a[1]) || bad_path_ptr(a[3]);
	default:
		return 0;
	}
}

static int guest_cores(struct nx2_thread *t)
{
	int cores = nx2h_info()->cores;
	/* The reported core count sizes the programs' thread pools (Qt's global
	 * QThreadPool, rayon/num_cpus, GLib), and every guest thread is one of
	 * the console's 128 host threads, shared with LKL's kernel threads. With
	 * six cores Plasma + Firefox + Konsole held 14 idle "Thread (pooled)"
	 * and ran out of threads (0.6.1 T07). Two for every program; the threads
	 * still run on all cores (host scheduling), and KWin's llvmpipe sets its
	 * own thread count (LP_NUM_THREADS).
	 * Firefox one: WebRender's two worker pools (num_cpus) then have a thread
	 * each - with gfx.webrender.multithreading off they only wait - and
	 * Gecko's TaskController keeps its minimum of two. */
	/* With M:N thread multiplexing enabled (0.6.3), idle pooled threads
	 * (Qt QThreadPool, GLib, rayon) park off Horizon OS threads at zero
	 * Horizon thread cost, so desktop apps (KWin, Plasma, Konsole, Dolphin,
	 * SystemSettings) can safely use up to 4 cores on Switch 2's 6-core CPU
	 * while Firefox & background daemons stay at 2 cores. */
	int cap = nx2_threads_are_cheap() ? 4 : 2;
	if (t && t->proc) {
		const char *exe = t->proc->exe;
		if (nx2_threads_are_cheap()) {
			if (strstr(exe, "/firefox") || strstr(exe, "/librewolf") || strstr(exe, "/kded6") ||
			    strstr(exe, "/kactivitymanagerd") || strstr(exe, "/kioworker"))
				cap = 2;
		} else {
			if (strstr(exe, "/firefox") || strstr(exe, "/librewolf") || strstr(exe, "/kwin_wayland") ||
			    strstr(exe, "/kded6") || strstr(exe, "/kactivitymanagerd") ||
			    strstr(exe, "/kioworker"))
				cap = 1;
		}
	}
	return cores < 1 ? 1 : cores > cap ? cap : cores;
}

/* LKL's cpuinfo seq_file is empty. Android native worker pools also read
 * cpuinfo instead of (or in addition to) sched_getaffinity. Keep both in
 * agreement and only advertise the common AArch64 capabilities. */
static long open_cpuinfo(struct nx2_thread *t, long flags)
{
	const int cores = guest_cores(t);
	const size_t cap = 256 * (size_t)cores;
	char *text = malloc(cap);
	if (!text)
		return -NX2_ENOMEM;
	size_t used = 0;
	for (int i = 0; i < cores; ++i) {
		int n = snprintf(text + used, cap - used,
			"processor\t: %d\nFeatures\t: fp asimd aes pmull sha1 sha2 crc32 atomics\n"
			"CPU architecture: 8\n\n", i);
		if (n < 0 || (size_t)n >= cap - used) {
			free(text);
			return -NX2_EIO;
		}
		used += (size_t)n;
	}
	return text_file("cpuinfo", text, (long)used, flags);
}

static long sched_affinity(struct nx2_thread *t, long *a)
{
	int cores = guest_cores(t);
	uint64_t mask = (1ULL << cores) - 1;
	size_t len = (size_t)a[1];
	if (len < 8)
		return -NX2_EINVAL;
	if (nx2_range_copy(nx2_mm_owner(t->proc), &mask, a[2], sizeof(mask), 1))
		return -NX2_EFAULT;
	return 8;
}

/* aarch64 encodes four open flags differently from asm-generic, which LKL
 * uses: O_DIRECTORY 0x4000/0x10000, O_NOFOLLOW 0x8000/0x20000,
 * O_DIRECT 0x10000/0x4000, O_LARGEFILE 0x20000/0x8000. */
static long oflags_to_kernel(long f)
{
	long r = f & ~0x3c000L;
	if (f & 0x4000) r |= 0x10000;
	if (f & 0x8000) r |= 0x20000;
	if (f & 0x10000) r |= 0x4000;
	if (f & 0x20000) r |= 0x8000;
	return r;
}
static long oflags_to_guest(long f)
{
	long r = f & ~0x3c000L;
	if (f & 0x10000) r |= 0x4000;
	if (f & 0x20000) r |= 0x8000;
	if (f & 0x4000) r |= 0x10000;
	if (f & 0x8000) r |= 0x20000;
	return r;
}

int nx2_trace;
int nx2_verify;

/* NX2_TRACE=1 traces every process's system calls; any other value only the
 * processes whose executable path contains one of its comma-separated words
 * (NX2_TRACE=firefox,bwrap). */
static int traced(const struct nx2_thread *t)
{
	static const char *only;
	static int init;
	if (!nx2_trace)
		return 0;
	if (!init) {
		const char *v = getenv("NX2_TRACE");
		only = v && *v && strcmp(v, "1") ? v : NULL;
		init = 1;
	}
	if (!only)
		return 1;
	for (const char *w = only; *w;) {
		size_t n = strcspn(w, ",");
		char word[64];
		if (n && n < sizeof(word)) {
			memcpy(word, w, n);
			word[n] = 0;
			if (strstr(t->proc->exe, word))
				return 1;
		}
		w += n + (w[n] == ',');
	}
	return 0;
}

/* ---- system calls that park (share.c) ----
 * A process taking turns in memory with fork relatives lets another one in
 * while it blocks here. The kernel works on bounce buffers meanwhile; the
 * guest's memory is read before parking and written after the process is in
 * place again. */
#define PARK_MAX (256 * 1024)
#define WHOLE_MAX (64UL << 20)

/* Files that are no files: what is written at once is one command or one
 * object, a part of it is an error (the policy of SELinux). */
static int takes_whole(long fd)
{
	struct lkl_statfs fs;
	if (lkl_sys_fstatfs((unsigned)fd, &fs))
		return 0;
	switch ((uint32_t)fs.f_type) {
	case 0xf97cff8c:   /* selinuxfs */
	case 0x9fa0:       /* proc */
	case 0x62656572:   /* sysfs */
	case 0x64626720:   /* debugfs */
	case 0x74726163:   /* tracefs */
	case 0x63677270:   /* cgroup2 */
		return 1;
	}
	return 0;
}

/* /dev/fuse hands out one request with each read and takes one answer with
 * each write. A buffer that is too small for the largest request is an error. */
static int takes_messages(long fd)
{
	struct lkl_stat st;
	return !lkl_sys_fstat((unsigned)fd, &st) && (st.st_mode & 0170000) == 0020000 && st.st_rdev == (10 << 8 | 229);
}

/* how much of n one call moves at once */
static size_t part_of(long fd, size_t n, int writes)
{
	if (n <= PARK_MAX || (n <= WHOLE_MAX && ((writes && takes_whole(fd)) || takes_messages(fd))))
		return n;
	return PARK_MAX;
}

/* tells the fibers that they are known here (nx2p_fiber_allowed) */
const int nx2p_dispatch_fibers = 1;

static int parks(long nr)
{
	switch (nr) {
	case 63: case 64: case 65: case 66: case 67: case 68:   /* read write readv writev pread64 pwrite64 */
	case 72: case 73:                                       /* pselect6 ppoll */
	case 95: case 260:                                      /* waitid wait4 */
	case 101: case 115:                                     /* nanosleep clock_nanosleep */
	case 133:                                               /* rt_sigsuspend */
	case 22: case 441:                                      /* epoll_pwait epoll_pwait2 */
	case 206: case 207:                                     /* sendto recvfrom */
		return 1;
	}
	return 0;
}

struct kiov { void *base; size_t len; };

/* ---- fork in a multi-threaded process (process.c): the other threads
 * stop at the boundary of a system call and wait here ---- */
static void gate_wait(struct nx2_proc *p)
{
	/* Swapped out (share.c): ask for a turn, and again every 20 ms.
	 * The one in place may be busy just now, and with several threads
	 * it never says when it is not: a child that had asked only once
	 * stayed here for good. */
	if (p->share)
		nx2_share_want(p);
	const uint32_t owner = __atomic_load_n(&p->quiesce, __ATOMIC_ACQUIRE);
	if (owner)
		nx2p_wait_address(&p->quiesce, owner, p->share ? 20000000LL : 100000000LL);
}

/* What a thread is doing is said first, and after that it looks whether somebody forks. The one that forks closes the
 * gate first and looks at the threads after that. So at least one of them sees the other, and it has to be that way after
 * the wait as well: a second fork that began while they woke up still saw everybody here. */
static void gate(struct nx2_thread *t)
{
	struct nx2_proc *p = t->proc;
	uint32_t owner = __atomic_load_n(&p->quiesce, __ATOMIC_SEQ_CST);
	while (__builtin_expect(owner && owner != (uint32_t)t->tid, 0)) {
		const uint32_t was = t->qstate;
		__atomic_store_n(&t->qstate, Q_GATED, __ATOMIC_RELEASE);
		do {
			gate_wait(p);
		} while (__atomic_load_n(&p->quiesce, __ATOMIC_ACQUIRE));
		__atomic_store_n(&t->qstate, was, __ATOMIC_SEQ_CST);
		owner = __atomic_load_n(&p->quiesce, __ATOMIC_SEQ_CST);
	}
}

int nx2_quiesce(struct nx2_proc *p, struct nx2_thread *self, uint64_t timeout_ns)
{
	const uint64_t NEVER_NS = 60000000;
	/* A racing fork must not take over or reopen an existing gate. */
	uint32_t expected = 0;
	if (!__atomic_compare_exchange_n(&p->quiesce, &expected, self->tid, 0, __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE))
		return -1;
	uint64_t t0 = nx2h_monotonic_ns();
	for (;;) {
		int busy = 0, waits = 0, tid = 0;
		long nr = -1;
		nx2_mutex_lock((struct nx2_mutex *)p->lock);
		for (struct nx2_thread *o = p->threads; o; o = o->next_in_proc) {
			uint32_t s = __atomic_load_n(&o->qstate, __ATOMIC_SEQ_CST);
			if (o != self && (s == Q_USER || s == Q_UNSAFE)) {
				busy++;
				tid = o->tid;
				nr = o->cur_nr;
				waits += s == Q_UNSAFE && nr == 137 /* rt_sigtimedwait */;
			}
		}
		nx2_mutex_unlock((struct nx2_mutex *)p->lock);
		if (!busy)
			return 0;
		/* Every Java program has a thread that waits for signals and never comes back. The game stood still for three
		 * seconds at each start, to be refused all the same (run 0061). */
		if (waits == busy && timeout_ns > NEVER_NS)
			timeout_ns = NEVER_NS;
		if (nx2h_monotonic_ns() - t0 > timeout_ns) {
			NX2_LOGW(PROC, 8005, "pid %d: %d thread(s) still busy after %.1f s, fork refused (EAGAIN), tid=%d sys=%ld",
				 p->pid, busy, timeout_ns / 1e9, tid, nr);
			nx2_unquiesce(p);
			return -1;
		}
		nx2p_fiber_sleep(200000);
	}
}

int nx2_try_quiesce(struct nx2_proc *p)
{
	/* Do not overwrite another fork's quiescer or clear its gate. */
	uint32_t expected = 0;
	if (!__atomic_compare_exchange_n(&p->quiesce, &expected, UINT32_MAX, 0, __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE))
		return -1;
	nx2_mutex_lock((struct nx2_mutex *)p->lock);
	int busy = p->threads == NULL;
	for (struct nx2_thread *o = p->threads; o && !busy; o = o->next_in_proc) {
		uint32_t s = __atomic_load_n(&o->qstate, __ATOMIC_SEQ_CST);
		busy = s == Q_USER || s == Q_UNSAFE;
	}
	nx2_mutex_unlock((struct nx2_mutex *)p->lock);
	if (busy) {
		nx2_unquiesce(p);
		return -1;
	}
	return 0;
}

void nx2_unquiesce(struct nx2_proc *p)
{
	__atomic_store_n(&p->quiesce, 0, __ATOMIC_RELEASE);
	nx2p_wake_address(&p->quiesce, 1 << 30);
}

/* M:N multiplexer hooks (called on worker thread before entering guest). */
void nx2_mn_enter_gate(struct nx2_thread *t)
{
	__atomic_store_n(&t->qstate, Q_USER, __ATOMIC_SEQ_CST);
	gate(t);
	if (t->proc->dying || t->proc->exec_pending)
		nx2_thread_exit(t, t->proc->exit_status);
}

void nx2_mn_resume_finish(struct nx2_thread *t)
{
	__atomic_store_n(&t->qstate, Q_UNSAFE, __ATOMIC_SEQ_CST);
	gate(t);        /* and there it is Q_GATED: a fork need not wait for it */
	long r = t->mn_wake_result;
	long nr = t->mn_parked_nr;
	if ((nr == SYS_nanosleep || nr == SYS_clock_nanosleep) && r == -NX2_EINTR && t->mn_rem_ptr) {
		uint64_t now = nx2h_monotonic_ns();
		uint64_t left = (t->mn_wake_deadline_ns > now) ? (t->mn_wake_deadline_ns - now) : 0;
		uint64_t rem[2] = { left / 1000000000ULL, left % 1000000000ULL };
		if (nx2_range_copy(nx2_mm_owner(t->proc), rem, t->mn_rem_ptr, sizeof(rem), 1))
			r = -NX2_EFAULT;
	}
	t->mn_rem_ptr = 0;
	t->frame_replaced = 0;
	t->f.x[0] = (uint64_t)r;
	t->cur_nr = -1;
	if (t->proc->dying || t->proc->exec_pending)
		nx2_thread_exit(t, t->proc->exit_status);
	r = nx2_signal_after(t, nr, t->mn_parked_args, r);
	if (!t->frame_replaced)
		t->f.x[0] = (uint64_t)r;
	__atomic_store_n(&t->qstate, Q_USER, __ATOMIC_RELEASE);
}

/* Try parking a >= 1 ms nanosleep/clock_nanosleep off the Horizon worker.
 * Returns 1 if not handled (caller falls through to normal path). */
static long mn_try_sleep(struct nx2_thread *t, long nr, const long *a)
{
	if (!t->mn_managed || t->pinned_host || !t->mn_worker)
		return 1;
	const int64_t *req = NULL;
	uint64_t rem_ptr = 0;
	int clk = 1;
	int flags = 0;
	if (nr == SYS_nanosleep) {
		req = (const int64_t *)a[0];
		rem_ptr = (uint64_t)a[1];
	} else {
		clk = (int)a[0];
		flags = (int)a[1];
		if (clk != 0 && clk != 1 && clk != 7)
			return 1;
		req = (const int64_t *)a[2];
		rem_ptr = (flags & 1) ? 0 : (uint64_t)a[3];
	}
	if ((uint64_t)req < 4096ULL)
		return 1;
	int64_t ts[2];
	if (nx2_range_copy(nx2_mm_owner(t->proc), ts, (uintptr_t)req, sizeof(ts), 0))
		return -NX2_EFAULT;
	int64_t sec = ts[0], nsec = ts[1];
	if (sec < 0 || nsec < 0 || nsec >= 1000000000LL)
		return 1;
	int64_t rel_ns;
	if (sec > 315360000LL) /* cap at 10 years to avoid int64 overflow */
		sec = 315360000LL;
	int64_t ts_ns = sec * 1000000000LL + nsec;
	if (flags & 1) { /* TIMER_ABSTIME */
		int64_t now = (clk == 0) ? nx2k_wall_ns() : (int64_t)nx2k_mono_ns();
		rel_ns = ts_ns - now;
		if (rel_ns <= 0)
			return 0;
	} else {
		rel_ns = ts_ns;
	}
	if (rel_ns < 1000000LL) /* < 1 ms: faster without park/unpark */
		return 1;
	long pr = nx2_mn_park_sleep(t, nr, rel_ns, rem_ptr, a);
	return (pr == -NX2_ENOSYS) ? 1 : pr;
}

/* A data base asks for one page after the other, in any order. On the console each read from the card costs 0.74 ms,
 * and 19.5 ms for a MiB (runs 0048 and 0049): F-Droid's 71 MiB took 7000 reads with every start. A page that the
 * kernel's cache does not have yet comes with the 256 KiB around it. */
static void fetch_around(long fd, size_t n, long off)
{
	enum { AROUND = 256 << 10 };
	uint64_t part[2] = { (uint64_t)off, n }, pages[5] = { 0 };      /* struct cachestat_range; nr_cache first */
	if (n < 512 || n > AROUND / 4 || off < 0)
		return;
	if (!lkl_syscall(451 /* cachestat */, (long[6]){ fd, (long)part, (long)pages, 0 }) && !pages[0])
		lkl_syscall(213 /* readahead */, (long[6]){ fd, off & -(long)AROUND, AROUND });
}

/* mode 0: share.c parking; mode 1: a thread of a multi-threaded process
 * (bounce buffers, so a fork elsewhere in it can go on meanwhile) */
static long parked_call(struct nx2_thread *t, long nr, long *a, int mode)
{
	struct nx2_proc *p = t->proc;
	int vector = nr == 65;   /* what this call is, not what the program made (parked_whole) */
	long b[6] = { a[0], a[1], a[2], a[3], a[4], a[5] };
	char *buf = NULL;
	size_t n = 0;
	uint64_t ts[2], ts2[2], mask[16], sigarg[2];
	char sets[3][128], ru[144], info[128], sa[128];
	uint32_t salen = 0;
	struct { int32_t fd; int16_t ev, rev; } *pfd = NULL;
	long r;
	struct kiov *iov = NULL;
	struct nx2_proc *owner = nx2_mm_owner(p);
#define IN(dst, src, len) do { if (nx2_range_copy(owner, dst, (uintptr_t)(src), len, 0)) goto fault; } while (0)
#define OUT(dst, src, len) do { if (nx2_range_copy(owner, src, (uintptr_t)(dst), len, 1)) goto fault; } while (0)

	switch (nr) {
	case 63: case 67: case 64: case 68:   /* read/pread64, write/pwrite64 */
		n = part_of(a[0], (size_t)a[2], nr == 64 || nr == 68);
		buf = malloc(n ? n : 1);
		if (!buf)
			return -NX2_ENOMEM;
		if (nr == 64 || nr == 68)
			IN(buf, (void *)a[1], n);
		b[1] = (long)buf;
		b[2] = (long)n;
		break;
	case 65: case 66: {   /* readv, writev: through one buffer */
		long cnt = a[2];
		if (cnt < 0 || cnt > 1024)
			return -NX2_EINVAL;
		iov = calloc(cnt ? (size_t)cnt : 1, sizeof(*iov));
		if (!iov)
			return -NX2_ENOMEM;
		IN(iov, a[1], (size_t)cnt * sizeof(*iov));
		for (long i = 0; i < cnt && n <= WHOLE_MAX; i++)
			n += iov[i].len <= WHOLE_MAX ? iov[i].len : WHOLE_MAX + 1;
		n = part_of(a[0], n, 0);
		buf = malloc(n ? n : 1);
		if (!buf) {
			free(iov);
			return -NX2_ENOMEM;
		}
		if (nr == 66) {
			size_t o = 0;
			for (long i = 0; i < cnt && o < n; i++) {
				size_t l = iov[i].len < n - o ? iov[i].len : n - o;
				IN(buf + o, iov[i].base, l);
				o += l;
			}
		}
		nr = nr == 65 ? 63 : 64;   /* as read/write of the gathered bytes */
		b[1] = (long)buf;
		b[2] = (long)n;
		break;
	}
	case 72: {   /* pselect6(n, in, out, ex, ts, sig) */
		size_t sb = (((size_t)a[0] + 63) / 64) * 8;
		if (a[0] < 0 || sb > sizeof(sets[0]))
			return -NX2_EINVAL;
		for (int i = 0; i < 3; i++)
			if (a[1 + i]) {
				IN(sets[i], (void *)a[1 + i], sb);
				b[1 + i] = (long)sets[i];
			}
		if (a[4]) {
			IN(ts, (void *)a[4], 16);
			b[4] = (long)ts;
		}
		if (a[5]) {
			IN(sigarg, (void *)a[5], 16);
			if (sigarg[0]) {
				IN(mask, (void *)sigarg[0], 8);
				sigarg[0] = (uint64_t)mask;
			}
			b[5] = (long)sigarg;
		}
		break;
	}
	case 73:   /* ppoll(fds, nfds, ts, mask, size) */
		if ((uint64_t)a[1] > 1 << 20)   /* the kernel compares with the limit of descriptors */
			return -NX2_EINVAL;
		pfd = malloc((size_t)a[1] * 8 + 8);
		if (!pfd)
			return -NX2_ENOMEM;
		IN(pfd, (void *)a[0], (size_t)a[1] * 8);
		b[0] = (long)pfd;
		if (a[2]) {
			IN(ts, (void *)a[2], 16);
			b[2] = (long)ts;
		}
		if (a[3]) {
			IN(mask, (void *)a[3], 8);
			b[3] = (long)mask;
		}
		break;
	case 95:   /* waitid(type, id, info, options, ru) */
		if (a[2]) b[2] = (long)info;
		if (a[4]) b[4] = (long)ru;
		break;
	case 260:   /* wait4(pid, status, options, ru) */
		if (a[1]) b[1] = (long)mask;
		if (a[3]) b[3] = (long)ru;
		break;
	case 101:   /* nanosleep(req, rem) */
		IN(ts, (void *)a[0], 16);
		b[0] = (long)ts;
		if (a[1]) b[1] = (long)ts2;
		break;
	case 115:   /* clock_nanosleep(clk, flags, req, rem) */
		IN(ts, (void *)a[2], 16);
		b[2] = (long)ts;
		if (a[3]) b[3] = (long)ts2;
		break;
	case 133:   /* rt_sigsuspend(mask, size) */
		IN(mask, (void *)a[0], 8);
		b[0] = (long)mask;
		break;
	case 22: case 441:   /* epoll_pwait(fd, events, max, timeout, mask, size), epoll_pwait2: timeout = timespec* */
		if (a[2] <= 0 || a[2] > INT32_MAX / 16)
			return -NX2_EINVAL;
		/* Fewer events than there is room for are always right. A server
		 * has room for one per descriptor (Valkey: 10128, and it ended). */
		b[2] = a[2] < 4096 ? a[2] : 4096;
		n = (size_t)b[2] * 16;   /* struct epoll_event on arm64: u32 + u64, 16 bytes */
		buf = malloc(n);
		if (!buf)
			return -NX2_ENOMEM;
		b[1] = (long)buf;
		if (nr == 441 && a[3]) {
			IN(ts, (void *)a[3], 16);
			b[3] = (long)ts;
		}
		if (a[4]) {
			IN(mask, (void *)a[4], 8);
			b[4] = (long)mask;
		}
		break;
	case 206: case 207:   /* sendto/recvfrom(fd, buf, len, flags, addr, addrlen) */
		n = (size_t)a[2] < PARK_MAX ? (size_t)a[2] : PARK_MAX;
		buf = malloc(n ? n : 1);
		if (!buf)
			return -NX2_ENOMEM;
		if (nr == 206 && n && a[1])
			IN(buf, (void *)a[1], n);
		b[1] = (long)buf;
		b[2] = (long)n;
		if (nr == 206 && a[4] && (size_t)a[5] > sizeof(sa)) {
			free(buf);
			return -NX2_EINVAL;
		}
		if (nr == 207 && a[4] && !a[5])
			goto fault;
		if (nr == 206 && a[4] && a[5] > 0) {
			IN(sa, (void *)a[4], (size_t)a[5]);
			b[4] = (long)sa;
		} else if (nr == 207 && a[4] && a[5]) {
			IN(&salen, (void *)a[5], 4);
			if (salen > sizeof(sa))
				salen = sizeof(sa);
			b[4] = (long)sa;
			b[5] = (long)&salen;
		}
		break;
	}

	if (mode == 0) {
		nx2_share_park(p);
		if (nr == 67)
			fetch_around(b[0], n, b[3]);
		r = lkl_syscall(nr, b);
		nx2_share_unpark(p);
	} else {
		__atomic_store_n(&t->qstate, Q_SAFE, __ATOMIC_RELEASE);
		if (nr == 67)
			fetch_around(b[0], n, b[3]);
		r = lkl_syscall(nr, b);
		__atomic_store_n(&t->qstate, Q_UNSAFE, __ATOMIC_SEQ_CST);
		gate(t);   /* the memory is the process's own again before the copy back */
	}

	switch (nr) {
	case 63: case 67:
		if (r > 0) {
			if (vector) {   /* readv: scatter */
				size_t o = 0;
				for (long i = 0; i < a[2] && o < (size_t)r; i++) {
					size_t l = iov[i].len < (size_t)r - o ? iov[i].len : (size_t)r - o;
					OUT(iov[i].base, buf + o, l);
					o += l;
				}
			} else {
				OUT((void *)a[1], buf, (size_t)r);
			}
		}
		break;
	case 72:
		if (r >= 0)
			for (int i = 0; i < 3; i++)
				if (a[1 + i])
					OUT((void *)a[1 + i], sets[i], (size_t)((a[0] + 63) / 64) * 8);
		if (a[4])
			OUT((void *)a[4], ts, 16);
		break;
	case 73:
		if (r >= 0)
			OUT((void *)a[0], pfd, (size_t)a[1] * 8);
		if (a[2])
			OUT((void *)a[2], ts, 16);
		break;
	case 95:
		if (r == 0) {
			if (a[2]) OUT((void *)a[2], info, sizeof(info));
			if (a[4]) OUT((void *)a[4], ru, sizeof(ru));
		}
		break;
	case 260:
		if (r > 0) {
			if (a[1]) OUT((void *)a[1], mask, 4);
			if (a[3]) OUT((void *)a[3], ru, sizeof(ru));
		}
		break;
	case 101:
		if (r == -NX2_EINTR && a[1]) OUT((void *)a[1], ts2, 16);
		break;
	case 115:
		if (r == -NX2_EINTR && a[3]) OUT((void *)a[3], ts2, 16);
		break;
	case 22: case 441:
		if (r > 0)
			OUT((void *)a[1], buf, (size_t)r * 16);
		break;
	case 207:
		if (r > 0 && a[1]) {
			size_t cp = (size_t)r < n ? (size_t)r : n;
			OUT((void *)a[1], buf, cp);
		}
		if (r >= 0 && a[4] && a[5]) {
			uint32_t orig = 0;
			IN(&orig, (void *)a[5], 4);
			uint32_t cp = salen < orig ? salen : orig;
			if (cp > sizeof(sa))
				cp = sizeof(sa);
			OUT((void *)a[4], sa, cp);
			OUT((void *)a[5], &salen, 4);
		}
		break;
	}
	goto done;
fault:
	r = -NX2_EFAULT;
done:
#undef IN
#undef OUT
	free(iov);
	free(buf);
	free(pfd);
	return r;
}

/* A service that reads files of strangers forbids itself most system calls
 * first (libminijail), and ends if it cannot. The kernel's filters would do
 * nothing here: programs come to this file, not to the kernel's entry, and one
 * address space holds them all. So it goes on without, and the log says so. */
static int filters_itself(const struct nx2_thread *t, long nr, const long *a)
{
	static uint8_t told;
	if (!(nr == 167 && a[0] == 22 && a[1] == 2) && !(nr == 277 && a[0] == 1))   /* PR_SET_SECCOMP, SECCOMP_SET_MODE_FILTER */
		return 0;
	if (!__atomic_exchange_n(&told, 1, __ATOMIC_RELAXED))
		NX2_LOGW(SYS, 9012, "pid %d %s wants a filter for its system calls: accepted, not enforced", t->proc->pid, t->proc->exe);
	return 1;
}

static int regular_file(long fd)
{
	struct lkl_stat st;
	return !lkl_sys_fstat((unsigned)fd, &st) && (st.st_mode & 0170000) == 0100000;
}

static void lkl_chunk_yield(unsigned int chunk_idx)
{
	/* Waiters on LKL's CPU semaphore need time to wake from Horizon's arbiter
	 * and acquire lkl_cpu before we re-enter pread; bare yield(0) can let the
	 * same core steal lkl_cpu back immediately across hundreds of chunks. */
	if (nx2k_cpu_contended()) {
		nx2h_thread_settle();
		nx2p_fiber_sleep(200000ULL);
	} else if ((chunk_idx & 7u) == 0u) {
		nx2h_thread_settle();
		nx2p_fiber_sleep(100000ULL);
	} else {
		nx2h_yield();
	}
}

/* A regular file gives and takes all that was asked for, and programs count
 * on it (a database that writes 1 MiB). parked_call moves PARK_MAX at most:
 * go on until the rest is done, or an end or error comes. */
static long parked_whole(struct nx2_thread *t, long nr, long *a, int mode)
{
	long done = parked_call(t, nr, a, mode);
	if (done != PARK_MAX)
		return done;
	unsigned int chunks = 1;
	if (nr == 63 || nr == 64 || nr == 67 || nr == 68) {
		if (a[2] <= done || !regular_file(a[0]))
			return done;
		while (done < a[2]) {
			lkl_chunk_yield(chunks++);
			long b[6] = { a[0], a[1] + done, a[2] - done, a[3] + done, a[4], a[5] };
			long r = parked_call(t, nr, b, mode);
			if (r <= 0)
				break;
			done += r;
		}
	} else if ((nr == 65 || nr == 66) && regular_file(a[0])) {
		struct kiov item;
		size_t skip = (size_t)done;
		for (long i = 0; i < a[2]; i++) {
			if (nx2_range_copy(nx2_mm_owner(t->proc), &item, (uint64_t)a[1] + i * sizeof(item), sizeof(item), 0))
				return done;
			if (skip >= item.len) {
				skip -= item.len;
				continue;
			}
			while (skip < item.len) {
				lkl_chunk_yield(chunks++);
				long b[6] = { a[0], (long)((char *)item.base + skip), (long)(item.len - skip), 0, 0, 0 };
				long r = parked_call(t, nr == 65 ? 63 : 64, b, mode);
				if (r <= 0)
					return done;
				done += r;
				skip += (size_t)r;
			}
			skip = 0;
		}
	}
	return done;
}

/* One ioctl of binder hands over what a thread says, for which the kernel reads
 * the arguments in its memory, and then waits for what others say - a server's
 * thread without end. Here it is done in two halves: the first while the memory
 * is certainly the process's own, the second into a buffer of ours, so that
 * another thread can fork meanwhile: vold and installd start programs while
 * their binder threads wait. The driver does one after the other anyway. */
#define BINDER_WRITE_READ 0xc0306201u
struct binder_io { uint64_t write_size, write_consumed, write_buffer, read_size, read_consumed, read_buffer; };

static long binder_call(struct nx2_thread *t, long *a, int mode)
{
	enum { MOST = 65536, NOOP = 0x720c /* BR_NOOP */ };
	struct nx2_proc *owner = nx2_mm_owner(t->proc);
	struct binder_io w, k;
	const uint64_t at = (uint64_t)a[2];
	uint32_t first = 0;
	char small[1024], *buf = small;
	long r;
	if (nx2_range_copy(owner, &w, at, sizeof(w), 0))
		return -NX2_EFAULT;
	if (!w.read_size || w.read_consumed >= w.read_size)
		return nx2_range_syscall(owner, 29, a);   /* never waits */
	if (w.write_size > w.write_consumed) {
		k = w;
		k.read_size = k.read_consumed = 0;
		if (nx2_range_copy(owner, &k, at, sizeof(k), 1))
			return -NX2_EFAULT;
		r = nx2_range_syscall(owner, 29, a);
		if (nx2_range_copy(owner, &k, at, sizeof(k), 0))
			return -NX2_EFAULT;
		w.write_consumed = k.write_consumed;
		if (r < 0)
			w.read_consumed = 0;   /* as the driver leaves it */
		/* A thread's first call does not wait: the driver lets it come back
		 * once (looper_need_return), and the half above has used that up. */
		const uint64_t bit = 1ULL << (a[0] & 63);
		const int fresh = r >= 0 && !(t->binder_known & bit) && !w.read_consumed && w.read_size >= 4;
		t->binder_known |= bit;
		if (fresh) {
			const uint32_t noop = NOOP;
			if (nx2_range_copy(owner, (void *)&noop, w.read_buffer, 4, 1))
				r = -NX2_EFAULT;
			else
				w.read_consumed = 4;
		}
		if (nx2_range_copy(owner, &w, at, sizeof(w), 1))
			return -NX2_EFAULT;
		if (r < 0 || fresh)
			return r;
	}
	t->binder_known |= 1ULL << (a[0] & 63);
	k = w;
	k.write_size = k.write_consumed = k.write_buffer = 0;
	k.read_size = w.read_size - w.read_consumed > MOST ? w.read_consumed + MOST : w.read_size;
	/* The driver puts BR_SPAWN_LOOPER over the first word, wherever the reading
	 * begins: it has to be there before and to go back afterwards. */
	if (w.read_consumed >= 4 && nx2_range_copy(owner, &first, w.read_buffer, 4, 0))
		return -NX2_EFAULT;
	if (k.read_size > sizeof(small) && !(buf = malloc(k.read_size)))
		return -NX2_ENOMEM;
	memcpy(buf, &first, k.read_size < 4 ? k.read_size : 4);
	k.read_buffer = (uint64_t)buf;
	long b[6] = { a[0], a[1], (long)&k, 0, 0, 0 };
	if (mode == 0) {
		nx2_share_park(t->proc);
		r = lkl_syscall(29, b);
		nx2_share_unpark(t->proc);
	} else {
		__atomic_store_n(&t->qstate, Q_SAFE, __ATOMIC_RELEASE);
		r = lkl_syscall(29, b);
		__atomic_store_n(&t->qstate, Q_UNSAFE, __ATOMIC_SEQ_CST);
		gate(t);   /* the memory is the process's own again */
	}
	owner = nx2_mm_owner(t->proc);   /* the parent we borrow from can have changed its program meanwhile */
	const uint64_t from = w.read_consumed, to = k.read_consumed <= k.read_size ? k.read_consumed : k.read_size;
	w.read_consumed = to;
	if ((to > from && nx2_range_copy(owner, buf + from, w.read_buffer + from, to - from, 1)) ||
	    (from >= 4 && memcmp(buf, &first, 4) && nx2_range_copy(owner, buf, w.read_buffer, 4, 1)) ||
	    nx2_range_copy(owner, &w, at, sizeof(w), 1))
		r = -NX2_EFAULT;
	if (buf != small)
		free(buf);
	return r;
}

long nx2_lkl_pread_chunked(int fd, void *buf, uint64_t len, uint64_t off)
{
	uint64_t done = 0;
	unsigned int chunks = 0;
	int eintr = 0;
	while (done < len) {
		uint64_t chunk = len - done;
		if (chunk > (256ULL << 10))
			chunk = 256ULL << 10;
		long r = lkl_sys_pread64(fd, (char *)buf + done, chunk, off + done);
		if (r == -LKL_EINTR) {
			/* Pending SIGKILL makes pread return -EINTR forever; exit promptly
			 * instead of spinning under the caller's mm lock. */
			if (++eintr >= 4)
				return r;
			lkl_chunk_yield(++chunks);
			continue;
		}
		eintr = 0;
		if (r < 0)
			return r;
		if (r == 0)
			break;
		done += (uint64_t)r;
		if (done < len)
			lkl_chunk_yield(++chunks);
	}
	return (long)done;
}

/* A thread may give back the stack it stands on when all it does afterwards is
 * exit: bionic's _exit_with_stack_teardown(), musl's __unmapself(). The way
 * back into the guest needs room for two registers on that stack, so this
 * memory goes when the thread is gone. */
static long munmap_call(struct nx2_thread *t, uint64_t at, uint64_t len)
{
	uint64_t room = t->f.sp - 16, end = at + len;
	if (!len || end < at || room >= end || t->f.sp <= at || (at & 4095))
		return nx2_mm_munmap(nx2_mm_owner(t->proc), at, len);
	if (t->late_unmap_len && (t->late_unmap != at || t->late_unmap_len != len))
		NX2_LOGW(MEM, 7050, "pid %d tid %d gave back its stack twice, %#llx stays", t->proc->pid, t->tid, (unsigned long long)t->late_unmap);
	t->late_unmap = at;
	t->late_unmap_len = len;
	return 0;
}

/* /proc/<pid>/exe, self and thread-self: path becomes the file the process
 * runs. The kernel has no such link, since the memory of programs is ours. */
static int own_exe(struct nx2_thread *t, char *path, size_t n)
{
	if (strncmp(path, "/proc/", 6))
		return 0;
	const char *p = path + 6;
	int pid = 0;
	if (!strncmp(p, "self/", 5)) {
		p += 5;
	} else if (!strncmp(p, "thread-self/", 12)) {
		p += 12;
	} else {
		while (*p >= '0' && *p <= '9' && pid < 100000000)
			pid = pid * 10 + (*p++ - '0');
		if (!pid || *p++ != '/')
			return 0;
	}
	if (strcmp(p, "exe"))
		return 0;
	if (pid && pid != t->proc->vpid)
		return nx2_proc_exe(global_pid(pid), path, n);
	snprintf(path, n, "%s", t->proc->exe);
	return 1;
}

/* Only this local snapshot and translated open_how are trusted host
 * inputs. A failed transfer must never fall back to an unchecked call. */
static long forward_path(struct nx2_thread *t, long nr, long *args)
{
	struct nx2_proc *owner = nx2_mm_owner(t->proc);
	struct { uint64_t how[3]; char path[4096]; } input = {0};
	long a[6];
	memcpy(a, args, sizeof(a));
	if (!a[1])   /* newfstatat, statx: a descriptor alone is allowed with AT_EMPTY_PATH */
		return nx2_range_syscall(owner, nr, a);
	long rc = nx2_range_string(owner, input.path, a[1], sizeof(input.path));
	if (rc)
		return rc;
	a[1] = (long)input.path;
	if (own_exe(t, input.path, sizeof(input.path)) && nr == SYS_readlinkat) {
		size_t n = strlen(input.path);
		if (a[3] <= 0)
			return -NX2_EINVAL;
		if (n > (size_t)a[3])
			n = (size_t)a[3];
		return nx2_range_copy(owner, input.path, a[2], n, 1) ? -NX2_EFAULT : (long)n;
	}
	if (nr == SYS_openat) {
		static const char cpu_dir[] = "/sys/devices/system/cpu/";
		const size_t prefix = sizeof(cpu_dir) - 1;
		/* Read only. O_DIRECTORY and O_PATH use the normal VFS. */
		const int readable = !(a[2] & (3 | 0x4000 | 0x200000));
		if (readable && !strcmp(input.path, "/proc/cpuinfo"))
			return open_cpuinfo(t, a[2]);
		if (readable && !strncmp(input.path, cpu_dir, prefix) &&
		    (!strcmp(input.path + prefix, "online") || !strcmp(input.path + prefix, "possible") || !strcmp(input.path + prefix, "present"))) {
			char *list = malloc(16);
			if (!list)
				return -NX2_ENOMEM;
			int n = guest_cores(t);
			int len = n == 1 ? snprintf(list, 16, "0\n") : snprintf(list, 16, "0-%d\n", n - 1);
			return text_file("cpulist", list, len, a[2]);
		}
		rc = open_proc_memory(t, a);
		if (rc == 1)
			rc = open_proc_meminfo(a);
		if (rc != 1)
			return rc;
		a[2] = oflags_to_kernel(a[2]);
	}
	if (nr == SYS_openat2) {
		size_t len = (size_t)a[3] < sizeof(input.how) ? (size_t)a[3] : sizeof(input.how);
		if (nx2_range_copy(owner, input.how, a[2], len, 0))
			return -NX2_EFAULT;
		input.how[0] = oflags_to_kernel(input.how[0]);
		a[2] = (long)input.how;
		a[3] = sizeof(input.how);
	}
	return nx2_range_syscall_input(owner, nr, a, &input, sizeof(input));
}

long nx2_sys_redo(struct nx2_thread *t, long nr, long *args)
{
	switch (nr) {
	case 48: case 56: case 78: case 79: case 291: case 437: case 439:
		return forward_path(t, nr, args);
	case SYS_clone:   /* the kernel makes no task while a signal waits (copy_process) */
		return nx2_sys_clone(t, args);
	}
	if (parks(nr) && t->proc->share && t->proc->nthreads <= 1 && nx2_share_active(t->proc))
		return parked_whole(t, nr, args, 0);
	if (parks(nr) && t->proc->nthreads > 1)
		return parked_whole(t, nr, args, 1);
	return nx2_range_syscall(nx2_mm_owner(t->proc), nr, args);
}

int (*nx2_make_room)(int pid, uint64_t bytes);

/* Who wants very much memory at once? Here it is memory at once, not only when it is used. */
static void say_large(struct nx2_thread *t, long nr, const long *a, long r)
{
	static int said;
	const int writable = nr == SYS_mmap ? (a[2] & 2) && (a[3] & 0x20 /* ANONYMOUS */) : nr == SYS_mprotect && (a[2] & 2);
	if (!writable || __atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) >= 12)
		return;
	NX2_LOGW(MEM, 3097, "pid %d (%s) wants %ld MiB at once (%s): %#lx", t->proc->pid, t->proc->exe, a[1] >> 20,
		 nr == SYS_mmap ? "mmap" : "mprotect", r);
	nx2_say_calls(t, t->f.x[30] & 0x0000ffffffffffffULL, 10);
}

/* mmap, mprotect and mremap; without memory they have changed nothing and can be made again (room.h) */
static long memory_call(struct nx2_thread *t, long nr, const long *a)
{
	struct nx2_proc *o = nx2_mm_owner(t->proc);
	const uint64_t caller = t->f.x[30] >= 4 ? t->f.x[30] - 4 : 0;
	for (int tries = 0;; tries++) {
		long r = nr == SYS_mmap ? nx2_mm_mmap_from(o, (uint64_t)a[0], (uint64_t)a[1], (int)a[2], (int)a[3],
							   (int)a[4], (uint64_t)a[5], caller) :
			 nr == SYS_mremap ? nx2_mm_mremap(o, (uint64_t)a[0], (uint64_t)a[1], (uint64_t)a[2], (int)a[3], (uint64_t)a[4]) :
					    nx2_mm_mprotect(o, (uint64_t)a[0], (uint64_t)a[1], (int)a[2]);
		if (__builtin_expect((unsigned long)a[1] >= 64UL << 20, 0) && nr != SYS_mremap && !tries)
			say_large(t, nr, a, r);
		int (*const room)(int, uint64_t) = __atomic_load_n(&nx2_make_room, __ATOMIC_ACQUIRE);
		if (__builtin_expect(r != -NX2_ENOMEM, 1) || !room || tries == 6)
			return r;
		const int reserves = nr == SYS_mmap && !(a[2] & 7) && (a[3] & 0x20 /* ANONYMOUS */);
		const int what = room(o->pid, (uint64_t)a[nr == SYS_mremap ? 2 : 1] | (reserves ? NX2_ROOM_ADDRESSES : 0));
		if (what == NX2_ROOM_END) {
			NX2_LOGW(MEM, 3095, "pid %d (%s) is ended: no memory for %llu KiB more, and nobody else can go", o->pid, o->exe,
				 (unsigned long long)a[nr == SYS_mremap ? 2 : 1] >> 10);
			nx2_proc_exit(t, 9);
		}
		if (what != NX2_ROOM_AGAIN)
			return r;
	}
}

/* Calls that end with ENOSPC when the disk is full, and have done nothing
 * then: with a part written they return how much. */
static int fills_disk(long nr)
{
	switch (nr) {
	case 5: case 6: case 7:                                 /* setxattr lsetxattr fsetxattr */
	case 33: case 34: case 36: case 37: case 38: case 276:  /* mknodat mkdirat symlinkat linkat renameat renameat2 */
	case 47: case 56:                                       /* fallocate openat */
	case 64: case 66: case 68: case 70: case 287:           /* write writev pwrite64 pwritev pwritev2 */
	case 71: case 76: case 285:                             /* sendfile splice copy_file_range */
		return 1;
	}
	return 0;
}

/* The disk grows ahead of the programs (kernel/grow.c). One that was faster
 * waits here for the next piece, as for a slow disk, and tries again. */
static long with_more_disk(struct nx2_thread *t, long nr, long *a)
{
	long r = -LKL_ENOSPC;
	for (int same = 0; r == -LKL_ENOSPC && same < 2;) {
		__atomic_store_n(&t->qstate, Q_SAFE, __ATOMIC_RELEASE);
		int more = nx2k_disk_need(nr == 47 && a[3] > 0 ? (uint64_t)a[3] : 0);
		__atomic_store_n(&t->qstate, Q_UNSAFE, __ATOMIC_SEQ_CST);
		gate(t);
		if (!more || t->proc->dying)
			break;
		same = more == 1 ? same + 1 : 0;
		r = nx2_sys_redo(t, nr, a);
	}
	return r;
}

/* The pointers the runtime follows itself, in the calls it answers without the
 * kernel. All others are looked at where they are copied. */
static int own_pointers_ok(struct nx2_proc *o, long nr, const long *a)
{
#define OK(p, n, w) (!(p) || nx2_range_ok(o, (uint64_t)(p), n, w) == (n))
	switch (nr) {
	case SYS_futex:
		switch (a[1] & 127) {
		case 0: case 9:   /* WAIT, WAIT_BITSET */
			return a[0] && OK(a[0], 4, 0) && OK(a[3], 16, 0);
		case 4:           /* CMP_REQUEUE */
			return a[0] && OK(a[0], 4, 0);
		case 5:           /* WAKE_OP */
			return a[4] && OK(a[4], 4, 1);
		}
		return 1;   /* a wake may come after the memory is gone */
	case SYS_clone:
		return (!(a[0] & 0x00100000 /* PARENT_SETTID */) || OK(a[2], 4, 1)) &&
		       (!(a[0] & 0x01000000 /* CHILD_SETTID */) || OK(a[4], 4, 1));
	case SYS_execve:
		return nx2_range_string_ok(o, (uint64_t)a[0]) && nx2_range_vector_ok(o, (uint64_t)a[1]) && nx2_range_vector_ok(o, (uint64_t)a[2]);
	case 281:   /* execveat */
		return nx2_range_string_ok(o, (uint64_t)a[1]) && nx2_range_vector_ok(o, (uint64_t)a[2]) && nx2_range_vector_ok(o, (uint64_t)a[3]);
	case 134:   /* rt_sigaction */
		return OK(a[1], 32, 0) && OK(a[2], 32, 1);
	case 132:   /* sigaltstack */
		return OK(a[0], 24, 0) && OK(a[1], 24, 1);
	case 195:   /* shmctl: SET; STAT, SHM_STAT, SHM_STAT_ANY; INFO; SHM_INFO */
		return a[1] == 1 ? OK(a[2], 112, 0) : a[1] == 2 || a[1] == 13 || a[1] == 15 ? OK(a[2], 112, 1) :
		       a[1] == 3 ? OK(a[2], 72, 1) : a[1] == 14 ? OK(a[2], 48, 1) : 1;
	}
	return 1;
#undef OK
}

/* the descriptor whose file the kernel reads for this call, or -1 */
static int reads_from(long nr, const long *a)
{
	switch (nr) {
	case 63: case 65: case 67: case 69: case 286:           /* read readv pread64 preadv preadv2 */
	case 76: case 285:                                      /* splice copy_file_range */
		return (int)a[0];
	case 71:                                                /* sendfile */
		return (int)a[1];
	}
	return -1;
}

struct nx2_thread *nx2_dispatch(struct nx2_thread *t)
{
	struct nx2_frame *f = &t->f;
	uint32_t mark;
	gate(t);   /* a fork elsewhere in this process: wait before touching memory */
	__atomic_store_n(&t->qstate, Q_UNSAFE, __ATOMIC_RELEASE);
	memcpy(&mark, (void *)(f->resume + 8), 4);   /* V+20 relative to resume V+12 */
	t->frame_replaced = 0;
	if (mark != NX2_SYS_TRAP_MARK) {
		/* a trapping instruction: pc stays on it, as Linux reports it */
		f->pc = site_pc(f);
		int sig = (mark & 0xffe0001fu) == 0xd4200000u ? 5 /* SIGTRAP */ : 4 /* SIGILL */;
		(void)trap_name;
		nx2_signal_trap(t, sig, f->pc, mark);
		long none[6] = { 0 };
		long r0 = nx2_signal_after(t, -1, none, (long)f->x[0]);
		if (!t->frame_replaced)
			f->x[0] = (uint64_t)r0;
		__atomic_store_n(&t->qstate, Q_USER, __ATOMIC_RELEASE);
		return t;
	}
	f->pc = site_pc(f);
	long nr = (long)f->x[8];
	long a[6] = { (long)f->x[0], (long)f->x[1], (long)f->x[2], (long)f->x[3], (long)f->x[4], (long)f->x[5] };
	long r;
	uint64_t since = nx2h_monotonic_ns();
	__atomic_store_n(&t->call_since, since, __ATOMIC_RELAXED);
	t->cur_nr = nr;
	t->syscalls++;
	if (__builtin_expect(nx2h_fatal_requested(), 0))
		nx2h_yield();   /* does not return: a busy program may never wait */
	t->trace.sys_nr = nr;
	t->trace.sys_pc = f->pc - 4;
	if (__builtin_expect(nx2flight_verbose, 0)) {
		nx2flight(NX2F_FROM, t->tid, f->x[30]);
		if (nr == 29)   /* ioctl */
			nx2flight(NX2F_IOCTL, t->tid, (uint64_t)a[0] << 32 | (uint32_t)a[1]);
		nx2flight(NX2F_SYS, t->tid, (uint64_t)nr);
	}
	int vm_call = nr == SYS_mmap || nr == SYS_munmap || nr == SYS_mprotect ||
		      nr == SYS_pkey_mprotect || nr == SYS_madvise || nr == SYS_mremap;
	if (vm_call) {
		struct nx2h_trace *v = &t->trace;
		v->vm_nr = nr;
		v->vm_pc = v->sys_pc;
		v->addr = a[0];
		v->len = a[1];
		v->arg = nr == SYS_munmap ? 0 : a[2];
		v->vm_result = INT64_MIN;   /* no result yet */
		if (__builtin_expect(nx2flight_verbose, 0)) {
			nx2flight(NX2F_VM_PC, t->tid, v->vm_pc);
			nx2flight(NX2F_VM_ADDR, t->tid, v->addr);
			nx2flight(NX2F_VM_LEN, t->tid, v->len);
			nx2flight(NX2F_VM_ARG, t->tid, v->arg);
		}
	}
	if (nr == SYS_nanosleep || nr == SYS_clock_nanosleep) {
		long sr = mn_try_sleep(t, nr, a);
		if (sr != 1) {
			r = sr;
			goto done;
		}
	}
	if (__builtin_expect(__atomic_load_n(&nx2_mm_strays, __ATOMIC_RELAXED), 0))
		nx2_mm_settle(reads_from(nr, a));
	if (parks(nr) && t->proc->share && t->proc->nthreads <= 1 && nx2_share_active(t->proc)) {
		r = parked_whole(t, nr, a, 0);
		goto done;
	}
	if (parks(nr) && t->proc->nthreads > 1) {
		r = parked_whole(t, nr, a, 1);
		goto done;
	}
	if (nr == SYS_ioctl && (uint32_t)a[1] == BINDER_WRITE_READ &&
	    (t->proc->nthreads > 1 || (t->proc->share && nx2_share_active(t->proc)))) {
		r = binder_call(t, a, t->proc->nthreads > 1);
		goto done;
	}
	if (nr == SYS_futex && ((a[1] & 127) == 0 || (a[1] & 127) == 9))
		__atomic_store_n(&t->qstate, Q_SAFE, __ATOMIC_RELEASE);   /* a wait writes no guest memory */
	if (path_syscall_bad(nr, a)) {
		r = -LKL_EFAULT;
		goto done;
	}
	struct nx2_proc *owner = nx2_mm_owner(t->proc);
	if (!own_pointers_ok(owner, nr, a)) {
		r = -NX2_EFAULT;
		goto done;
	}
	if (filters_itself(t, nr, a)) {
		r = 0;
		goto done;
	}
	switch (nr) {
	case 244 ... 259:   /* the kernel's internal NX2Linux calls are not the guest's */
		r = -NX2_ENOSYS;
		break;
	case NX2_SYS_MOZ_ABORT: {
		char obj[160];
		uint64_t off;
		nx2_mm_describe_pc(t->proc, f->x[30] - 4, obj, sizeof(obj), &off);
		char trace[384];
		nx2h_trace_format(trace, sizeof(trace), &t->trace);
		NX2_LOGE(CRASH, 9011, "abort() from %s+%#llx sig=6 lr=%#llx %s", obj, (unsigned long long)off,
			 (unsigned long long)f->x[30], trace);
		nx2diag_flush(1);
		t->cur_nr = -1;
		nx2_proc_exit(t, 6);   /* SIGABRT, never return to the recursive call */
	}
	case NX2_SYS_MOZ_PUTENV_LO ... NX2_SYS_MOZ_PUTENV_HI: {
		static struct nx2_mutex moz_env_lock;
		struct nx2_proc *o = nx2_mm_owner(t->proc);
		const unsigned rd = (unsigned)(nr - 0x4e40L);
		const char *s = (const char *)(uintptr_t)f->x[0];
		f->x[rd] = f->x[0];
		if (!s) {
			r = 0;
			break;
		}
		const size_t slen = strlen(s);
		const int is_prefs = !strncmp(s, "MOZ_DEFAULT_PREFS=", 18);
		const size_t plen = is_prefs ? strlen(nx2_gecko_default_prefs) : 0;
		const size_t extra = is_prefs ? 1 + plen : 0;
		const size_t need = slen + extra + 1;
		const size_t align = (need + 7) & ~(size_t)7;
		nx2_mutex_lock(&moz_env_lock);
		if (!o->env_buf || align > o->env_cap - o->env_used) {
			const uint64_t cap = align > 16384 ? ((align + 4095) & ~(uint64_t)4095) : 16384;
			long m = nx2_mm_mmap(o, 0, cap, 3 /* RW */, 0x22 /* PRIVATE|ANON */, -1, 0);
			if (m < 0) {
				nx2_mutex_unlock(&moz_env_lock);
				r = 0;
				break;
			}
			o->env_buf = (uint64_t)m;
			o->env_cap = (uint32_t)cap;
			o->env_used = 0;
		}
		char *dst = (char *)(uintptr_t)(o->env_buf + o->env_used);
		o->env_used += (uint32_t)align;
		nx2_mutex_unlock(&moz_env_lock);
		memcpy(dst, s, slen);
		if (is_prefs) {
			dst[slen] = '\n';
			memcpy(dst + slen + 1, nx2_gecko_default_prefs, plen + 1);
			NX2_LOGI(ELF, 6030, "pid %d: appended browser defaults to MOZ_DEFAULT_PREFS (%zu + %zu B)",
				 o->pid, slen, extra);
		} else {
			dst[slen] = 0;
		}
		r = (long)(uintptr_t)dst;
		break;
	}
	case NX2_SYS_NURSERY_RESERVE: r = nx2_mm_nursery_reserve(nx2_mm_owner(t->proc)); break;
	case NX2_SYS_GC_COMMIT: r = nx2_mm_gc_commit(nx2_mm_owner(t->proc), a[0], a[1]); break;
	case SYS_mmap: case SYS_mprotect: case SYS_pkey_mprotect: case SYS_mremap:
		r = memory_call(t, nr, a);
		break;
	case 195: r = nx2_mm_shmctl((int)a[0], (int)a[1], (void *)a[2]); break;
	case 196: r = nx2_mm_shmat(nx2_mm_owner(t->proc), (int)a[0], (uint64_t)a[1], (int)a[2]); break;
	case 197: r = nx2_mm_shmdt(nx2_mm_owner(t->proc), (uint64_t)a[0]); break;
	case SYS_munmap: r = munmap_call(t, (uint64_t)a[0], (uint64_t)a[1]); break;
	case SYS_brk: r = nx2_mm_brk(nx2_mm_owner(t->proc), (uint64_t)a[0]); break;
	case SYS_madvise: r = nx2_mm_madvise(nx2_mm_owner(t->proc), (uint64_t)a[0], (uint64_t)a[1], (int)a[2]); break;
	case SYS_msync: r = nx2_mm_msync(nx2_mm_owner(t->proc), (uint64_t)a[0], (uint64_t)a[1], (int)a[2]); break;
	case SYS_mlock: case SYS_munlock: case SYS_mlockall: case SYS_munlockall:
		r = 0;   /* no swap, no page cache behind private copies */
		break;
	case SYS_mincore: r = -NX2_ENOSYS; break;
	case SYS_futex:
		r = nx2_futex(t, (uint32_t *)a[0], (int)a[1], (uint32_t)a[2], (uint64_t)a[3], (uint32_t *)a[4], (uint32_t)a[5]);
		break;
	case SYS_set_tid_address:
		t->clear_child_tid = (uint64_t)a[0];
		r = t->vtid;
		break;
	case SYS_set_robust_list: r = 0; break;   /* recorded nowhere: threads die only by exit */
	case SYS_rseq: case SYS_membarrier: case SYS_clone3:
		r = -NX2_ENOSYS;   /* glibc falls back (clone3 -> clone) */
		break;
	case SYS_clone: r = nx2_sys_clone(t, a); break;
	case SYS_exit:
		if (traced(t))
			NX2_LOGI(SYS, 9100, "pid %d tid %d exit(%ld)", t->proc->pid, t->tid, a[0]);
		t->cur_nr = -1;
		if (t->proc->nthreads <= 1)
			nx2_proc_exit(t, (int)((a[0] & 0xff) << 8));
		nx2_thread_exit(t, (int)(a[0] & 0xff));
		r = 0;
		break;
	case SYS_exit_group:
		if (traced(t))
			NX2_LOGI(SYS, 9100, "pid %d tid %d exit_group(%ld)", t->proc->pid, t->tid, a[0]);
		t->cur_nr = -1;
		nx2_proc_exit(t, (int)((a[0] & 0xff) << 8));
		r = 0;
		break;
	case 134: r = nx2_sys_rt_sigaction(t, a); break;
	case 132: r = nx2_sys_sigaltstack(t, a); break;
	case SYS_clock_gettime: case SYS_clock_getres: case SYS_gettimeofday: {
		uint64_t ts[2] = { 0, 1 };
		long ptr = nr == SYS_gettimeofday ? a[0] : a[1];
		r = nr == SYS_clock_getres ? 0 : now_time(nr == SYS_gettimeofday ? 0 : (int)a[0], ts);
		if (nr == SYS_gettimeofday)
			ts[1] /= 1000;
		if (!r && (ptr || nr == SYS_clock_gettime))
			r = nx2_range_copy(owner, ts, ptr, sizeof(ts), 1);
		break;
	}
	case SYS_sched_yield: nx2h_yield(); r = 0; break;
	case SYS_sched_getaffinity: r = sched_affinity(t, a); break;
	case SYS_sched_setaffinity: r = 0; break;
	case SYS_getcpu: {
		uint32_t cpu = 0;
		r = a[0] ? nx2_range_copy(owner, &cpu, a[0], sizeof(cpu), 1) : 0;
		if (!r && a[1])
			r = nx2_range_copy(owner, &cpu, a[1], sizeof(cpu), 1);
		break;
	}
	case SYS_getrandom: {
		unsigned char bytes[256];
		r = 0;
		size_t count = (size_t)a[1] < INT32_MAX ? (size_t)a[1] : INT32_MAX;
		while ((size_t)r < count) {
			size_t len = count - r < sizeof(bytes) ? count - r : sizeof(bytes);
			nx2h_random(bytes, len);
			if (nx2_range_copy(owner, bytes, (uint64_t)a[0] + r, len, 1)) {
				if (!r)
					r = -NX2_EFAULT;
				break;
			}
			r += len;
		}
		break;
	}
	case SYS_uname: r = do_uname(t, a); break;
	case SYS_readlinkat: case SYS_openat: case SYS_openat2: case 48: case 79: case 291: case 439:
		r = forward_path(t, nr, a);
		break;
	case SYS_open_by_handle_at:
		a[2] = oflags_to_kernel(a[2]);
		r = nx2_range_syscall(owner, nr, a);
		break;
	case SYS_fcntl:
		if (a[1] == 4)   /* F_SETFL */
			a[2] = oflags_to_kernel(a[2]);
		r = nx2_range_syscall(owner, nr, a);
		if (a[1] == 3 && r >= 0)   /* F_GETFL */
			r = oflags_to_guest(r);
		break;
	case 425: case 426: case 427:   /* io_uring_setup, _enter, _register */
		/* The kernel has it, but its rings are memory that program and
		 * kernel share, and there is no way to map that here. libuv
		 * (CMake, Node.js) found zeros in them and gave up. Without the
		 * calls it uses epoll, as on older kernels. */
		r = -NX2_ENOSYS;
		break;
	case 43: case 44:   /* statfs, fstatfs: what the disk can still grow is free space, too */
		r = nx2_range_syscall(owner, nr, a);
		if (!r && a[1]) {
			struct lkl_statfs st;
			r = nx2_range_copy(owner, &st, a[1], sizeof(st), 0);
			if (!r) {
				nx2k_disk_statfs(&st);
				r = nx2_range_copy(owner, &st, a[1], sizeof(st), 1);
			}
		}
		break;
	case SYS_execve:
		r = nx2_sys_execve(t, (const char *)a[0], (char *const *)a[1], (char *const *)a[2]);
		break;
	case SYS_execveat:
		if (a[0] == -100 && a[4] == 0)   /* AT_FDCWD, no flags */
			r = nx2_sys_execve(t, (const char *)a[1], (char *const *)a[2], (char *const *)a[3]);
		else
			r = -NX2_ENOSYS;
		break;
	case SYS_rt_sigreturn:
		r = nx2_sys_rt_sigreturn(t);
		break;
	case SYS_reboot: {
		/* init's last word. In a pid namespace Linux ends its first process, and
		 * the parent learns the command from the signal: SIGHUP for a restart,
		 * SIGINT for the end (kernel/pid_namespace.c, reboot_pid_ns). The kernel
		 * would leave the thread inside the call, which is ours. */
		const uint32_t cmd = (uint32_t)a[2];
		const int restart = cmd == 0x01234567 || cmd == 0xa1b2c3d4;
		char why[64] = "";
		if ((uint32_t)a[0] != 0xfee1dead || !(restart || cmd == 0xcdef0123 || cmd == 0x4321fedc) || t->proc->vpid != 1) {
			r = -NX2_EINVAL;
			break;
		}
		if (cmd == 0xa1b2c3d4)
			(void)nx2_range_string(owner, why, (uint64_t)a[3], sizeof(why));
		NX2_LOGW(PROC, 8055, "init ends the phone system: %s%s%s", restart ? "restart" : "off", *why ? ", " : "", why);
		nx2_proc_exit(t, restart ? 1 : 2);
	}
	case SYS_kill:
		if (a[1] == 9 && (int)a[0] != 0) {      /* who did it cannot be asked later: the kernel keeps nothing about this signal */
			const int whom = (int)a[0];
			if (whom == t->proc->vpid)
				NX2_LOGI(SIG, 7015, "pid %d (Android %d) ends itself", t->proc->pid, whom);
			else
				NX2_LOGI(SIG, 7015, "pid %d (Android %d) ends Android %d%s", t->proc->pid, t->proc->vpid, whom < 0 ? -whom : whom,
					 whom < 0 ? " and its group" : "");
		}
		r = nx2_range_syscall(owner, nr, a);
		if (r == 0) {
			if (a[0] > 0)
				nx2_mn_wake_pid(global_pid(a[0]));
			else
				nx2_mn_wake_proc(t->proc);
		}
		break;
	case SYS_tkill:
		r = nx2_range_syscall(owner, nr, a);
		if (r == 0 && a[0] > 0)
			nx2_mn_wake_tid(global_pid(a[0]));
		break;
	case SYS_tgkill:
		r = nx2_range_syscall(owner, nr, a);
		if (r == 0 && a[1] > 0)
			nx2_mn_wake_tid(global_pid(a[1]));
		break;
	case NX2_SYS_GPU_INFO: {
		t->pinned_host = 1;
		struct nx2_gpu_info *gi = (struct nx2_gpu_info *)a[0];
		if (!gi) {
			r = -NX2_EINVAL;
		} else {
			nx2h_gpu_info(gi);
			gi->hostcall_entry = (uint64_t)(uintptr_t)nx2_hostcall;
			gi->missing_fn = (uint64_t)(uintptr_t)nx2_gpu_missing_stub;
			r = 0;
		}
		break;
	}
	case NX2_SYS_GPU_SYM: {
		t->pinned_host = 1;
		const char *sym = (const char *)a[0];
		if (!sym || (strncmp(sym, "vk", 2) && strncmp(sym, "egl", 3) && strncmp(sym, "gl", 2) &&
			     strncmp(sym, "nx2gpu_", 7) && strncmp(sym, "ouncevk_", 8) && strncmp(sym, "nx2h_buf_", 9))) {
			r = 0;
		} else {
			r = (long)(uintptr_t)nx2h_gpu_symbol(sym);
			note_symbol(t->tid, sym, (uint64_t)r);
		}
		break;
	}
	case NX2_SYS_AUDIO_OPEN:
		r = nx2h_audio_open((uint32_t)a[0], (uint32_t)a[1]);
		if (!r) {
			t->proc->audio_rate = (uint32_t)a[0];
			t->proc->audio_channels = (uint32_t)a[1];
		}
		break;
	case NX2_SYS_AUDIO_WRITE:
		r = nx2h_audio_write((const void *)a[0], (size_t)a[1], t->proc->audio_rate, t->proc->audio_channels);
		break;
	case NX2_SYS_AUDIO_CTL:
		r = nx2h_audio_ctl((int)a[0], (void *)a[1]);
		break;
	case NX2_SYS_NET_CTL:
		r = nx2h_net_ctl((int)a[0], (void *)a[1]);
		break;
	case NX2_SYS_BT_CTL:
		r = nx2h_bt_ctl((int)a[0], (void *)a[1]);
		break;
	case NX2_SYS_INPUT_STATUS:
		r = nx2h_input_status((struct nx2_input_status *)a[0]);
		break;
	case NX2_SYS_HUD:
		r = nx2_hud_control(a[0]);
		break;
	case NX2_SYS_DIAG_SAVE:
		r = nx2h_diag_save((const char *)a[0], (const void *)a[1], (size_t)a[2]);
		break;
	case NX2_SYS_PROF_CTL: {
		int op = (int)a[0];
		if (op == NX2_PROF_OP_MARK) {
			nx2prof_mark((const char *)a[1], -1, (const char *)a[2]);
#ifdef NX2_DEV_BUILD
			/* S38 ended before buffered EXEC output could reach the bridge. */
			if (a[1] && a[2] && !strcmp((const char *)a[1], "vulkan_probe") &&
			    !strcmp(t->proc->exe, "/usr/lib/nx2linux/nx2-gpu-demo")) {
				char trace[384];
				snprintf(t->trace.gpu, sizeof(t->trace.gpu), "%.47s", (const char *)a[2]);
				nx2h_trace_format(trace, sizeof(trace), &t->trace);
				NX2_OP(GFX, 16340, "Vulkan probe %s", trace);
			}
#endif
			r = 0;
		} else if (op == NX2_PROF_OP_SAMPLE) {
			nx2_prof_collect_now();
			r = 0;
		} else if (op == NX2_PROF_OP_SUMMARY) {
			nx2_prof_collect_now();
			char *out = (char *)a[1];
			size_t sz = (size_t)a[2];
			r = (out && sz >= 64) ? (long)nx2prof_format_report(out, sz) : -NX2_EINVAL;
		} else if (op == NX2_PROF_OP_SAVE) {
			nx2_prof_collect_now();
			r = nx2prof_write_file(nx2h_diag_dir(), nx2diag_session_id(), (const char *)a[1]);
		} else {
			r = -NX2_EINVAL;
		}
		break;
	}
	default:
		r = nx2_range_syscall(owner, nr, a);
		if (r == -NX2_ENOSYS) {
			static uint8_t warned[512];
			if (nr >= 0 && nr < 512 && !warned[nr]) {
				warned[nr] = 1;
				NX2_LOGW(SYS, 9001, "unsupported syscall %ld (first use, pid %d)", nr, t->proc->pid);
			}
		}
	}
done:
	if (__builtin_expect(nr == SYS_clock_settime || nr == SYS_settimeofday, 0) && !r)
		nx2k_wall_from_kernel();
	if (__builtin_expect(nr == SYS_setpriority || nr == SYS_sched_setscheduler, 0) && !r) {
		const int who = nr == SYS_setpriority ? (int)a[1] : (int)a[0], policy = (int)a[1] & 0xffff;
		if (nr == SYS_sched_setscheduler)
			nx2_thread_nice(who ? who : t->tid, policy == 1 || policy == 2 /* FIFO, RR */ ? -20 : policy == 3 || policy == 5 /* BATCH, IDLE */ ? 19 : 0);
		else if (!a[0])   /* PRIO_PROCESS, which is one thread */
			nx2_thread_nice(who ? who : t->tid, (int)a[2]);
	}
	if (__builtin_expect(r == -LKL_ENOSPC, 0) && fills_disk(nr))
		r = with_more_disk(t, nr, a);
	if (__builtin_expect(r == -LKL_ENOMEM, 0) && (nr == 63 || nr == 67) && a[2] > 4096) {
		/* For a file in /proc/sys the kernel wants memory in one piece, as
		 * much as the program can take (cat: 256 KiB), and after some hours
		 * has none. Fewer bytes than asked for are always right. */
		long b[6] = { a[0], a[1], 4096, a[3], a[4], a[5] };
		r = nx2_sys_redo(t, nr, b);
	}
	if (vm_call)
		t->trace.vm_result = r;
	__atomic_store_n(&t->qstate, Q_UNSAFE, __ATOMIC_SEQ_CST);
	gate(t);
	if (!t->frame_replaced)
		f->x[0] = (uint64_t)r;
	if (traced(t)) {
		const char *s = nr == SYS_openat || nr == SYS_readlinkat || nr == 79 /* newfstatat */ ? (const char *)a[1]
			      : nr == 279 /* memfd_create */ ? (const char *)a[0] : NULL;
		char path[97];
		if (s && nx2_range_string(nx2_mm_owner(t->proc), path, (uintptr_t)s, sizeof(path)) == -NX2_EFAULT)
			s = NULL;
		NX2_LOGI(SYS, 9100, "pid %d tid %d sys %ld (%#lx, %#lx, %#lx, %#lx) = %ld%s%.96s", t->proc->pid, t->tid, nr,
			 a[0], a[1], a[2], a[3], r, s ? " " : "", s ? path : "");
		if (nx2_verify && (nr == SYS_mmap || nr == SYS_munmap || nr == SYS_mprotect || nr == SYS_mremap || nr == SYS_execve))
			(void)nx2_mm_verify(t->proc, nr == SYS_mmap ? "mmap" : nr == SYS_munmap ? "munmap" : nr == SYS_mprotect ? "mprotect" :
						     nr == SYS_mremap ? "mremap" : "exec");
	}
	t->cur_nr = -1;
	if (t->proc->dying || t->proc->exec_pending)
		nx2_thread_exit(t, t->proc->exit_status);
	r = nx2_signal_after(t, nr, a, t->frame_replaced ? (long)f->x[0] : r);
	if (!t->frame_replaced)
		f->x[0] = (uint64_t)r;
	__atomic_store_n(&t->qstate, Q_USER, __ATOMIC_RELEASE);
	nx2h_thread_settle();
	nx2_turns_after_call(t, since);
	if (__builtin_expect(nx2flight_verbose, 0))
		nx2flight(NX2F_RET, t->tid, f->x[0]);
	return t;
}
