/* SPDX-License-Identifier: GPL-2.0-or-later
 * The frame of the stages with a kernel (stage.h).
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * The order of starting and stopping is that of host/horizon/main.c, which
 * has proved itself on the console.
 */
#include "apps.h"
#include "control.h"

#ifndef NX2P_FOLDER
#define NX2P_FOLDER NX2P_NAME "-" NX2P_STAGE
#endif
#include "stage.h"
#include "update.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <lkl.h>
#ifdef NX2_SWITCH2
#include <switch.h>
#endif

#include "app.h"
#include "../host/common/game.h"
#include "buffers.h"
#include "early.h"
#include "mm/va.h"
#include "nx2blk.h"
#include "nx2flight.h"
#include "nx2gpu.h"
#include "nx2host.h"
#include "nx2hw.h"
#include "nx2kernel.h"
#include "nx2p_log.h"
#include "nx2p_commit.h"
#include "nx2p_plat.h"
#include "post_mortem.h"
#include "remote.h"
#include "rt.h"
#include "tests.h"

#define PH(x) NX2P_STAGE "." x

#ifdef NX2_SWITCH2
extern void nx2h_runtime(int on);   /* the host waits for guests at an emergency from now on */
#else
static void nx2h_runtime(int on) { (void)on; }
#endif

int stage_out = -1;
char stage_root[256];

void stage_say(const char *fmt, ...)
{
	char b[200];
	va_list ap;
	va_start(ap, fmt);
	nx2p_vsnprintf(b, sizeof(b), fmt, ap);
	va_end(ap);
	nx2p_log(NX2P_PREBOOT, NX2P_N, PH("SCREEN"), "INFO", "%s", b);
	nx2p_screen_print(b);
}

/* Why the phone does not start. The screen is wiped for the last lines, and until 0.1.0 that took the reason with it:
 * "wrong game" was there for a tenth of a second, and "no picture" stayed (run 0095). */
static char reasons[3][200];
static unsigned nreasons;

static void __attribute__((format(printf, 1, 2))) refuse(const char *fmt, ...)
{
	char b[200];
	va_list ap;
	va_start(ap, fmt);
	nx2p_vsnprintf(b, sizeof(b), fmt, ap);
	va_end(ap);
	stage_say("%s", b);
	if (nreasons < sizeof(reasons) / sizeof(*reasons))
		memcpy(reasons[nreasons++], b, sizeof(b));
}

/* The short boot console shares its output with the diagnostic logger.
 * Keep faults visible without scrolling the startup steps off screen. */
static void boot_message(const char *line)
{
	if (strstr(line, " WARN ") || strstr(line, " FAIL ") || strstr(line, " ERROR ") ||
	    strstr(line, " FATAL ") || !strncmp(line, "LOG:", 4))
		nx2p_screen_print(line);
}

void stage_head(void)
{
	char b[120];
	nx2p_snprintf(b, sizeof(b), NX2P_NAME " " NX2P_BUILD_ID " - %s", nx2p_stage.title);
	nx2p_screen_clear();
	nx2p_screen_print(b);
	nx2p_screen_print(NX2P_CREDIT);
	nx2p_screen_print("");
}

long stage_step(const char *what, long r)
{
	nx2p_log(NX2P_RUNTIME, r < 0 ? NX2P_K : NX2P_N, PH("KERNEL"), r < 0 ? "FAIL" : "OK", "%s = %ld%s%s", what, r, r < 0 ? " " : "",
		 r < 0 ? lkl_strerror((int)r) : "");
	return r < 0 ? r : 0;
}

static void kernel_memory(const char *when)
{
	char b[2048], key[48];
	long fd = lkl_sys_open("/proc/meminfo", LKL_O_RDONLY, 0), n = fd < 0 ? fd : lkl_sys_read((unsigned)fd, b, sizeof(b) - 1);
	if (fd >= 0)
		lkl_sys_close((unsigned)fd);
	if (n <= 0) {
		NX2P_WARN(NX2P_RUNTIME, PH("KERNEL"), "/proc/meminfo: %ld", n);
		return;
	}
	b[n] = 0;
	static const char *const names[][2] = { { "MemTotal:", "total" }, { "MemFree:", "free" }, { "Slab:", "slab" } };
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		const char *p = strstr(b, names[i][0]);
		nx2p_snprintf(key, sizeof(key), "kernel.%s_%s", names[i][1], when);
		if (p)
			nx2p_put_u64(PH("KERNEL"), key, strtoull(p + strlen(names[i][0]), NULL, 10) << 10, "B");
	}
}

