/* SPDX-License-Identifier: GPL-2.0-or-later
 * Simulator runner for WP36 input verification: boots LKL, opens real
 * /dev/uinput devices via gfx/input_phone.c, and verifies both nx2_input_probe
 * and unmodified /system/bin/getevent from the official package.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
struct lsm_ctx;
#include <lkl.h>

#include "input_phone.h"
#include "rt.h"
#include "metrics.h"
#include "mm/va.h"
#include "nx2diag.h"
#include "nx2kernel.h"
#include "nx2blk.h"

struct cap_buf {
	pthread_mutex_t mu;
	char *data;
	size_t len;
	size_t cap;
	int saw_three_devs;
};

struct pump_ctx {
	int read_fd;
	struct cap_buf *cap;
};

static void must(long r, const char *what)
{
	if (r < 0 && r != -17) {
		fprintf(stderr, "sim_input_runner: %s failed: %ld\n", what, r);
		NX2_LOGE(INPUT, 16040, "sim_input_runner %s failed: %ld", what, r);
		nx2diag_close("setup failed");
		exit(1);
	}
}

static void lkl_mkdir_p(const char *path)
{
	char tmp[256];
	snprintf(tmp, sizeof(tmp), "%s", path);
	for (char *p = tmp + 1; *p; p++) {
		if (*p == '/') {
			*p = '\0';
			(void)lkl_sys_mkdir(tmp, 0755);
			*p = '/';
		}
	}
	(void)lkl_sys_mkdir(tmp, 0755);
}

static void copy_host_to_lkl(const char *host_path, const char *guest_path, int mode)
{
	FILE *in = fopen(host_path, "rb");
	if (!in) {
		fprintf(stderr, "sim_input_runner: fopen %s failed: %s\n", host_path, strerror(errno));
		exit(1);
	}
	int out = (int)lkl_sys_open(guest_path, LKL_O_WRONLY | LKL_O_CREAT | LKL_O_TRUNC, mode);
	if (out < 0) {
		fprintf(stderr, "sim_input_runner: lkl open %s failed: %d\n", guest_path, out);
		fclose(in);
		exit(1);
	}
	char buf[65536];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
		size_t off = 0;
		while (off < n) {
			long w = lkl_sys_write(out, buf + off, n - off);
			if (w <= 0) {
				fprintf(stderr, "sim_input_runner: lkl write %s failed: %ld\n", guest_path, w);
				lkl_sys_close(out);
				fclose(in);
				exit(1);
			}
			off += (size_t)w;
		}
	}
	lkl_sys_close(out);
	fclose(in);
}

static void make_lkl_symlink(const char *target, const char *linkpath)
{
	(void)lkl_sys_unlink(linkpath);
	long r = lkl_sys_symlink(target, linkpath);
	if (r < 0) {
		fprintf(stderr, "sim_input_runner: symlink %s -> %s failed: %ld\n", linkpath, target, r);
		exit(1);
	}
}

static void cap_init(struct cap_buf *c)
{
	pthread_mutex_init(&c->mu, NULL);
	c->cap = 65536;
	c->data = calloc(1, c->cap);
	c->len = 0;
	c->saw_three_devs = 0;
}

static void cap_free(struct cap_buf *c)
{
	free(c->data);
	c->data = NULL;
	pthread_mutex_destroy(&c->mu);
}

static void pump_fn(void *arg)
{
	struct pump_ctx *pc = arg;
	char buf[4096];
	for (;;) {
		long n = lkl_sys_read(pc->read_fd, buf, sizeof(buf));
		if (n <= 0)
			break;
		if (write(1, buf, (size_t)n) < 0)
			(void)0;
		pthread_mutex_lock(&pc->cap->mu);
		if (pc->cap->len + (size_t)n + 1 > pc->cap->cap) {
			size_t ncap = pc->cap->cap * 2 + (size_t)n + 1;
			char *nb = realloc(pc->cap->data, ncap);
			if (nb) {
				pc->cap->data = nb;
				pc->cap->cap = ncap;
			}
		}
		if (pc->cap->data && pc->cap->len + (size_t)n + 1 <= pc->cap->cap) {
			memcpy(pc->cap->data + pc->cap->len, buf, (size_t)n);
			pc->cap->len += (size_t)n;
			pc->cap->data[pc->cap->len] = '\0';
			if (!pc->cap->saw_three_devs &&
			    strstr(pc->cap->data, "add device 3:") != NULL)
				pc->cap->saw_three_devs = 1;
		}
		pthread_mutex_unlock(&pc->cap->mu);
	}
}

static int run_guest(char *const argv[], char *const envp[],
		     void (*feeder)(void *), void *feeder_arg,
		     struct cap_buf *cap)
{
	/* Fds 0..2 are permanently reserved (/dev/null) before uinput opens, so
	 * pipe2 allocates fresh fds above uinput and dup3 replaces 1..2 safely. */
	int pipefd[2];
	must(lkl_sys_pipe2(pipefd, LKL_O_CLOEXEC), "pipe2");
	must(lkl_sys_dup3(pipefd[1], 1, 0), "dup stdout");
	must(lkl_sys_dup3(pipefd[1], 2, 0), "dup stderr");
	lkl_sys_close(pipefd[1]);

	struct pump_ctx pc = { .read_fd = pipefd[0], .cap = cap };
	nx2h_thread_t pt;
	nx2h_thread_create(&pt, pump_fn, &pc, NULL, 64 * 1024, -1);

	long pid = nx2_spawn(argv[0], argv, envp);
	if (pid < 0) {
		fprintf(stderr, "sim_input_runner: spawn %s failed: %ld\n", argv[0], pid);
		(void)lkl_sys_dup3(0, 1, 0);
		(void)lkl_sys_dup3(0, 2, 0);
		nx2h_thread_join(pt);
		lkl_sys_close(pipefd[0]);
		return -1;
	}

	nx2h_thread_t ft;
	int has_feeder = (feeder != NULL);
	if (has_feeder)
		nx2h_thread_create(&ft, feeder, feeder_arg, NULL, 64 * 1024, -1);

	int wst = 0;
	long w;
	while ((w = nx2_wait_child(pid, &wst, 1 /* WNOHANG */)) == 0) {
		nx2_reap_orphans();
		nx2h_sleep_ns(50000000ULL);
		nx2diag_flush(0);
		nx2_reap_threads();
	}
	if (has_feeder)
		nx2h_thread_join(ft);

	/* Replace stdout/stderr with /dev/null to close the pipe write end while
	 * keeping fds 0..2 occupied across sequential guest runs. */
	(void)lkl_sys_dup3(0, 1, 0);
	(void)lkl_sys_dup3(0, 2, 0);
	nx2h_thread_join(pt);
	lkl_sys_close(pipefd[0]);

	if (w != pid) {
		fprintf(stderr, "sim_input_runner: wait_child mismatch: %ld\n", w);
		return -1;
	}
	return (wst & 0x7f) ? 128 + (wst & 0x7f) : (wst >> 8) & 0xff;
}

