/* SPDX-License-Identifier: GPL-2.0-or-later
 * What the developer's PC can do with the running phone (remote.h).
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * A connection of the bridge never calls the phone's kernel itself: it would
 * become one of its tasks and still be one when the kernel has stopped. What
 * needs the kernel runs on a thread of its own (in_phone), and remote_phone(0)
 * waits until none is left.
 */
#include "remote.h"

#ifdef NX2P_DEV
#include <stdlib.h>
#include <string.h>
#include <lkl.h>
#include <lkl_host.h>

#include "bridge.h"
#include "buffers.h"
#include "control.h"
#include "../host/common/gpu_egl.h"
#include "../rt/rt.h"
#include "nx2flight.h"
#include "nx2host.h"
#include "nx2hw.h"
#include "nx2p_log.h"
#include "picture.h"
#include "stage.h"

#define PH(x) NX2P_STAGE "." x
enum { SHELLS = 2, SHELL_MOST = 4 << 20, W = NX2P_SCR_DEFAULT_W, H = NX2P_SCR_DEFAULT_H };

static char own[300];
static int up, inside, again;
static long shell_pid[SHELLS];

static void bad(struct nx2p_bridge_answer *a, const char *why) { nx2p_snprintf(a->error, sizeof(a->error), "%s", why); }

/* ---- threads that may talk to the phone's kernel ---- */
static int in_phone(void (*fn)(void *), void *arg)
{
	nx2h_thread_t t;
	int rc = -1;
	__atomic_add_fetch(&inside, 1, __ATOMIC_ACQ_REL);
	if (__atomic_load_n(&up, __ATOMIC_ACQUIRE) && !nx2h_thread_create(&t, fn, arg, NULL, 256 * 1024, -1))
		rc = nx2h_thread_join(t) ? -1 : 0;
	__atomic_sub_fetch(&inside, 1, __ATOMIC_ACQ_REL);
	return rc;
}

/* ---- commands in the phone ---- */
struct shell {
	struct nx2p_bridge_answer *a;
	const char *command;
	int seconds;
};

/* Where init is, or it would see neither binder nor the modules, and among its
 * processes, or its /proc/self would lead nowhere. */
