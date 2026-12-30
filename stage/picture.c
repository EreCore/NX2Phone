/* SPDX-License-Identifier: GPL-2.0-or-later
 * Programs of the phone system that draw: starts them, takes what they say
 * into the log, counts the pictures that reach the screen and saves a few of
 * them beside the logs as they were given to it.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <stdlib.h>
#include <string.h>
#ifdef NX2_SWITCH2
#include <switch.h>
#else
#include <unistd.h>
#endif
#include <lkl.h>

#include "animation.h"
#include "app.h"
#include "buffers.h"
#include "control.h"
#include "memory.h"
#include "net.h"
#include "nx2blk.h"
#include "nx2host.h"
#include "nx2p_log.h"
#include "nx2p_commit.h"
#include "nx2p_plat.h"
#include "picture.h"
#include "secret.h"
#include "status.h"
#include "apps.h"
#include "rt.h"
#include "stage.h"

extern int nx2h_egl_reap(void) __attribute__((weak));   /* host/common/gpu_egl.c */

#define PH(x) NX2P_STAGE "." x
#define say stage_say
#ifdef NX2P_DEV
#define NX2P_EDITION NX2P_NAME " Dev"
#else
#define NX2P_EDITION NX2P_NAME
#endif
#define PICTURES 20000
#define FIRST_WITHIN 150        /* seconds: nothing is shown after that, so it ends */
#ifdef NX2_SIM
#define EXIT_GRACE_NS 10000000000ULL   /* QEMU with memory tracing can take >5 s to tear down Android */
#else
#define EXIT_GRACE_NS 5000000000ULL
#endif
#define TRIES 4                 /* so often the program that shows pictures may end */
#define W NX2P_SCR_DEFAULT_W
#define H NX2P_SCR_DEFAULT_H

static uint64_t start_ns, first_ns, last_ns;    /* of the first program, the first and the latest picture */
volatile unsigned picture_shown;
static uint32_t gaps[PICTURES];                 /* us between two pictures */
int picture_died, picture_rc = -1;
static int saved, peak;
static char why[200], fatal[120];               /* why it ended early; the latest fatal line of the log */

/* on the last thread of a program that has ended */
static unsigned shows_ended;
static void ended(int pid, const char *exe, int status)
{
	static const char shows[] = "/surfaceflinger";
	size_t n = strlen(exe), m = sizeof(shows) - 1;
	(void)pid;
	/* by a signal: its handler starts another process of the same name, which just exits */
	if (status & 0x7f && n >= m && !strcmp(exe + n - m, shows))
		__atomic_add_fetch(&shows_ended, 1, __ATOMIC_RELEASE);
}

/* on the thread that shows the pictures */
static void on_picture(uint64_t seq, uint64_t id, uint32_t crc, uint64_t ns, void *user)
{
	(void)seq, (void)id, (void)crc, (void)user;
	unsigned n = picture_shown;
	if (!n)
		__atomic_store_n(&first_ns, ns, __ATOMIC_RELEASE);
	else            /* the latest 20000, five minutes and a half */
		gaps[(n - 1) % PICTURES] = (uint32_t)((ns - last_ns) / 1000);
	last_ns = ns;
	__atomic_store_n(&picture_shown, n + 1, __ATOMIC_RELEASE);
}

static int by_size(const void *a, const void *b);

void picture_pace(unsigned *fps10, unsigned *p95, unsigned *longest)
{
	static uint32_t g[512];
	const uint64_t now = nx2h_monotonic_ns();
	const unsigned shown = __atomic_load_n(&picture_shown, __ATOMIC_ACQUIRE);
	unsigned n = 0;
	uint64_t back = shown ? (now - last_ns) / 1000 : 0;     /* since the latest one: a pause that lasts counts too */
	*fps10 = *p95 = 0;
	*longest = (unsigned)(back < 4000000000ULL ? back : 4000000000U);
	for (unsigned i = shown < 2 ? 0 : shown - 1; i > 0 && n < sizeof(g) / sizeof(g[0]) && back < 5000000; i--) {
		g[n] = gaps[(i - 1) % PICTURES];
		back += g[n++];
	}
	if (!n)
		return;
	qsort(g, n, sizeof(*g), by_size);
	*fps10 = (unsigned)((uint64_t)n * 10000000ULL / (back ? back : 1));
	*p95 = g[n * 95 / 100];
	if (g[n - 1] > *longest)
		*longest = g[n - 1];
}