struct feeder_arg {
	struct nx2_phone_input *in;
	struct cap_buf *cap;
	const char *ready_file;
	int for_getevent;
};

static int wait_for_ready_file(const char *path, int max_ms)
{
	for (int elapsed = 0; elapsed < max_ms; elapsed += 20) {
		int fd = (int)lkl_sys_open(path, LKL_O_RDONLY | LKL_O_CLOEXEC, 0);
		if (fd >= 0) {
			lkl_sys_close(fd);
			return 0;
		}
		nx2h_sleep_ns(20000000ULL);
	}
	return -1;
}

static int wait_for_getevent_ready(struct cap_buf *cap, int max_ms)
{
	for (int elapsed = 0; elapsed < max_ms; elapsed += 20) {
		pthread_mutex_lock(&cap->mu);
		int ok = cap->saw_three_devs;
		pthread_mutex_unlock(&cap->mu);
		if (ok) {
			/* Brief settle so getevent prints device 3's name and enters poll(). */
			nx2h_sleep_ns(120000000ULL);
			return 0;
		}
		nx2h_sleep_ns(20000000ULL);
	}
	return -1;
}

static void feed_probe_events(void *arg)
{
	struct feeder_arg *fa = arg;
	struct nx2_phone_input *in = fa->in;
	if (wait_for_ready_file(fa->ready_file, 8000) != 0) {
		fprintf(stderr, "sim_input_runner: timeout waiting for %s\n", fa->ready_file);
		return;
	}
	nx2h_sleep_ns(40000000ULL);

	/* 1. Keyboard: HID Q + direct ENTER + APP_SWITCH. */
	uint64_t bmp[4] = { 0, 0, 0, 0 };
	bmp[0x14 / 64] |= 1ULL << (0x14 % 64); /* HID Q -> KEY_Q */
	(void)nx2_phone_input_hid_keyboard(in, bmp);
	memset(bmp, 0, sizeof(bmp));
	(void)nx2_phone_input_hid_keyboard(in, bmp);
	(void)nx2_phone_input_key(in, NX2_KEY_ENTER, 1);
	(void)nx2_phone_input_key(in, NX2_KEY_ENTER, 0);
	(void)nx2_phone_input_key(in, NX2_KEY_APPSELECT, 1);
	(void)nx2_phone_input_key(in, NX2_KEY_APPSELECT, 0);
	nx2h_sleep_ns(20000000ULL);

	/* 2. Mouse: relative move + vertical wheel + left click. */
	(void)nx2_phone_input_mouse_rel(in, 15, -8, 2, -1, NX2_MOUSE_BTN_LEFT);
	(void)nx2_phone_input_mouse_rel(in, 0, 0, 0, 0, 0);
	nx2h_sleep_ns(20000000ULL);

	/* 3. Controller NAV: D-Pad + A + stick. */
	struct nx2_pad_frame zero = { 0 };
	struct nx2_pad_frame nav = {
		.buttons = NX2_PAD_BTN_A | NX2_PAD_BTN_UP,
		.lx = 16000, .ly = -12000,
	};
	(void)nx2_phone_input_pad(in, &nav, 16666667ULL);
	(void)nx2_phone_input_pad(in, &zero, 16666667ULL);

	/* 4. Docked chords: HOME, BACK, APP_SWITCH, VOLUMEUP + standalone MINUS tap. */
	static const uint32_t chord_btns[] = {
		NX2_PAD_BTN_A, NX2_PAD_BTN_B, NX2_PAD_BTN_X, NX2_PAD_BTN_UP
	};
	for (size_t i = 0; i < sizeof(chord_btns) / sizeof(chord_btns[0]); i++) {
		struct nx2_pad_frame m = { .buttons = NX2_PAD_BTN_MINUS };
		(void)nx2_phone_input_pad(in, &m, 16666667ULL);
		m.buttons |= chord_btns[i];
		(void)nx2_phone_input_pad(in, &m, 16666667ULL);
		(void)nx2_phone_input_pad(in, &zero, 16666667ULL);
	}
	struct nx2_pad_frame m_tap = { .buttons = NX2_PAD_BTN_MINUS };
	(void)nx2_phone_input_pad(in, &m_tap, 16666667ULL);
	(void)nx2_phone_input_pad(in, &zero, 16666667ULL);

	/* 5. Cursor mode toggle (MINUS+Y), stick motion + click, toggle back. */
	struct nx2_pad_frame tog = { .buttons = NX2_PAD_BTN_MINUS | NX2_PAD_BTN_Y };
	(void)nx2_phone_input_pad(in, &tog, 16666667ULL);
	(void)nx2_phone_input_pad(in, &zero, 16666667ULL);
	struct nx2_pad_frame cur = { .buttons = NX2_PAD_BTN_A, .lx = 32767 };
	(void)nx2_phone_input_pad(in, &cur, 50000000ULL);
	(void)nx2_phone_input_pad(in, &zero, 50000000ULL);
	(void)nx2_phone_input_pad(in, &tog, 16666667ULL);
	(void)nx2_phone_input_pad(in, &zero, 16666667ULL);
}