/* 0, or -1 with the reason on the screen */
/* Fibers are new on the console. After a run that was cut off, a stage goes
 * without them for the rest of this build: the logs of both then say whether
 * it was them, and the user gets on. */
static int threads_changed;
static void choose_threads(void)
{
	static char b[16384];
	char p[300];
	size_t n = 0;
	int fibers = nx2p_stage.fibers;
	if (fibers == 1 && nx2p_stage.state) {
		struct plat_file f = { 0 };
		nx2p_snprintf(p, sizeof(p), "%s/%s", stage_root, nx2p_stage.state);
		(void)plat_read(p, 0, b, sizeof(b) - 1, &n);   /* none at the first run */
		b[n] = 0;
		const int cut_off = strstr(b, " started ") != NULL;
		nx2p_snprintf(p, sizeof(p), "%s/no-fibers-%s", stage_root, nx2p_stage.state);
		fibers = plat_read(p, 0, b, 1, &n) != 0;
		if (fibers && cut_off) {
			uint32_t e = plat_open(&f, p);
			if (!e)
				e = plat_write(&f, 0, "1\n", 2, 1);
			plat_close(&f);
			if (e)
				nx2p_log(NX2P_PREBOOT, NX2P_K, PH("THREADS"), "ERROR", "%s: %#x", p, e);
			fibers = 0;
			threads_changed = 1;
		}
	}
	if (!fibers)
		setenv("NX2P_FIBERS", "0", 1);
	nx2p_log(NX2P_PREBOOT, NX2P_K, PH("THREADS"), "INFO", fibers ? "fibers" : "a thread of the host for each%s", threads_changed ? ", after a run that was cut off" : "");
}

void stage_resume(void)
{
	s1_state_file = nx2p_stage.state;
	int crashed = s1_state_load(stage_root);
	if (crashed < 0)
		return;
	if (nx2p_stage.retry_interrupted) {
		stage_say("The last start was interrupted. Starting %s again.", s1_tests[crashed].name);
		s1_tests[crashed].fate = S1_OPEN;
	} else if (threads_changed) {
		stage_say("The last run ended in step \"%s\". It runs once more,", s1_tests[crashed].name);
		stage_say("this time with the old way for threads.");
		s1_tests[crashed].fate = S1_OPEN;
	} else {
		stage_say("The last run ended in step \"%s\". It goes on behind it.", s1_tests[crashed].name);
	}
	(void)s1_state_save(stage_root);   /* says itself if it fails */
}

void stage_disk_path(char *out, unsigned size, const char *name)
{
#ifdef NX2_SWITCH2
	nx2p_snprintf(out, size, "sdmc:/switch/" NX2P_FOLDER "/disk/%s", name);
#else
	nx2p_snprintf(out, size, "%s/disk/%s", nx2h_app_dir(), name);
#endif
}

/* disk/<name>.000 and so on, as the kernel's disk number place */
static struct nx2_blk *disk_open(const char *name, int place, int flags)
{
	char path[512];
	struct nx2p_step s;
	stage_disk_path(path, sizeof(path), name);
	nx2p_begin(&s, NX2P_RUNTIME, PH("DISK"), "nx2_blk_open(%s)", path);
	struct nx2_blk *b = nx2_blk_open(path, flags);
	const int at = b ? nx2_blk_add(b) : -1;
	if (!nx2p_end(&s, at == place, (uint64_t)(int64_t)at, "%s", b ? "open" : nx2_blk_problem()))
		return b;
	if (b)
		nx2_blk_close(b);
	refuse("A disk is missing or damaged: %s.000", path);
	refuse("Please copy the whole folder again.");
	return NULL;
}