#ifndef NX2P_RELEASE    /* what is on somebody's phone is nobody's business, and each costs the console a tenth of a second */
/* ---- pictures as files: BMP, which every PC and phone opens ---- */
static void put32(uint8_t *p, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		p[i] = (uint8_t)(v >> 8 * i);
}

static void save_picture(const uint32_t *px, uint64_t number)
{
	enum { HEAD = 54, ROW = (W * 3 + 3) & ~3u, SIZE = HEAD + ROW * H };
	static uint8_t *b;   /* the whole file: written row by row the card took eleven seconds for it */
	char p[320];
	struct nx2p_step s;
	struct plat_file f = { 0 };
	nx2p_snprintf(p, sizeof(p), "%s/picture-%05llu.bmp", nx2p_log_dir(), (unsigned long long)number);
	nx2p_begin(&s, NX2P_GPU, PH("PICTURE"), "save %s", p);
	if (!b && !(b = malloc(SIZE))) {
		(void)nx2p_end(&s, 0, 0, "no memory for it");
		return;
	}
	memset(b, 0, HEAD);
	b[0] = 'B';
	b[1] = 'M';
	put32(b + 2, SIZE);
	put32(b + 10, HEAD);
	put32(b + 14, 40);
	put32(b + 18, W);
	put32(b + 22, (uint32_t)-(int32_t)H);   /* the first row on top */
	b[26] = 1;
	b[28] = 24;
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++) {
			uint32_t v = px[y * W + x];
			uint8_t *to = b + HEAD + y * ROW + 3 * x;
			to[0] = (uint8_t)(v >> 16);
			to[1] = (uint8_t)(v >> 8);
			to[2] = (uint8_t)v;
		}
	uint32_t e = plat_open(&f, p);
	if (!e)
		e = plat_write(&f, 0, b, SIZE, 1);
	plat_close(&f);
	saved += !nx2p_end(&s, !e, e, "picture %llu", (unsigned long long)number);
}

/* asks for one at certain times after the first picture and saves it once it is there */
static void pictures(void)
{
#ifdef NX2_SWITCH2
	/* On Switch 2 each BMP readback + 2.7 MB fsync freezes the main/GPU thread ~150 ms.
	 * Capture only two early boot/homescreen frames so apps and games never stutter. */
	static const uint16_t when[] = { 4, 45 };   /* seconds */
#else
	static const uint16_t when[] = { 1, 4, 12, 40, 80, 120, 160, 200, 240, 280, 340, 400, 500, 600 };   /* seconds */
#endif
	static uint32_t *px;
	static size_t next;
	static uint64_t have;
	uint64_t t = __atomic_load_n(&first_ns, __ATOMIC_ACQUIRE), n = 0;
	if (!t || (!px && !(px = malloc(W * H * 4))))
		return;
	if (next < sizeof(when) / sizeof(*when) && nx2h_monotonic_ns() - t > when[next] * 1000000000ULL) {
		nx2_buffers_capture_next();
		next++;
	}
	if (next && !nx2_buffers_read_presented(px, W * H * 4, &n, NULL) && n != have) {
		have = n;
		save_picture(px, n);
	}
}

#endif