/* Emits exactly 34 evdev events across all 3 devices (including SYN_REPORTs) for getevent -l -c 34. */
static void feed_getevent_events(void *arg)
{
	struct feeder_arg *fa = arg;
	struct nx2_phone_input *in = fa->in;
	if (wait_for_getevent_ready(fa->cap, 10000) != 0) {
		fprintf(stderr, "sim_input_runner: timeout waiting for getevent to open 3 devices\n");
		return;
	}

	/* 1. Keyboard: KEY_Q (4 ev) + KEY_ENTER (4 ev) = 8 events. */
	(void)nx2_phone_input_key(in, 16 /* KEY_Q */, 1);
	(void)nx2_phone_input_key(in, 16 /* KEY_Q */, 0);
	(void)nx2_phone_input_key(in, NX2_KEY_ENTER, 1);
	(void)nx2_phone_input_key(in, NX2_KEY_ENTER, 0);
	nx2h_sleep_ns(20000000ULL);

	/* 2. Mouse: REL_X, REL_Y, REL_WHEEL, BTN_LEFT=1, SYN (5) + BTN_LEFT=0, SYN (2) = 7 events. */
	(void)nx2_phone_input_mouse_rel(in, 12, -7, 1, 0, NX2_MOUSE_BTN_LEFT);
	(void)nx2_phone_input_mouse_rel(in, 0, 0, 0, 0, 0);
	nx2h_sleep_ns(20000000ULL);

	/* 3. Controller NAV: KEY_UP, BTN_SOUTH, ABS_X, ABS_HAT0Y, SYN (5) + release (5) = 10 events. */
	struct nx2_pad_frame zero = { 0 };
	struct nx2_pad_frame nav = {
		.buttons = NX2_PAD_BTN_UP | NX2_PAD_BTN_A,
		.lx = 16000,
	};
	(void)nx2_phone_input_pad(in, &nav, 16666667ULL);
	(void)nx2_phone_input_pad(in, &zero, 16666667ULL);
	nx2h_sleep_ns(20000000ULL);

	/* 4. Docked chord MINUS+A -> KEY_HOMEPAGE=1, SYN (2) + release (2) = 4 events. */
	struct nx2_pad_frame m = { .buttons = NX2_PAD_BTN_MINUS };
	(void)nx2_phone_input_pad(in, &m, 16666667ULL);
	m.buttons |= NX2_PAD_BTN_A;
	(void)nx2_phone_input_pad(in, &m, 16666667ULL);
	(void)nx2_phone_input_pad(in, &zero, 16666667ULL);
	nx2h_sleep_ns(20000000ULL);

	/* 5. Cursor mode MINUS+Y -> stick move + A click -> mouse REL_X, BTN_LEFT, SYN (3) + rel (2) = 5 events. */
	struct nx2_pad_frame tog = { .buttons = NX2_PAD_BTN_MINUS | NX2_PAD_BTN_Y };
	(void)nx2_phone_input_pad(in, &tog, 16666667ULL);
	(void)nx2_phone_input_pad(in, &zero, 16666667ULL);
	struct nx2_pad_frame cur = { .buttons = NX2_PAD_BTN_A, .lx = 32767 };
	(void)nx2_phone_input_pad(in, &cur, 50000000ULL);
	(void)nx2_phone_input_pad(in, &zero, 50000000ULL);
}