/* *kernel: it runs, and has to be stopped whatever comes after it; *mounted: so is /data */
static int boot(struct nx2_blk **disk, struct nx2_blk **data, volatile int *kernel, volatile int *mounted)
{
	char mnt[64];
	struct nx2p_step s;
	const struct nx2h_info *hi = nx2h_info();
#ifdef NX2_SWITCH2
	extern uint64_t nx2_rewrite_cntfrq;
	nx2_rewrite_cntfrq = armGetSystemTickFreq();   /* what guests read as CNTFRQ_EL0 */
#endif
	nx2_va_init(hi->data_lo, hi->data_hi, hi->image_lo, hi->image_hi);
	/* The full read-ahead window for the start. After it three quarters of
	 * the system disk's keep what every program needs (nx2_blk_settle). */
	const int root_cache = NX2_BLK_CACHE(128), data_cache = NX2_BLK_CACHE(64);
#ifdef NX2P_DEV
	if (nx2p_stage.data) {
		char app[200];
		stage_disk_path(app, sizeof(app), "");
		app[strlen(app) - strlen("/disk/")] = 0;
		if (nx2p_update(app, stage_say))
			return -1;
	}
#endif
	/* The system is never written to: not here, and not by the kernel */
	if (!(*disk = disk_open("root", 0, NX2_BLK_READONLY | (nx2p_stage.data ? root_cache | NX2_BLK_BOOT_CACHE : 0))))
		return -1;
	if (nx2p_stage.data && !(*data = disk_open("data", 1, data_cache))) {
		nx2_blk_close(*disk);   /* its thread runs already */
		*disk = NULL;
		return -1;
	}
	nx2h_runtime(1);
	uint64_t t0 = nx2h_monotonic_ns();
	nx2p_begin(&s, NX2P_RUNTIME, PH("KERNEL"), "nx2k_start(%d MiB)", nx2p_stage.kernel_mib);
	int rc = nx2k_start((uint64_t)nx2p_stage.kernel_mib << 20, nx2p_stage.kernel_args);
	if (nx2p_end(&s, !rc, (uint64_t)(int64_t)rc, "kernel")) {
		refuse("The kernel does not start (see the log).");
		/* a part of it may run, with threads that nobody can stop in order */
		nx2h_request_fatal_shutdown("the kernel does not start");
		return -1;
	}
	*kernel = 1;
	if (nx2p_stage.control)
		stage_say("[  OK  ] Linux kernel (%d MiB)", nx2p_stage.kernel_mib);
	nx2p_put_u64(PH("KERNEL"), "kernel.boot_ns", nx2h_monotonic_ns() - t0, "ns");
	/* memory over what tests write to */
	if (STEP(nx2k_mount_root(mnt, sizeof(mnt))) || STEP(nx2k_switch_root(mnt)) ||
	    STEP(lkl_sys_mount("proc", "/proc", "proc", 0, NULL)) || STEP(lkl_sys_mount("sysfs", "/sys", "sysfs", 0, NULL)) ||
	    STEP(lkl_sys_mount("devtmpfs", "/dev", "devtmpfs", 0, NULL))) {
		refuse("The system disk cannot be mounted (see the log).");
		return -1;
	}
	lkl_sys_mkdir("/dev/pts", 0755);
	(void)STEP(lkl_sys_mount("devpts", "/dev/pts", "devpts", 0, "ptmxmode=0666"));
	nx2k_dev_setup();
	for (const char *const *w = nx2p_stage.writable; w && *w; w++)
		stage_step(*w, lkl_sys_mount("tmpfs", (char *)*w, "tmpfs", 0, NULL));
	/* a run that was cut off left it as it was: ext4 brings it in order from its journal here */
	if (nx2p_stage.data && STEP(lkl_sys_mount("/dev/vdb", "/data", "ext4", LKL_MS_NOSUID | LKL_MS_NODEV | LKL_MS_NOATIME, "commit=15"))) {
		refuse("The phone's data cannot be mounted (see the log).");
		refuse("Copying disk/data.000 again resets it.");
		return -1;
	}
	*mounted = nx2p_stage.data;
	if (nx2p_stage.data && nx2k_disk_grown_by_journal("/dev/vdb")) {   /* see there: it counts right the second time */
		(void)STEP(lkl_sys_umount("/data", 0));
		(void)STEP(lkl_sys_mount("/dev/vdb", "/data", "ext4", LKL_MS_NOSUID | LKL_MS_NODEV | LKL_MS_NOATIME, "commit=15"));
	}
	/* the host's task: default action for the end of children, output of the guests into a pipe */
	struct { uint64_t h, f, m; } dfl = { 0, 0, 0 };
	lkl_syscall(134, (long[6]){ 17, (long)&dfl, 0, 8, 0, 0 });
	for (int i = 0; i < 3; i++)
		lkl_sys_open("/dev/null", LKL_O_RDWR, 0);
	int out[2];
	if (STEP(lkl_sys_pipe2(out, LKL_O_CLOEXEC | LKL_O_NONBLOCK)))
		return -1;
	stage_out = out[0];
	lkl_sys_dup3(out[1], 1, 0);
	lkl_sys_dup3(out[1], 2, 0);
	lkl_sys_close(out[1]);
	kernel_memory("start");
	if (nx2p_stage.data) {   /* it gets another gigabyte of the card whenever it is full */
		nx2k_disk_prepare("/data", "/dev/vdb", 1);
		nx2k_disk_grow_start();
		if (nx2p_stage.control) {
			stage_say("[  OK  ] System and user data mounted");
			stage_say("[START ] Checking the app folders");
		}
		apps_start();
	}
	return 0;
}