/* ---- what the guests say ---- */
static void one_line(char *l)
{
	static char before[300];
	static unsigned again;
	if (!strncmp(l, before, sizeof(before) - 1)) {   /* some say the same with every picture */
		again++;
		return;
	}
	if (again)
		nx2p_log(NX2P_GUEST, NX2P_N, PH("LOG"), "OUT", "(%u times more)", again);
	again = 0;
	nx2p_snprintf(before, sizeof(before), "%s", l);
	status_line(!strncmp(l, "LOG ", 4) ? l + 4 : l);
	animation_line(l);
	if (nx2p_stage.control)
		control_line(l);
	if (!strncmp(l, "LOG ", 4) && l[4] && l[5] == ' ') {
		const char *msg = l + 6;
		/* Drop high-volume Android boot/aconfig debug spam to keep SD writes low. */
		if (l[4] != 'F' && (!strncmp(msg, "SystemServerTiming:", 19) ||
				    !strncmp(msg, "SystemUIBootTiming:", 19) ||
				    !strncmp(msg, "AconfigPackage:", 15) ||
				    strstr(msg, "No service published for: dropbox")))
			return;
		int bad = l[4] == 'E' || l[4] == 'F';
		/* what the program said itself, not the report about its crash */
		if (l[4] == 'F' && strncmp(msg, "DEBUG:", 6) && strncmp(msg, "libc: Fatal signal", 18) && strncmp(msg, "libc: Crash due", 15))
			nx2p_snprintf(fatal, sizeof(fatal), "%s", msg);
		nx2p_log(NX2P_GUEST, l[4] == 'F' ? NX2P_K : NX2P_M, PH("LOG"), l[4] == 'F' ? "FATAL" : bad ? "ERROR" : l[4] == 'W' ? "WARN" : "OUT", "%s", msg);
	} else if (!strncmp(l, "START ", 6)) {
		nx2p_log(NX2P_GUEST, NX2P_K, PH("START"), "OUT", "%s", l + 6);
		picture_died += strstr(l, "crashed") != NULL;
	} else {
		nx2p_log(NX2P_GUEST, NX2P_N, PH("LOG"), "OUT", "%s", l);
	}
}

static int drain(void)
{
	enum { SAID = 999 };                    /* so much goes into one line of ours */
	static char line[4400], b[8192];        /* the longest line Android's log can have fits */
	static size_t n;
	int some = 0;
	/* Keep each drain pass short so input polling never stalls behind logcat bursts. */
	for (long r, most = 12; most-- && (r = lkl_sys_read((unsigned)stage_out, b, sizeof(b))) > 0; some = 1)
		for (long i = 0; i < r; i++) {
			if (b[i] == '\n' || n == sizeof(line) - 1) {
				line[n] = 0;
				secret_hide(line);
				n = strlen(line);
				for (size_t at = 0; at < n; at += SAID) {
					const char next = line[at + SAID < n ? at + SAID : n];
					line[at + SAID < n ? at + SAID : n] = 0;
					one_line(line + at);
					line[at + SAID < n ? at + SAID : n] = next;
				}
				n = 0;
			}
			if (b[i] != '\n')
				line[n++] = b[i];
		}
	return some;
}

int picture_wait_or_key(unsigned ms)
{
	for (unsigned t = 0; t < ms; t += 16) {
		if (nx2p_app_exit_wanted() || (nx2p_keys() & NX2P_KEY_PLUS))
			return 1;
		nx2p_beat();
		nx2h_sleep_ns(16000000);
	}
	return 0;
}

/* The main thread has not come round for a minute: it waits for the kernel, and
 * so does everybody. Nothing the user does arrives any more, not even Plus, and
 * he sat before a dead picture for half an hour (run 0021). The log is on the
 * card; the console closes the game and says so. */
static void stands_still(unsigned seconds)
{
	if (seconds < 60)
		return;
	nx2p_log(NX2P_CRASH, NX2P_K, PH("STANDSTILL"), "ERROR", "nothing has moved for %u s, the program ends itself", seconds);
	nx2p_log_flush();
#ifdef NX2_SWITCH2
	diagAbortWithResult(MAKERESULT(Module_Libnx, 999));
#else
	_exit(75);
#endif
}

/* the phone, whether somebody saw it or not */
static int drew(void)
{
	struct nx2_buffers_stats s;
	nx2_buffers_stats(&s);
	return picture_shown || s.presents_hidden;
}