static int install_configs(const char *guest_input_dir)
{
	static const char *const files[] = {
		"idc/Vendor_057e_Product_2011.idc",
		"idc/Vendor_057e_Product_2012.idc",
		"idc/Vendor_057e_Product_2013.idc",
		"keylayout/Vendor_057e_Product_2011.kl",
		"keylayout/Vendor_057e_Product_2013.kl",
	};
	lkl_mkdir_p("/vendor/usr/idc");
	lkl_mkdir_p("/vendor/usr/keylayout");
	for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
		char src[512], dst[256];
		snprintf(src, sizeof(src), "%s/%s", guest_input_dir, files[i]);
		snprintf(dst, sizeof(dst), "/vendor/usr/%s", files[i]);
		copy_host_to_lkl(src, dst, 0644);
	}
	return 0;
}

static void install_package_getevent(const char *package_dir)
{
	lkl_mkdir_p("/system/bin");
	lkl_mkdir_p("/system/lib64");
	lkl_mkdir_p("/apex/com.android.runtime/bin");
	lkl_mkdir_p("/apex/com.android.runtime/lib64/bionic");
	lkl_mkdir_p("/linkerconfig");

	char src[512];
	snprintf(src, sizeof(src), "%s/apex/com.android.runtime/bin/linker64", package_dir);
	copy_host_to_lkl(src, "/apex/com.android.runtime/bin/linker64", 0755);
	make_lkl_symlink("/apex/com.android.runtime/bin/linker64", "/system/bin/linker64");

	snprintf(src, sizeof(src), "%s/system/bin/toolbox", package_dir);
	copy_host_to_lkl(src, "/system/bin/toolbox", 0755);
	make_lkl_symlink("toolbox", "/system/bin/getevent");

	static const char *const bionic_libs[] = {
		"libc.so", "libm.so", "libdl.so", "libdl_android.so"
	};
	for (size_t i = 0; i < sizeof(bionic_libs) / sizeof(bionic_libs[0]); i++) {
		char dst[256], lnk[256];
		snprintf(src, sizeof(src), "%s/apex/com.android.runtime/lib64/bionic/%s",
			 package_dir, bionic_libs[i]);
		snprintf(dst, sizeof(dst), "/apex/com.android.runtime/lib64/bionic/%s", bionic_libs[i]);
		copy_host_to_lkl(src, dst, 0644);
		if (strcmp(bionic_libs[i], "libdl_android.so") != 0) {
			snprintf(lnk, sizeof(lnk), "/system/lib64/%s", bionic_libs[i]);
			make_lkl_symlink(dst, lnk);
		}
	}

	static const char *const sys_libs[] = {
		"ld-android.so", "libc++.so", "liblog.so", "libbase.so"
	};
	for (size_t i = 0; i < sizeof(sys_libs) / sizeof(sys_libs[0]); i++) {
		char dst[256];
		snprintf(src, sizeof(src), "%s/system/lib64/%s", package_dir, sys_libs[i]);
		snprintf(dst, sizeof(dst), "/system/lib64/%s", sys_libs[i]);
		copy_host_to_lkl(src, dst, 0644);
	}
}