int stage_gpu_on;

int stage_gpu_start(const struct nx2_buffers_config *cfg)
{
	struct nx2p_step s;
	nx2p_log_flush();
	nx2p_screen_close();
	/* the display before the buffers: both use one, and guests ask the host for it */
	nx2p_begin(&s, NX2P_GPU, PH("BUFFERS"), "nx2h_gpu_open()");
	int rc = nx2h_gpu_open();
	if (nx2p_end(&s, !rc, (uint64_t)(int64_t)rc, "display"))
		return -1;
	nx2p_begin(&s, NX2P_GPU, PH("BUFFERS"), "nx2_buffers_init()");
	rc = nx2_buffers_init(cfg);
	struct nx2_buffers_stats bs = { 0 };
	struct nx2_gpu_info gi;
	nx2_buffers_stats(&bs);
	nx2h_gpu_info(&gi);
	/* there is a display, but the buffers could not use it: they would be kept in memory, and the screen black */
	if (!rc && (gi.flags & NX2_GPU_FLAG_EGL_GLES) && !bs.gl_active)
		rc = -1;
	stage_gpu_on = !rc;
	return nx2p_end(&s, !rc, (uint64_t)(int64_t)rc, bs.gl_active ? "drawing" : "nothing is drawn") ? -1 : 0;
}

void stage_gpu_stop(void)
{
	struct nx2p_step s;
	struct nx2_buffers_stats bs;
	stage_gpu_on = 0;
	/* first those who draw: a thread on its way out still uses display and buffers */
	nx2p_begin(&s, NX2P_RUNTIME, PH("STOP"), "nx2_guests_gone(5000)");
	int rc = nx2h_fatal_requested() ? -1 : nx2_guests_gone(5000);
	if (nx2p_end(&s, !rc, (uint64_t)(int64_t)rc, "guests")) {
		nx2h_request_fatal_shutdown("programs still run when the graphics end");
		return;
	}
	nx2_buffers_stats(&bs);
	nx2p_put_bool(PH("BUFFERS"), "gfx.egl_image", bs.has_egl_image);
	nx2p_put_bool(PH("BUFFERS"), "gfx.shared", bs.using_shared_contexts);
	nx2p_put_bool(PH("BUFFERS"), "gfx.copies", bs.using_cpu_fallback);
	nx2p_put_u64(PH("BUFFERS"), "gfx.buffers", bs.alloc_count, "");
	nx2p_put_u64(PH("BUFFERS"), "gfx.buffers_left", bs.live_count, "");
	nx2p_put_u64(PH("BUFFERS"), "gfx.shown", bs.presents_shown, "");
	nx2p_put_u64(PH("BUFFERS"), "gfx.dropped", bs.presents_dropped, "");
	nx2p_put_u64(PH("BUFFERS"), "gfx.cpu_peak", bs.cpu_bytes_peak, "B");
	nx2p_put_u64(PH("BUFFERS"), "gfx.tex_peak", bs.tex_bytes_peak, "B");
	nx2p_put_u64(PH("BUFFERS"), "gfx.wrong_uses", bs.invalid_transitions, "");
	nx2p_begin(&s, NX2P_GPU, PH("BUFFERS"), "nx2_buffers_fini()");
	nx2_buffers_fini();
	(void)nx2p_end(&s, bs.live_count <= 1, bs.live_count, "buffers left (one is on the screen)");
	nx2p_begin(&s, NX2P_GPU, PH("BUFFERS"), "nx2h_gpu_fini()");
	nx2h_gpu_fini();
	(void)nx2p_end(&s, 1, 0, NULL);
}