int picture_run(char *const argv[], unsigned seconds)
{
	static char *envp[] = { "PATH=/system/bin:/vendor/bin", "HOME=/data", "TERM=dumb", NULL };
	struct nx2h_stats m;
	struct nx2p_step s;
	int wst = 0, asked = 0, forced = 0;
	uint64_t told = 0, end = 0, drawn = 0;
	char all[200] = "";
	for (int i = 0; argv[i]; i++)
		nx2p_snprintf(all + strlen(all), sizeof(all) - strlen(all), "%s%s", i ? " " : "", argv[i]);
	nx2p_begin(&s, NX2P_GUEST, PH("START"), "%s", all);
	picture_died = 0;
	why[0] = fatal[0] = 0;
	shows_ended = 0;
	nx2_proc_ended = ended;
	const int gpu = stage_gpu_on;
	if (nx2p_stage.control)
		(void)control_open();   /* says itself if it fails; then Plus ends as everywhere */
	if (gpu) {
		(void)status_open(NX2P_EDITION " " NX2P_BUILD_ID);   /* says itself if it fails; it goes on without */
		(void)animation_open();
	}
	nx2p_on_stall(stands_still);
	start_ns = nx2h_monotonic_ns();
	long pid = nx2_spawn(argv[0], (char **)argv, envp), w = pid < 0 ? pid : 0;
	while (!w) {
		int some = drain();
		nx2p_beat();
		nx2_reap_orphans();
		w = nx2_wait_child(pid, &wst, 1 /* WNOHANG */);
		nx2_reap_threads();
		if (nx2h_fatal_requested())
			return -1;
#ifndef NX2P_RELEASE
		pictures();
#endif
		uint64_t now = nx2h_monotonic_ns();
		animation_poll();
		if (gpu && (picture_shown || animation_plays()))
			status_close();
		else if (gpu && now - drawn > 150000000ULL) {
			drawn = now;
			status_show();
		}
		if (gpu && !asked && !w && !why[0]) {
			unsigned n = __atomic_load_n(&shows_ended, __ATOMIC_ACQUIRE);
			if (n >= TRIES)
				nx2p_snprintf(why, sizeof(why), "The picture service ended %u times. %s", n, fatal);
			else if (now - start_ns > FIRST_WITHIN * 1000000000ULL && !drew())
				nx2p_snprintf(why, sizeof(why), "There was no picture after %d seconds. %s", FIRST_WITHIN, fatal);
			if (why[0]) {
				nx2p_log(NX2P_GUEST, NX2P_K, PH("START"), "ERROR", "%s", why);
				asked = 1;
				end = now;
				lkl_sys_kill((lkl_pid_t)pid, 15);
			}
		}
		apps_poll();
		if (nx2p_stage.memory && !asked && !w)
			memory_poll(now);
		if (nx2p_stage.net && !asked && !w)
			net_poll(now);
		if (now - told > 10000000000ULL) {
			told = now;
			nx2h_stats(&m);
			struct nx2_blk_stats card = { 0 };
			(void)nx2_blk_global_stats(&card);
			peak = m.threads > peak ? m.threads : peak;
			nx2p_log(NX2P_GUEST, NX2P_N, PH("STATE"), "INFO", "%u s: %u pictures, %d host threads, %llu MiB, sysres %llu KiB, %d images mapped (%d at most), %llu blocks, card %llu MiB in %llu reads, %llu ms", (unsigned)((now - start_ns) / 1000000000),
				 picture_shown, m.threads, (unsigned long long)(m.mem_used >> 20), (unsigned long long)(m.sysres_used >> 10), m.image_maps, m.image_maps_peak, (unsigned long long)m.data_maps,
				 (unsigned long long)(card.card_bytes >> 20), (unsigned long long)card.card_reads, (unsigned long long)(card.card_ns / 1000000));
		}
		if (nx2h_egl_reap)
			nx2h_egl_reap();
		if (!asked && !w && (nx2p_app_exit_wanted() || control_poll(now))) {
			asked = 1;
			end = now;
			nx2p_log(NX2P_GUEST, NX2P_K, PH("START"), "INFO", "end asked for");
			lkl_sys_kill((lkl_pid_t)pid, 15);
		}
		if (!w && ((asked && now - end > EXIT_GRACE_NS) || now - start_ns > (seconds + 20ULL) * 1000000000ULL)) {
			/* The last thread can disappear between wait4 and this check.
			 * Its real exit status will be available after the final drain. */
			int live = nx2_guests(0);
			if (!live)
				break;
			nx2p_log(NX2P_GUEST, NX2P_K, PH("START"), "WARN", "it does not end, %d processes are ended", live);
			nx2_dump_threads("does not end");
			forced = nx2_guests(9);
			break;   /* below they get some time for it */
		}
		if (!some && !w)
			nx2h_sleep_ns(2000000);
	}
	for (int i = 0; i < 150 && (nx2_guests(i % 25 == 24 ? 9 : 0) || i < 2); i++) {
		(void)drain();
		nx2_reap_orphans();
		nx2_reap_threads();
		nx2h_sleep_ns(20000000);
	}
	(void)drain();
	if (!w)
		w = nx2_wait_child(pid, &wst, 1 /* WNOHANG */);
	if (nx2p_stage.memory) {
		memory_close();
		nx2p_put_u64(PH("MEMORY"), "memory.ended", memory_ended(), "programs");
	}
	net_end();
	control_close();
	animation_close();
	status_close();
	nx2_proc_ended = NULL;
	nx2p_on_stall(NULL);
	int left = nx2_guests(0);
	picture_rc = pid > 0 && w == pid ? (wst & 0x7f) ? 128 + (wst & 0x7f) : (wst >> 8) & 0xff : -1;
	if (pid <= 0 || forced || left || why[0])   /* it did not start, not end, or was ended for a reason */
		picture_rc = -1;
	(void)nx2p_end(&s, !picture_rc, (uint64_t)(int64_t)(pid < 0 ? pid : picture_rc), "%u pictures, %d processes left%s%s", picture_shown, left, why[0] ? ". " : "", why);
	return picture_rc;
}