static int assert_contains(const char *label, const char *haystack, const char *needle)
{
	if (!haystack || strstr(haystack, needle) == NULL) {
		fprintf(stderr, "sim_input_runner: [%s] missing expected substring: \"%s\"\n",
			label, needle);
		return -1;
	}
	return 0;
}

int main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: sim_input_runner probe <guest_input_dir> | getevent <package_dir>\n");
		return 2;
	}
	const char *mode = argv[1];
	const char *arg_dir = argv[2];

	if (nx2h_init())
		return 1;
	const struct nx2h_info *hi = nx2h_info();
	struct nx2diag_options o = {
		.directory = nx2h_diag_dir(),
		.app = "NX2Phone",
		.version = NX2_VERSION,
		.build_id = NX2_BUILD_ID,
		.host_title = hi->host_title,
		.echo_stderr = getenv("NX2_ECHO") != NULL,
		.min_level = getenv("NX2_DEBUG") ? -1 : 0,
	};
	nx2diag_open(&o, NULL);
	nx2_va_init(hi->data_lo, hi->data_hi, hi->image_lo, hi->image_hi);

	char disk[512];
	snprintf(disk, sizeof(disk), "%s/disk/root", nx2h_app_dir());
	struct nx2_blk *b = nx2_blk_open(disk, 0);
	if (!b)
		return 1;
	must(nx2_blk_add(b), "disk add");

	uint64_t kmem = !strcmp(hi->profile, "civ7") ? (128ULL << 20) : (256ULL << 20);
	must(nx2k_start(kmem, NULL), "kernel start");
	char mnt[64];
	must(nx2k_mount_root(mnt, sizeof(mnt)), "mount root");
	must(lkl_sys_chroot(mnt), "chroot");
	must(lkl_sys_chdir("/"), "chdir");
	must(lkl_sys_mount("proc", "/proc", "proc", 0, NULL), "mount /proc");
	must(lkl_sys_mount("sysfs", "/sys", "sysfs", 0, NULL), "mount /sys");
	must(lkl_sys_mount("devtmpfs", "/dev", "devtmpfs", 0, NULL), "mount /dev");
	lkl_sys_mkdir("/dev/pts", 0755);
	must(lkl_sys_mount("devpts", "/dev/pts", "devpts", 0, "ptmxmode=0666"), "mount /dev/pts");
	nx2k_dev_setup();
	must(lkl_sys_mount("tmpfs", "/tmp", "tmpfs", 0, NULL), "mount /tmp");
	must(lkl_sys_mount("tmpfs", "/run", "tmpfs", 0, NULL), "mount /run");
	/* Reserve stdio fds 0..2 before opening /dev/uinput so guest stdio never
	 * collides with uinput descriptors. */
	for (int i = 0; i < 3; i++)
		must(lkl_sys_open("/dev/null", LKL_O_RDWR, 0), "open /dev/null");
	nx2k_disk_grow_start();

	/* Ensure SIGCHLD is not ignored so nx2_wait_child works cleanly. */
	struct { uint64_t h, f, m; } dfl = { 0, 0, 0 };
	long sa[6] = { 17, (long)&dfl, 0, 8, 0, 0 };
	lkl_syscall(134, sa);

	/* Create the three virtual phone uinput devices inside LKL. */
	struct nx2_phone_input in;
	int rc = nx2_phone_input_open(&in, NULL);
	if (rc != 0) {
		fprintf(stderr, "sim_input_runner: nx2_phone_input_open failed: %d\n", rc);
		return 1;
	}
	printf("SIM_INPUT devices: kbd=%s mouse=%s pad=%s\n",
	       nx2_phone_input_node(&in, NX2_PINP_DEV_KBD),
	       nx2_phone_input_node(&in, NX2_PINP_DEV_MOUSE),
	       nx2_phone_input_node(&in, NX2_PINP_DEV_PAD));
	fflush(stdout);

	if (!nx2_phone_input_node(&in, NX2_PINP_DEV_KBD)[0] ||
	    !nx2_phone_input_node(&in, NX2_PINP_DEV_MOUSE)[0] ||
	    !nx2_phone_input_node(&in, NX2_PINP_DEV_PAD)[0]) {
		fprintf(stderr, "sim_input_runner: missing /dev/input/eventN nodes\n");
		nx2_phone_input_close(&in);
		return 1;
	}

	char *envp[] = {
		"PATH=/system/bin:/usr/bin",
		"HOME=/root",
		"TERM=dumb",
		"LANG=C.UTF-8",
		"USER=root",
		NULL
	};

	int overall_fail = 0;
	if (strcmp(mode, "probe") == 0) {
		install_configs(arg_dir);
		struct cap_buf cap;
		cap_init(&cap);
		struct feeder_arg fa = {
			.in = &in,
			.cap = &cap,
			.ready_file = "/tmp/nx2_probe_ready",
		};
		char *gargv[] = {
			"/usr/bin/nx2_input_probe",
			"--config-dir", "/vendor/usr",
			"--ready-file", "/tmp/nx2_probe_ready",
			"--expect-events",
			"--timeout-ms", "10000",
			NULL
		};
		int status = run_guest(gargv, envp, feed_probe_events, &fa, &cap);
		if (status != 0) {
			fprintf(stderr, "sim_input_runner: nx2_input_probe exited %d\n", status);
			overall_fail = 1;
		}
		if (assert_contains("probe", cap.data, "PROBE configs_ok") != 0 ||
		    assert_contains("probe", cap.data, "PROBE live_events status=PASS") != 0)
			overall_fail = 1;
		struct nx2_phone_input_stats st;
		nx2_phone_input_stats(&in, &st);
		printf("SIM_INPUT probe stats: kbd=%llu mouse=%llu pad=%llu syn=%llu modes=%u errs=%llu\n",
		       (unsigned long long)st.kbd_events, (unsigned long long)st.mouse_events,
		       (unsigned long long)st.pad_events, (unsigned long long)st.syn_reports,
		       st.mode_switches, (unsigned long long)st.write_errors);
		if (st.write_errors != 0 || st.kbd_events == 0 || st.mouse_events == 0 ||
		    st.pad_events == 0 || st.syn_reports == 0 || st.mode_switches < 2)
			overall_fail = 1;
		cap_free(&cap);
	} else if (strcmp(mode, "getevent") == 0) {
		install_package_getevent(arg_dir);

		/* Pass 1: real getevent -i lists all 3 virtual devices and their capabilities. */
		struct cap_buf cap_i;
		cap_init(&cap_i);
		char *argv_i[] = { "/system/bin/getevent", "-i", NULL };
		int st_i = run_guest(argv_i, envp, NULL, NULL, &cap_i);
		if (st_i != 0) {
			fprintf(stderr, "sim_input_runner: getevent -i exited %d\n", st_i);
			overall_fail = 1;
		}
		if (assert_contains("getevent -i", cap_i.data, "NX2Phone Keyboard") != 0 ||
		    assert_contains("getevent -i", cap_i.data, "product   2011") != 0 ||
		    assert_contains("getevent -i", cap_i.data, "NX2Phone Mouse") != 0 ||
		    assert_contains("getevent -i", cap_i.data, "product   2012") != 0 ||
		    assert_contains("getevent -i", cap_i.data, "REL (0002):") != 0 ||
		    assert_contains("getevent -i", cap_i.data, "NX2Phone Controller") != 0 ||
		    assert_contains("getevent -i", cap_i.data, "product   2013") != 0 ||
		    assert_contains("getevent -i", cap_i.data, "ABS (0003):") != 0)
			overall_fail = 1;
		cap_free(&cap_i);

		/* Pass 2: real getevent -l -c 34 captures live events from all 3 devices through SYN_REPORT. */
		struct cap_buf cap_l;
		cap_init(&cap_l);
		struct feeder_arg fa = { .in = &in, .cap = &cap_l, .for_getevent = 1 };
		char *argv_l[] = { "/system/bin/getevent", "-l", "-c", "34", NULL };
		int st_l = run_guest(argv_l, envp, feed_getevent_events, &fa, &cap_l);
		if (st_l != 0) {
			fprintf(stderr, "sim_input_runner: getevent -l exited %d\n", st_l);
			overall_fail = 1;
		}
		char p0[80], p1[80], p2[80];
		snprintf(p0, sizeof(p0), "%s:", nx2_phone_input_node(&in, NX2_PINP_DEV_KBD));
		snprintf(p1, sizeof(p1), "%s:", nx2_phone_input_node(&in, NX2_PINP_DEV_MOUSE));
		snprintf(p2, sizeof(p2), "%s:", nx2_phone_input_node(&in, NX2_PINP_DEV_PAD));
		if (assert_contains("getevent -l", cap_l.data, p0) != 0 ||
		    assert_contains("getevent -l", cap_l.data, p1) != 0 ||
		    assert_contains("getevent -l", cap_l.data, p2) != 0 ||
		    assert_contains("getevent -l", cap_l.data, "KEY_Q") != 0 ||
		    assert_contains("getevent -l", cap_l.data, "KEY_ENTER") != 0 ||
		    assert_contains("getevent -l", cap_l.data, "REL_X") != 0 ||
		    assert_contains("getevent -l", cap_l.data, "REL_Y") != 0 ||
		    assert_contains("getevent -l", cap_l.data, "REL_WHEEL") != 0 ||
		    assert_contains("getevent -l", cap_l.data, "BTN_MOUSE") != 0 ||
		    assert_contains("getevent -l", cap_l.data, "BTN_GAMEPAD") != 0 ||
		    assert_contains("getevent -l", cap_l.data, "ABS_X") != 0 ||
		    assert_contains("getevent -l", cap_l.data, "ABS_HAT0Y") != 0 ||
		    assert_contains("getevent -l", cap_l.data, "KEY_HOMEPAGE") != 0 ||
		    assert_contains("getevent -l", cap_l.data, "EV_SYN") != 0 ||
		    assert_contains("getevent -l", cap_l.data, "SYN_REPORT") != 0)
			overall_fail = 1;
		cap_free(&cap_l);

		struct nx2_phone_input_stats st;
		nx2_phone_input_stats(&in, &st);
		printf("SIM_INPUT getevent stats: kbd=%llu mouse=%llu pad=%llu syn=%llu modes=%u errs=%llu\n",
		       (unsigned long long)st.kbd_events, (unsigned long long)st.mouse_events,
		       (unsigned long long)st.pad_events, (unsigned long long)st.syn_reports,
		       st.mode_switches, (unsigned long long)st.write_errors);
		if (st.write_errors != 0)
			overall_fail = 1;
	} else {
		fprintf(stderr, "sim_input_runner: unknown mode \"%s\"\n", mode);
		overall_fail = 1;
	}

	nx2_phone_input_close(&in);
	nx2k_disk_grow_stop();
	lkl_sys_sync();
	if (nx2_guest_drain(5000))
		overall_fail = 1;
	(void)lkl_sys_mount(NULL, "/", NULL, LKL_MS_REMOUNT | LKL_MS_RDONLY, NULL);
	nx2_sigtramp_close();
	nx2_image_cache_clear();
	nx2k_stop();
	nx2_blk_close(b);
	nx2diag_close(overall_fail ? "input test failed" : "normal");
	return overall_fail ? 1 : 0;
}