/* The kernel puts a file system away after its last user, and that is some time
 * after umount() has come back: the mounts and files of the guests go one by
 * one. The disk has to be there until then, or the last writes get lost. In
 * /sys it is gone already when the journal is closed and the last block
 * written (run 0047 lost that one); the device is its own until the end. */
static void data_put_away(void)
{
	struct nx2p_step s;
	int ms = 0;
	long fd;
	nx2p_begin(&s, NX2P_RUNTIME, PH("STOP"), "/dev/vdb is free");
	while ((fd = lkl_sys_open("/dev/vdb", LKL_O_RDONLY | LKL_O_EXCL | LKL_O_CLOEXEC, 0)) == -LKL_EBUSY && ms < 5000) {
		nx2h_sleep_ns(10000000);
		ms += 10;
	}
	if (fd >= 0)
		lkl_sys_close((unsigned)fd);
	(void)nx2p_end(&s, fd >= 0, fd >= 0 ? (uint64_t)ms : (uint64_t)fd, "ms until /data was put away");
}

static void stop(struct nx2_blk *disk, struct nx2_blk *data, int mounted)
{
	struct nx2p_step s;
	if (nx2p_stage.data) {
		apps_stop();
		nx2k_disk_grow_stop();
	}
	nx2p_begin(&s, NX2P_RUNTIME, PH("STOP"), "nx2_guest_drain(5000)");
	int rc = nx2_guest_drain(5000);
	(void)nx2p_end(&s, !rc, (uint64_t)(int64_t)rc, "guests");
	kernel_memory("end");
	nx2_sigtramp_close();
	/* the mounts of the guests went with them; if not, the journal has all of it after this */
	if (mounted && STEP(lkl_sys_umount("/data", 0)))
		(void)STEP(lkl_sys_umount("/data", 2 /* MNT_DETACH */));
	lkl_sys_sync();
	if (mounted)
		data_put_away();
	nx2_blk_report(disk);
	if (data)
		nx2_blk_report(data);
	nx2h_hw_fini();
	nx2_image_cache_clear();
	nx2p_begin(&s, NX2P_RUNTIME, PH("STOP"), "nx2k_stop()");
	nx2k_stop();
	(void)nx2p_end(&s, 1, 0, NULL);
	nx2_blk_close(disk);
	if (data)
		nx2_blk_close(data);
	nx2h_runtime(0);
}