static void shell_main(void *arg)
{
	static char how[] = "exec 3> \"$NX2OUT\" 2> /dev/null < /dev/null; for p in /proc/[0-9]*; do read -r n < $p/comm && [ \"$n\" = init ] && break; done; "
			    "exec toybox nsenter -t ${p#/proc/} -m -p -- /system/bin/sh -c 'eval \"$NX2CMD\" >&3 2>&1 3>&-' 3>&3";   /* without the last one mksh keeps it to itself */
	struct shell *s = arg;
	int k = 0, st = 0, late = 0;
	uint64_t over = 0;              /* when the shell had ended */
	long expected = 0;
	while (k < SHELLS && !__atomic_compare_exchange_n(&shell_pid[k], &expected, -1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
		expected = 0;
		k++;
	}
	if (k == SHELLS) {
		bad(s->a, "two commands run already");
		return;
	}
	char pipe[32], out[48];
	const size_t need = strlen(s->command) + 16;
	char *cmd = malloc(need), *b = malloc(SHELL_MOST + 32);
	nx2p_snprintf(pipe, sizeof(pipe), "/dev/nx2sh.%d", k);
	nx2p_snprintf(out, sizeof(out), "NX2OUT=%s", pipe);
	lkl_sys_unlink(pipe);
	long fd = lkl_sys_mknod(pipe, LKL_S_IFIFO | 0600, 0);
	if (!fd)        /* for both directions: it never says that nobody writes any more */
		fd = lkl_sys_open(pipe, LKL_O_RDWR | LKL_O_NONBLOCK | LKL_O_CLOEXEC, 0);
	if (!cmd || !b || fd < 0) {
		bad(s->a, "no memory or no pipe for it");
		goto done;
	}
	nx2p_snprintf(cmd, need, "NX2CMD=%s", s->command);
	char *envp[] = { "PATH=/system/bin:/vendor/bin", "HOME=/data", "TERM=dumb", "ANDROID_DATA=/data", "ANDROID_ROOT=/system", cmd, out, NULL };
	char *argv[] = { "/system/bin/sh", "-c", how, NULL };
	size_t n = 0;
	const long pid = nx2_spawn_session(argv[0], argv, envp);
	if (pid <= 0) {
		bad(s->a, "the phone starts no shell");
		goto done;
	}
	__atomic_store_n(&shell_pid[k], pid, __ATOMIC_RELEASE);
	const uint64_t end = nx2h_monotonic_ns() + (uint64_t)s->seconds * 1000000000ULL;
	for (;;) {
		char rest[4096];
		const size_t room = SHELL_MOST - n;
		long r = lkl_sys_read((unsigned)fd, room ? b + n : rest, room ? room : sizeof(rest));
		const uint64_t now = nx2h_monotonic_ns();
		if (r > 0)
			n += room ? (size_t)r : 0;
		/* its last words are in the pipe; what a child of it goes on saying nobody waits for */
		if (over && (r <= 0 || now - over > 300000000ULL))
			break;
		if (!over && nx2_wait_child(pid, &st, 1 /* WNOHANG */)) {
			over = now;
			continue;
		}
		if (!over && !late && (now > end || !__atomic_load_n(&up, __ATOMIC_ACQUIRE))) {
			late = 1;
			(void)nx2_signal_session((int)pid, 9);
		}
		if (r <= 0)
			nx2h_sleep_ns(3000000);
	}
	n += (size_t)nx2p_snprintf(b + n, 32, "\n[status %d%s]\n", (st & 0x7f) ? 128 + (st & 0x7f) : (st >> 8) & 0xff, late ? ", time over" : "");
	s->a->data = b;
	s->a->size = n;
	b = NULL;
done:
	if (fd >= 0)
		lkl_sys_close((unsigned)fd);
	lkl_sys_unlink(pipe);
	free(cmd);
	free(b);
	__atomic_store_n(&shell_pid[k], 0, __ATOMIC_RELEASE);
}

static void shell(struct nx2p_bridge_answer *a, int seconds, const char *command)
{
	struct shell s = { a, command, seconds < 1 ? 20 : seconds };
	if (in_phone(shell_main, &s))
		bad(a, "the phone does not run");
}

/* ---- the screen ---- */
static void picture(struct nx2p_bridge_answer *a, unsigned divisor)
{
	static int busy;
	if (!stage_gpu_on || __atomic_exchange_n(&busy, 1, __ATOMIC_ACQ_REL)) {
		bad(a, "there is no picture yet, or somebody else takes one");
		return;
	}
	if (divisor < 1 || divisor > 4)
		divisor = 1;
	uint32_t *px = malloc(W * H * 4);
	char *out = malloc(W * H * 4 / (divisor * divisor) + 32);
	int rc = px && out ? 0 : -1;
	if (!rc) {
		nx2_buffers_capture_now();
		rc = -1;
		for (int ms = 0; rc && ms < 4000; ms += 10) {
			nx2h_sleep_ns(10000000);
			if (ms == 300) {        /* the phone may have to draw it again */
				struct nx2p_bridge_answer none = { 0 };
				shell(&none, 5, "service call SurfaceFlinger 1004 >/dev/null");
				free(none.data);
			}
			rc = nx2_buffers_read_presented(px, W * H * 4, NULL, NULL);
		}
	}
	if (rc) {
		bad(a, "no picture came");
		free(out);
	} else {
		const unsigned w = W / divisor, h = H / divisor;
		size_t n = (size_t)nx2p_snprintf(out, 32, "RGBA %u %u\n", w, h);
		for (unsigned y = 0; y < h; y++)
			for (unsigned x = 0; x < w; x++, n += 4)
				memcpy(out + n, &px[(size_t)y * divisor * W + (size_t)x * divisor], 4);
		a->data = out;
		a->size = n;
	}
	free(px);
	__atomic_store_n(&busy, 0, __ATOMIC_RELEASE);
}

/* ---- numbers ---- */
static size_t status(char *b, size_t size)
{
	struct nx2h_stats m;
	struct nx2_buffers_stats g = { 0 };
	const struct nx2h_info *hi = nx2h_info();
	unsigned fps10, p95, longest;
	nx2h_stats(&m);
	picture_pace(&fps10, &p95, &longest);
	struct nx2h_egl_counts e = { 0 };
	if (stage_gpu_on) {
		nx2_buffers_stats(&g);
		nx2h_egl_counts(&e);
	}
	int n = nx2p_snprintf(b, size, "stage=%s\nprofile=%s\nphone=%d\npictures=%u\nfps=%u.%u\ngap_p95_ms=%u.%u\ngap_max_ms=%u\npictures_dropped=%llu\ngame=%d\nmem_total_mib=%llu\n"
			      "mem_used_mib=%llu\nmem_free_mib=%llu\npool_free_mib=%llu\npool_largest_mib=%llu\nhost_used_mib=%llu\nsysres_kib=%llu/%llu\n"
			      "images=%d/%d\nhost_threads=%d/%d\nenomem=%llu\npc_connected=%d\npicture_buffers=%llu\npicture_buffers_mib=%llu+%llu\n"
			      "graphics_programs=%u\ngraphics_contexts=%u\ngraphics_surfaces=%u\ngraphics_syncs=%u+%u\ngraphics_textures=%u\n"
			      "graphics_framebuffers=%u\ngraphics_vertices=%u\ngraphics_shaders=%u\n",
			      NX2P_STAGE, hi->profile, up, picture_shown, fps10 / 10, fps10 % 10, p95 / 1000, p95 / 100 % 10, longest / 1000,
			      (unsigned long long)g.presents_dropped, control_game(),
			      (unsigned long long)(hi->mem_total >> 20), (unsigned long long)(m.mem_used >> 20), (unsigned long long)(m.mem_free >> 20),
			      (unsigned long long)(m.pool_free >> 20), (unsigned long long)(m.pool_largest >> 20), (unsigned long long)(m.host_used >> 20),
			      (unsigned long long)(m.sysres_used >> 10),
			      (unsigned long long)(hi->sysres_total >> 10), m.image_maps, hi->max_image_maps, m.threads, hi->thread_limit,
			      (unsigned long long)m.failures_enomem, nx2p_bridge_users(), (unsigned long long)g.live_count,
			      (unsigned long long)(g.cpu_bytes >> 20), (unsigned long long)(g.tex_bytes >> 20), e.programs, e.contexts, e.surfaces,
			      e.syncs, e.fences, e.textures + e.renderbuffers, e.framebuffers, e.buffers, e.shaders);
	return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

static void top_main(void *arg)
{
	struct nx2p_bridge_answer *a = arg;
	if ((a->data = malloc(16384)) && !nx2_cpu_top((int)a->size, a->data, 16384)) {
		a->size = strlen(a->data);
		return;
	}
	free(a->data);
	a->data = NULL;
	bad(a, "not now");
}

static void programs(struct nx2p_bridge_answer *a)
{
	enum { MOST = 256, LINE = 160 };
	int pids[MOST];
	const int n = nx2_guest_pids(pids, MOST);
	char *b = malloc(MOST * LINE), name[96];
	size_t l = 0;
	for (int i = 0; b && i < n; i++) {
		long c = nx2_proc_cmdline(pids[i], name, sizeof(name) - 1);
		name[c > 0 ? c : 0] = 0;
		if (!name[0] && !nx2_proc_exe(pids[i], name, sizeof(name)))
			continue;
		l += (size_t)nx2p_snprintf(b + l, LINE, "%d %s\n", pids[i], name);
	}
	a->data = b;
	a->size = l;
}

struct maps { struct nx2p_bridge_answer *a; int pid; };
static void maps_main(void *arg)
{
	struct maps *m = arg;
	char *text = NULL;
	const long n = nx2_proc_maps(m->pid, &text);
	if (n < 0)
		bad(m->a, "there is no such program");
	m->a->data = text;
	m->a->size = n > 0 ? (size_t)n : 0;
}

/* ---- the commands ---- */
static void done(struct nx2p_bridge_answer *a, int rc)
{
	if (rc)
		bad(a, rc == -2 ? "the phone's main thread does not come round" : "the phone does not take it");
}

static int command(struct nx2p_bridge_answer *a, int argc, char **argv)
{
	const char *c = argv[0];
	int v[5] = { 0 };
	for (int i = 0; i < 5 && i + 1 < argc; i++)
		v[i] = (int)strtol(argv[i + 1], NULL, 0);
	if (!strcmp(c, "SH") && argc == 3)
		shell(a, v[0], argv[2]);
	else if (!strcmp(c, "SHOT"))
		picture(a, argc > 1 ? (unsigned)v[0] : 1);
	else if (!strcmp(c, "TOUCH") && argc == 6)
		done(a, control_remote(CONTROL_TOUCH, v));
	else if (!strcmp(c, "KEY") && argc == 2)
		done(a, control_remote(CONTROL_KEY, v));
	else if (!strcmp(c, "PAD") && argc == 3)
		done(a, control_remote(CONTROL_PAD, v));
	else if (!strcmp(c, "SIDE") && argc == 2)
		done(a, control_remote(CONTROL_SIDE, v));
	else if (!strcmp(c, "INPUT") && argc == 2)
		done(a, control_remote(CONTROL_INPUT, v));
	else if (!strcmp(c, "MEM") || !strcmp(c, "DUMP")) {
		nx2h_report("asked by the PC");
		nx2_dump_memory("asked by the PC", 8);
		if (c[0] == 'D')
			nx2_dump_threads("asked by the PC");
	} else if (!strcmp(c, "TRACE") && argc == 2) {
		nx2flight_trace(v[0] != 0);
	} else if (!strcmp(c, "PROCS")) {
		programs(a);
	} else if (!strcmp(c, "MAPS") && argc == 2) {
		struct maps m = { a, v[0] };
		if (in_phone(maps_main, &m))
			bad(a, "the phone does not run");
	} else if (!strcmp(c, "TOP")) {
		a->size = v[0] < 50 || v[0] > 10000 ? 1000 : (size_t)v[0];
		if (in_phone(top_main, a))
			bad(a, "the phone does not run");
		if (a->error[0])
			a->size = 0;
	} else if (!strcmp(c, "QUIT") || !strcmp(c, "RESTART")) {
		__atomic_store_n(&again, c[0] == 'R', __ATOMIC_RELEASE);
		done(a, control_remote(CONTROL_QUIT, v));
	} else {
		return 0;
	}
	return 1;
}

/* ---- the way there ---- */
static int network(void)
{
	uint32_t a, b;
	nx2h_net_keepalive_start();     /* the game may not need the network, we do */
	return nx2h_net_init(&a, &b);
}

static int phone_open(const char *path, int write) { return nx2_guest_fopen(path, write); }

static const struct nx2p_bridge_ops ops = {
	.command = command, .status = status, .network = network, .address = nx2h_net_address, .in_phone = in_phone,
	.open = phone_open, .io = nx2_guest_fio, .size = nx2_guest_fsize, .close = nx2_guest_fclose, .rename = nx2_guest_frename,
};

void remote_start(const char *self)
{
	nx2p_snprintf(own, sizeof(own), "%s", self ? self : "");
#ifdef NX2_SWITCH2
	(void)nx2p_bridge_start(&ops, "sdmc:/switch/" NX2P_FOLDER, NX2P_DIAG_ROOT);
#else
	(void)nx2p_bridge_start(&ops, nx2h_app_dir(), nx2h_diag_dir());
#endif
}

void remote_phone(int on)
{
	__atomic_store_n(&up, on, __ATOMIC_RELEASE);
	/* A command that still runs sees it and ends its shell. A file that is on its way to a PC that is gone does not. */
	for (int ms = 0; !on && __atomic_load_n(&inside, __ATOMIC_ACQUIRE); ms += 10) {
		if (ms == 1000)
			nx2p_bridge_hang_up();
		if (ms == 5000)
			nx2p_log(NX2P_RUNTIME, NX2P_K, PH("REMOTE"), "WARN", "a command of the PC does not end");
		nx2h_sleep_ns(10000000);
	}
}

void remote_stop(void) { nx2p_bridge_stop(); }

const char *remote_again(void) { return __atomic_load_n(&again, __ATOMIC_ACQUIRE) && own[0] ? own : NULL; }
#endif