void picture_config(struct nx2_buffers_config *cfg)
{
	*cfg = (struct nx2_buffers_config){
		.pace_60hz = -1, .use_external_egl_dpy = 1, .on_present = on_picture,
#ifndef NX2_SWITCH2
		.backend = NX2_BUF_BACKEND_GL_SHARED,   /* Mesa could do more than the console */
		.ppm_dir = getenv("NX2SIM_PPM"),        /* every picture as a file, to look at them */
#endif
	};
}

static int by_size(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
	return (x > y) - (x < y);
}

void picture_results(const char *stage)
{
	const unsigned n = picture_shown > 1 ? picture_shown - 1 < PICTURES ? picture_shown - 1 : PICTURES : 0;
	unsigned late = 0;
	char key[48];
#define KEY(k) (nx2p_snprintf(key, sizeof(key), "%s." k, stage), key)
	nx2p_put_u64(PH("RESULTS"), KEY("pictures"), picture_shown, "");
	nx2p_put_i64(PH("RESULTS"), KEY("services_died"), picture_died, "");
	nx2p_put_i64(PH("RESULTS"), KEY("start_status"), picture_rc, "");
	nx2p_put_i64(PH("RESULTS"), KEY("host_threads"), peak, "");
	if (!picture_shown)
		return;
	nx2p_put_u64(PH("RESULTS"), KEY("first_picture_ms"), (first_ns - start_ns) / 1000000, "ms");
	if (!n)
		return;
	for (unsigned i = 0; i < n; i++)
		late += gaps[i] > 25000;
	nx2p_put_u64(PH("RESULTS"), KEY("pictures_per_1000s"), (uint64_t)(picture_shown - 1) * 1000000000000ULL / (last_ns - first_ns + 1), "");
	qsort(gaps, n, sizeof(*gaps), by_size);
	nx2p_put_u64(PH("RESULTS"), KEY("gap_p50"), gaps[n / 2], "us");
	nx2p_put_u64(PH("RESULTS"), KEY("gap_p99"), gaps[(uint64_t)n * 99 / 100], "us");
	nx2p_put_u64(PH("RESULTS"), KEY("gap_max"), gaps[n - 1], "us");
	nx2p_put_u64(PH("RESULTS"), KEY("late"), late, "");
#undef KEY
}

void picture_say(int good)
{
	if (picture_shown)
		say("%s: %u pictures shown, the first after %u.%u s, %d of them saved", good ? "DONE" : "END", picture_shown,
		    (unsigned)((first_ns - start_ns) / 1000000000), (unsigned)((first_ns - start_ns) / 100000000 % 10), saved);
	else
		say("END: no picture (see the log)");
	if (why[0])
		say("%s", why);
	if (picture_died)
		say("%d services crashed (see the log)", picture_died);
}