int main(int argc, char **argv)
{
	static jmp_buf back;
	static struct nx2p_tally t;
	static volatile int fatal, up, mounted, good_game;
	static int hrc = NX2H_EINVAL;
	static struct nx2_blk *disk, *data;
	struct nx2p_step s;
#ifndef NX2_SWITCH2
	const struct nx2p_log_options o = { .root = argc > 1 ? argv[1] : "sd/NX2Diagnostics/NX2Phone", .stage = NX2P_STAGE };
	nx2p_thread_name("main");
	if (nx2p_log_open(&o))
		return 2;
#endif
	nx2p_log(NX2P_PREBOOT, NX2P_K, PH("MAIN"), "INFO", "main reached, started as %s", argc > 0 && argv && argv[0] ? argv[0] : "?");
	/* the folder above that of this run: the list of fates lies beside the runs */
	nx2p_snprintf(stage_root, sizeof(stage_root), "%s", nx2p_log_dir());
	char *slash = strrchr(stage_root, '/');
	if (slash)
		*slash = 0;
	int app = nx2p_app_open();
	if (nx2p_stage.control)
		nx2p_log_screen(boot_message);
	stage_head();
	if (app)
		stage_say("Warning: screen or buttons are not completely ready");
	nx2p_watch(1);
	const struct nx2p_post_mortem *pm = nx2p_post_mortem();
	if (pm->found) {
		stage_say("The last run did not finish. Reading the error reports ...");
		int n = nx2p_erpt_collect(pm->dir, nx2p_post_mortem_add, NULL);
		nx2p_put_i64(PH("RESULTS"), "m9.reports", n, "");
		nx2p_post_mortem_close();
	}

	if (setjmp(back)) {
		fatal = 1;
		nx2p_log(NX2P_PREBOOT, NX2P_K, PH("MAIN"), "ERROR", "cut off: %s", nx2h_fatal_reason());
		goto results;
	}
	nx2h_arm_main_recovery(&back);
#ifdef NX2_SWITCH2
	nx2h_heap_baseline();
#endif
	nx2p_begin(&s, NX2P_PREBOOT, PH("HOST"), "nx2h_init()");
	hrc = nx2h_init();
	const struct nx2h_info *hi = nx2h_info();
	(void)nx2p_end(&s, hrc == 0, (uint64_t)(int64_t)hrc, "%s | title=%s profile=%s guest_memory=%llu MiB", nx2h_strerror(hrc), hi->host_title,
		       hi->profile, (unsigned long long)(hi->mem_avail_at_start >> 20));
	good_game = !strncmp(hi->profile, "mkw", 3);
	if (hrc || !good_game) {
		if (hrc) {
			refuse("The host layer does not start (see the log).");
		} else {
			refuse("This game gives NX2Phone too little memory: %llu MB, it needs %llu.",
			       (unsigned long long)(hi->mem_total >> 20), NX2_GAME_MEMORY >> 20);
			refuse("Please close it, start Mario Kart World and open NX2Phone there.");
		}
		goto results;
	}
	remote_start(argc > 0 && argv ? argv[0] : NULL);
	if (nx2p_stage.before)
		nx2p_stage.before(&t);
	choose_threads();
	if (nx2p_stage.control) {
		stage_say("[  OK  ] Runtime ready");
		stage_say("[START ] Memory card and kernel");
	} else {
		stage_say("-- Kernel");
	}
	if (boot(&disk, &data, &up, &mounted))
		goto results;
	remote_phone(1);
	if (!nx2p_stage.prepare || !nx2p_stage.prepare())
		nx2p_stage.run(&t);

results:
	remote_phone(0);
	nx2p_log_quiet(0);      /* how it ended is worth every line */
	nx2p_log_screen(nx2p_screen_print);
	nx2p_stage.results(fatal);
	nx2p_put_u64(PH("TALLY"), "tally.leaks", (uint64_t)t.leaks, "");
	nx2p_put_bool(PH("TALLY"), "tally.cut_off", fatal);
	if (up && !fatal && !nx2h_fatal_requested())
		stop(disk, data, mounted);
	else if (up || nx2h_fatal_requested())
		fatal = 1;
	int wrote = nx2p_write_results();
	struct nx2p_log_stats ls;
	nx2p_log_stats(&ls);
	stage_head();
	int wrong = 1;
	for (unsigned i = 0; i < nreasons; i++)
		stage_say("%s", reasons[i]);
	if (!nreasons)
		wrong = nx2p_stage.summary();
	if (wrote || !nx2p_log_is_open() || ls.write_errors || ls.lost)
		stage_say("NOTE: The log is incomplete. Is the memory card full?");
	stage_say("Log: %s", nx2p_log_dir()[0] ? nx2p_log_dir() : "none, the memory card cannot be written to");
	const int left = control_left && control_left();
	if (!left)
		stage_say("Plus: quit");
	nx2p_log_flush();
	nx2p_watch(0);
	const uint64_t since = nx2h_monotonic_ns();
	while (!nx2p_app_exit_wanted() && !(nx2p_keys() & NX2P_KEY_PLUS) &&
	       !(left && nx2h_monotonic_ns() - since > 1500000000ULL))
		nx2h_sleep_ns(16000000);

	int closing = nx2p_app_exit_wanted();
	remote_stop();
	nx2h_disarm_main_recovery();
	nx2p_screen_close();
	if (!fatal) {
		/* Its writer starts after the heap baseline and owns a borrowed
		 * thread stack. Join it before both heap checks (runs 0042–0044). */
		nx2flight_card_close();
		/* The sockets have 16 MiB of the heap. Until 0.1.0 they kept them,
		 * and with a block that is lent the game has to close as well,
		 * instead of the menu or a new version coming (early/exit.c). */
		nx2h_net_fini();
		nx2p_begin(&s, NX2P_PREBOOT, PH("HOST"), "nx2h_fini()");
		int odd = hrc ? 0 : nx2h_fini();
		(void)nx2p_end(&s, odd == 0, (uint64_t)odd, "blocks still lent");
	}
	nx2p_app_close();
	const char *why = fatal ? "cut off" : closing ? "closed from the HOME menu" : "finished";
#ifdef NX2_SWITCH2
	nx2p_leave_to(remote_again());
	nx2p_leave(fatal || closing ? NX2P_LEAVE_GAME : NX2P_LEAVE_MENU, why);
#else
	nx2p_log_close(why);
#endif
	return fatal ? 3 : hrc || !good_game || wrong ? 1 : 0;
}
