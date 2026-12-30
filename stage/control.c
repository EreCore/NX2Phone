/* SPDX-License-Identifier: GPL-2.0-or-later
 * What the user does, for the phone system (control.h).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "control.h"

#include <stdio.h>
#include <lkl.h>
#include "nx2_pose.h"
#include <stdlib.h>
#include <string.h>
#ifdef NX2_SWITCH2
#include <switch.h>
#endif

#include "app.h"
#include "../gfx/buffers.h"
#include "../gfx/input_phone.h"
#include "../rt/rt.h"
#include "nx2host.h"
#include "nx2hw.h"
#include "nx2p_log.h"
#include "stage.h"

#define PH(x) NX2P_STAGE "." x
#ifdef NX2_SWITCH2
enum { EVERY_NS = 4000000 };      /* 250 Hz on console for smooth mouse/stick/touch */
#else
enum { EVERY_NS = 8000000 };      /* 125 Hz in simulator to preserve scripted timing */
#endif

static struct nx2_phone_input in;
static int open_, wrong;
static uint64_t last;
static uint64_t sensed;           /* control_side(); written by the thread that looks at Plus */
static int up;                    /* nx2start has mounted the shared tmpfs */
static uint64_t home;             /* when the start page came */
static volatile int leaves;       /* somebody wants the phone to end */

/* A command for the phone, where init is, or it would see neither binder nor the modules, and among its processes, or its
 * /proc/self would lead nowhere. What it says is in the kernel's log. Its number; whoever starts it has to wait for it. */
static long in_phone(const char *command, int length)
{
	static char how[] = "for p in /proc/[0-9]*; do read -r n < $p/comm && [ \"$n\" = init ] && break; done; "
		"toybox nsenter -t ${p#/proc/} -m -p -- /system/bin/sh -c 'eval \"$NX2CMD\"' 2>&1 | "
		"while read -r z; do echo \"nx2sh: $z\"; done > /dev/kmsg";
	char cmd[600];
	nx2p_snprintf(cmd, sizeof(cmd), "NX2CMD=%.*s", length, command);
	char *envp[] = { "PATH=/system/bin:/vendor/bin", "HOME=/data", "ANDROID_DATA=/data", "ANDROID_ROOT=/system", cmd, NULL };
	char *argv[] = { "/system/bin/sh", "-c", how, NULL };
	return nx2_spawn(argv[0], argv, envp);
}

static long helpers[8];                 /* commands that are still running: this thread takes them back */

static void helpers_poll(void)
{
	int status;
	for (size_t i = 0; i < sizeof(helpers) / sizeof(helpers[0]); i++)
		if (helpers[i] > 0 && nx2_wait_child(helpers[i], &status, 1 /* WNOHANG */))
			helpers[i] = 0;
}

void control_stop_app(const char *app)
{
	char how[120];
	size_t free_ = 0;
	while (free_ < sizeof(helpers) / sizeof(helpers[0]) && helpers[free_] > 0)
		free_++;
	if (free_ == sizeof(helpers) / sizeof(helpers[0]))
		return;
	if (strspn(app, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.") != strlen(app))
		return;                         /* not a name that a package can have */
	const int n = nx2p_snprintf(how, sizeof(how), "cmd activity stop-app %s", app);
	const long pid = n > 0 && n < (int)sizeof(how) ? in_phone(how, n) : -1;
	helpers[free_] = pid;
	if (pid < 0)
		nx2p_log(NX2P_GUEST, NX2P_N, PH("CONTROL"), "WARN", "%s is not stopped: %ld", app, pid);
}

/* Once for each phone, when its start page is there. A place for a USB keyboard is always plugged in, and so Android
 * took it for the only one that is wanted and showed none on the screen (run 0052). Whoever changes that in the
 * settings later is not contradicted. */
static void first_page(uint64_t now)
{
	static const char once[] = "[ \"$(settings get global nx2_keyboard)\" = 1 ] || "
		"{ settings put secure show_ime_with_hard_keyboard 1 && settings put global nx2_keyboard 1; }";
	static long child;
	static int done;
	int status;
	if (child > 0 && nx2_wait_child(child, &status, 1 /* WNOHANG */))
		child = 0;
	if (done || !home || now - home < 3000000000ULL)
		return;
	done = 1;
	child = in_phone(once, sizeof(once) - 1);
	if (child < 0)
		nx2p_log(NX2P_GUEST, NX2P_N, PH("CONTROL"), "WARN", "the keyboard on the screen: %ld", child);
}

/* One sample, replaced atomically. The guest sees the same tmpfs as nx2start.
 * No processes, settings changes or SD writes on the sensor path. */
static int pose_fd = -1, game_fd = -1, input_fd = -1;
static int last_guest_input_mode = -1;

/* Same private tmpfs as the sensors. Only system_server (uid 1000)
 * can publish the foreground game, display rotation and input mode. */
static int game_poll(uint64_t now)
{
	static uint64_t check;
	if (!up || now < check) return 0;
	check = now + 64000000ULL;
	if (game_fd < 0) {
		game_fd = lkl_sys_open("/nx2/game", LKL_O_RDWR | LKL_O_CREAT | LKL_O_NOFOLLOW, 0600);
		if (game_fd < 0) return game_fd;
		if (lkl_sys_fchown(game_fd, 1000, 1000)) {
			lkl_sys_close(game_fd);
			game_fd = -1;
			return -1;
		}
	}
	if (input_fd < 0) {
		input_fd = lkl_sys_open("/nx2/input", LKL_O_RDWR | LKL_O_CREAT | LKL_O_NOFOLLOW, 0600);
		if (input_fd >= 0 && lkl_sys_fchown(input_fd, 1000, 1000)) {
			lkl_sys_close(input_fd);
			input_fd = -1;
		}
	}
	char state = 0;
	long n = lkl_sys_pread64(game_fd, &state, 1, 0);
	if (n < 0) return (int)n;
	/* 1 to 4: a game is in front, 5 to 8: something else, both with the rotation of the display */
	if (state < 1 || state > 8) state = 0;
	int rc = nx2_phone_input_game(&in, state >= 1 && state <= 4, state ? (state - 1) & 3 : 0);
	if (input_fd >= 0) {
		char raw_imode = 0;
		long m = lkl_sys_pread64(input_fd, &raw_imode, 1, 0);
		unsigned char imode = (unsigned char)raw_imode;
		if (m == 1 && imode <= 2 && (int)imode != last_guest_input_mode) {
			last_guest_input_mode = (int)imode;
			int irc = nx2_phone_input_set_input_mode(&in, (enum nx2_input_mode)imode);
			nx2p_log(NX2P_GUEST, NX2P_K, PH("CONTROL"), irc ? "ERROR" : "INFO",
				 "input mode from guest: %d (%s)", (int)imode,
				 imode == 1 ? "touch" : imode == 2 ? "both" : "controller");
			if (!rc) rc = irc;
		}
	}
	return rc;
}

/* What ConsoleService wants to know, one character for each:
 *   dock  '1': the picture is on a television, and nobody turns it for an app
 *   net   '0': the console finds no network, somebody has to help it
 *   start '0': nobody is to hold the start page, an app needs its memory (front.h) */
static struct sign { const char *path; int is, said; } dock = { "/nx2/dock", 0, -1 }, net = { "/nx2/net", 1, -1 },
	start = { "/nx2/start", 1, -1 };

static void sign_poll(struct sign *s)
{
	const int is = __atomic_load_n(&s->is, __ATOMIC_ACQUIRE);
	if (is == s->said)
		return;
	const long fd = lkl_sys_open(s->path, LKL_O_WRONLY | LKL_O_CREAT | LKL_O_NOFOLLOW, 0644);
	if (fd < 0)
		return;
	if (lkl_sys_pwrite64((unsigned)fd, is ? "1" : "0", 1, 0) == 1)
		s->said = is;
	lkl_sys_close((unsigned)fd);
}

static void signs_poll(uint64_t now)
{
	static uint64_t check;
	if (!up || now < check)
		return;
	check = now + 250000000ULL;
	sign_poll(&dock);
	sign_poll(&net);
	sign_poll(&start);
}

void control_start_page(int wanted) { __atomic_store_n(&start.is, !!wanted, __ATOMIC_RELEASE); }

/* What is in front: "2 org.example", FRONT_* and the app's name, from the system server. A phone whose service does
 * not know this file yet leaves it empty. */
/* A file that ConsoleService writes: made here, so that it is there and belongs to system_server */
static long told_in(const char *path, int *fd, char *text, size_t size)
{
	if (!up)
		return 0;
	if (*fd < 0) {
		*fd = lkl_sys_open(path, LKL_O_RDWR | LKL_O_CREAT | LKL_O_NOFOLLOW, 0600);
		if (*fd < 0)
			return 0;
		if (lkl_sys_fchown((unsigned)*fd, 1000, 1000)) {
			lkl_sys_close((unsigned)*fd);
			*fd = -1;
			return 0;
		}
	}
	return lkl_sys_pread64((unsigned)*fd, text, size, 0);
}

int control_apps(char *text, size_t size)
{
	static int fd = -1;
	const long n = told_in("/nx2/apps", &fd, text, size - 1);
	text[n > 0 ? n : 0] = 0;
	return n > 0;
}

int control_front(char *app, size_t size)
{
	static int fd = -1;
	char line[96];
	app[0] = 0;
	const long n = told_in("/nx2/front", &fd, line, sizeof(line) - 1);
	if (n < 3 || line[0] < '1' || line[0] > '3' || line[1] != ' ')
		return 0;
	line[n] = 0;
	line[strcspn(line, "\n")] = 0;
	nx2p_snprintf(app, size, "%s", line + 2);
	return line[0] - '0';
}

void control_network(int there) { __atomic_store_n(&net.is, !!there, __ATOMIC_RELEASE); }

/* The console's language and time zone, for ConsoleService: once, before the system server is there */
static void region_write(void)
{
	static int done;
	if (!up || done)
		return;
	done = 1;
	char s[64];
	nx2h_region(s, sizeof(s));
	const long fd = lkl_sys_open("/nx2/region", LKL_O_WRONLY | LKL_O_CREAT | LKL_O_NOFOLLOW, 0644);
	if (fd < 0)
		return;
	(void)lkl_sys_write((unsigned)fd, s, strlen(s));
	lkl_sys_close((unsigned)fd);
	nx2p_log(NX2P_GUEST, NX2P_N, PH("REGION"), "INFO", "the console speaks and lives in: %s", s);
}

static void sample_pose(float x, float y, float z, int side)
{
	union nx2_pose p = { .v = { (int16_t)(x * 1000), (int16_t)(y * 1000), (int16_t)(z * 1000), (int16_t)side } };
	__atomic_store_n(&sensed, p.bits, __ATOMIC_RELEASE);
}

#ifdef NX2P_DEV
/* ---- what the PC wants (remote.c) ---- */
static struct {
	int taken;                      /* somebody asks: 1 */
	int state;                      /* FAR_* */
	int what, v[5], rc;
	uint64_t since;                 /* when the main thread began with it */
} far_;
enum { FAR_NONE, FAR_ASKED, FAR_BEGUN, FAR_DONE };
static int far_side = -1;               /* 0 to 3: the console is held that way, whatever its sensor says */

int control_remote(int what, const int v[5])
{
	const uint64_t begin = nx2h_monotonic_ns();
	int zero = 0, rc = -2;
	while (!__atomic_compare_exchange_n(&far_.taken, &zero, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
		zero = 0;
		if (nx2h_monotonic_ns() - begin > 20000000000ULL)
			return -2;
		nx2h_sleep_ns(4000000);
	}
	far_.what = what;
	memcpy(far_.v, v, sizeof(far_.v));
	__atomic_store_n(&far_.state, FAR_ASKED, __ATOMIC_RELEASE);
	/* it has five seconds to begin, and then as long as the gesture lasts */
	const uint64_t asked = nx2h_monotonic_ns();
	for (;;) {
		const int st = __atomic_load_n(&far_.state, __ATOMIC_ACQUIRE);
		if (st == FAR_DONE) {
			rc = far_.rc ? -1 : 0;
			break;
		}
		if (nx2h_monotonic_ns() - asked > (st == FAR_ASKED ? 5000000000ULL : 40000000000ULL))
			break;
		nx2h_sleep_ns(2000000);
	}
	__atomic_store_n(&far_.state, FAR_NONE, __ATOMIC_RELEASE);
	__atomic_store_n(&far_.taken, 0, __ATOMIC_RELEASE);
	return rc;
}

/* On the main thread. 1: it moves a finger or holds a button just now, and the
 * console's own controls have to wait. */
static int far_poll(uint64_t now)
{
	const int st = __atomic_load_n(&far_.state, __ATOMIC_ACQUIRE), *v = far_.v;
	if (st != FAR_ASKED && st != FAR_BEGUN)
		return 0;
	if (st == FAR_ASKED) {
		far_.since = now;
		__atomic_store_n(&far_.state, FAR_BEGUN, __ATOMIC_RELEASE);
	}
	const int ms = (int)((now - far_.since) / 1000000);
	int rc = 0, go_on = 0;
	switch (far_.what) {
	case CONTROL_TOUCH: {
		const int all = v[4] < 1 ? 1 : v[4] > 30000 ? 30000 : v[4], t = ms < all ? ms : all;
		const struct nx2_touch_point at = { .finger_id = 77, .x = v[0] + (v[2] - v[0]) * t / all, .y = v[1] + (v[3] - v[1]) * t / all };
		const enum nx2_input_mode as_set = in.input_mode;
		in.input_mode = NX2_INPUT_MODE_BOTH;    /* it counts even if the user has turned the screen off */
		go_on = ms < all;
		rc = nx2_phone_input_touch_frame(&in, &at, 1);
		if (!go_on)
			rc = nx2_phone_input_touch_frame(&in, NULL, 0) ? -1 : rc;
		in.input_mode = as_set;
		break;
	}
	case CONTROL_KEY:
		go_on = ms < 60;
		if (st == FAR_ASKED || !go_on)
			rc = nx2_phone_input_key(&in, (uint16_t)v[0], st == FAR_ASKED);
		break;
	case CONTROL_PAD: {
		struct nx2_pad_frame f = { .buttons = (uint32_t)v[0] };
		go_on = ms < (v[1] < 40 ? 40 : v[1] > 30000 ? 30000 : v[1]);
		if (!go_on)
			f.buttons = 0;
		rc = nx2_phone_input_pad(&in, &f, EVERY_NS);
		break;
	}
	case CONTROL_SIDE:
		far_side = v[0] >= 0 && v[0] < 4 ? v[0] : -1;
		break;
	case CONTROL_INPUT:
		rc = v[0] >= 0 && v[0] <= 2 ? nx2_phone_input_set_input_mode(&in, (enum nx2_input_mode)v[0]) : -1;
		break;
	case CONTROL_QUIT:
		__atomic_store_n(&leaves, 1, __ATOMIC_RELEASE);
		nx2p_log(NX2P_GUEST, NX2P_K, PH("CONTROL"), "INFO", "the PC wants the phone to end");
		break;
	default:
		rc = -1;
	}
	if (rc || !go_on) {
		far_.rc = rc;
		__atomic_store_n(&far_.state, FAR_DONE, __ATOMIC_RELEASE);
	}
	return 1;
}
#else
enum { far_side = -1 };
static int far_poll(uint64_t now) { (void)now; return 0; }
#endif

static void pose_poll(uint64_t now)
{
	static uint32_t turned;
	static int held = -1, manual = -1;
	static uint64_t written, retry;
	if (pose_fd < 0) {
		if (!up || now < retry)
			return;
		retry = now + 1000000000ULL;
		pose_fd = lkl_sys_open(NX2_POSE, LKL_O_WRONLY | LKL_O_CREAT | LKL_O_NOFOLLOW, 0644);
		if (pose_fd < 0) {
			nx2p_log(NX2P_GUEST, NX2P_N, PH("CONTROL"), "ERROR", "pose open: %d", pose_fd);
			return;
		}
	}
	union nx2_pose p = { .bits = __atomic_load_n(&sensed, __ATOMIC_ACQUIRE) };
	if (far_side >= 0)
		p.v.side = (int16_t)far_side;
	if (held != p.v.side) {
		manual = -1;
		held = p.v.side;
	}
	const uint32_t turns = nx2_phone_turns();
	if (turns != turned) {
		turned = turns;
		int from = manual < 0 ? held : manual;
		manual = from == 1 ? 3 : from == 3 ? 0 : 1;
	}
	if (manual >= 0)
		p.v.side = (int16_t)manual;
	if (written != p.bits) {
		long n = lkl_sys_pwrite64(pose_fd, (char *)&p, sizeof(p), 0);
		if (n == sizeof(p))
			written = p.bits;
		else {
			nx2p_log(NX2P_GUEST, NX2P_N, PH("CONTROL"), "ERROR", "pose write: %ld", n);
			lkl_sys_close(pose_fd);
			pose_fd = -1;
		}
	}
}

#ifdef NX2_SWITCH2
/* A thread of the console that does nothing but look at Plus: the main thread
 * may wait for the phone's kernel, and just then somebody wants to get out. */
static nx2h_thread_t guard;
static volatile int guarding;

static void guard_main(void *arg)
{
	(void)arg;
	PadState pad;
	struct control_plus s = { 0 };
	uint64_t asked = 0;
	HidSixAxisSensorHandle six;
	struct control_side side = { -1, -1, 0 };
	uint64_t looked = 0;
	int said = -2, away = 0;
	Result rc = hidGetSixAxisSensorHandles(&six, 1, HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld);
	if (R_SUCCEEDED(rc))
		rc = hidStartSixAxisSensor(six);
	const int feels = R_SUCCEEDED(rc);
	nx2p_log(NX2P_GUEST, NX2P_K, PH("CONTROL"), feels ? "INFO" : "ERROR", "motion sensor of the console: %#x", rc);
	nx2p_thread_name("plus");
	nx2h_thread_class(2);   /* before all others */
	padInitializeAny(&pad);
	while (__atomic_load_n(&guarding, __ATOMIC_ACQUIRE)) {
		const uint64_t now = nx2h_monotonic_ns();
		padUpdate(&pad);
		const u64 b = padGetButtons(&pad);
		nx2_phone_pad_seen(b);
		if (!asked && control_leaves(&s, now, (b & HidNpadButton_Plus) != 0, (b & HidNpadButton_Minus) != 0)) {
			asked = now;
			__atomic_store_n(&leaves, 1, __ATOMIC_RELEASE);
			nx2p_log(NX2P_GUEST, NX2P_K, PH("CONTROL"), "INFO", "Plus: the user wants to leave");
		}
		if (asked && now - asked > 30000000000ULL) {
			nx2p_log(NX2P_GUEST, NX2P_K, PH("CONTROL"), "ERROR", "30 s later it has not ended, so it is ended now");
			nx2p_log_flush();
			diagAbortWithResult(MAKERESULT(Module_Libnx, 998));
		}
		if (feels && now - looked >= 30000000) {
			HidSixAxisSensorState m = { 0 };
			looked = now;
			__atomic_store_n(&dock.is, appletGetOperationMode() == AppletOperationMode_Console, __ATOMIC_RELEASE);
			if (!hidGetNpadStyleSet(HidNpadIdType_Handheld)) {
				/* On the television, or on its stand with the controllers taken off: across. */
				if (said && ++away > 30) {
					said = side.side = side.next = 0;
					nx2p_log(NX2P_GUEST, NX2P_K, PH("CONTROL"), "INFO", "not in the hands: across");
					sample_pose(0, -1, 0, 0);
				}
			} else if (away = 0, hidGetSixAxisSensorStates(six, &m, 1) >= 1) {
				const int to = control_side(&side, now, m.acceleration.x, m.acceleration.y, m.acceleration.z);
				if (to != said) {
					said = to;
					nx2p_log(NX2P_GUEST, NX2P_K, PH("CONTROL"), "INFO", "held: side %d, gravity %d %d %d mg", to,
						 (int)(m.acceleration.x * 1000), (int)(m.acceleration.y * 1000), (int)(m.acceleration.z * 1000));
				}
				sample_pose(m.acceleration.x, m.acceleration.y, m.acceleration.z, to);
			}
		}
		nx2h_sleep_ns(16000000);
	}
	if (feels)
		hidStopSixAxisSensor(six);
	nx2p_thread_done();
}

static int passed_on(uint64_t now) { return nx2_phone_input_poll_horizon(&in, nx2p_pad(), now); }
static int end_wanted(void) { return __atomic_load_n(&leaves, __ATOMIC_ACQUIRE); }
#else
/* NX2SIM_INPUT="200 key 172;210 move -3000 -3000;212 move 640 360;214 click":
 * seconds since the start and what is done then. A movement takes its time as
 * that of a hand does, or the phone would make it faster. "150 sh dumpsys window"
 * runs a command in the phone; what it says is in the kernel's log. "@<file>":
 * the same line by line from a file that may grow while the phone runs, without
 * the time in front. */
static const char *script;
static FILE *live;
static char live_line[800];
static uint64_t begin;
static int to_x, to_y;

static int passed_on(uint64_t now)
{
	int rc = 0, dx = to_x > 4 ? 4 : to_x < -4 ? -4 : to_x, dy = to_y > 4 ? 4 : to_y < -4 ? -4 : to_y;
	if (dx || dy) {
		to_x -= dx;
		to_y -= dy;
		return nx2_phone_input_mouse_rel(&in, dx, dy, 0, 0, 0);
	}
	char *end;
	if (live && !(script && *script)) {
		size_t n = strlen(live_line);
		clearerr(live);
		if (!fgets(live_line + n, (int)(sizeof(live_line) - n), live) || !strchr(live_line, '\n'))
			return 0;   /* nothing new, or half a line */
		live_line[strcspn(live_line, "\n")] = 0;
		script = live_line;
		end = live_line;
	} else if (!script || !*script || now - begin < strtoul(script, &end, 10) * 1000000000ULL) {
		return 0;
	}
	while (*end == ' ')
		end++;
	if (!strncmp(end, "key ", 4)) {
		uint16_t code = (uint16_t)strtoul(end + 4, NULL, 10);
		rc = nx2_phone_input_key(&in, code, 1);
		rc = nx2_phone_input_key(&in, code, 0) ? -1 : rc;
	} else if (!strncmp(end, "move ", 5)) {
		to_x = (int)strtol(end + 5, &end, 10);
		to_y = (int)strtol(end, NULL, 10);
	} else if (!strncmp(end, "click", 5)) {
		rc = nx2_phone_input_mouse_rel(&in, 0, 0, 0, 0, NX2_MOUSE_BTN_LEFT);
		nx2h_sleep_ns(60000000);
		rc = nx2_phone_input_mouse_rel(&in, 0, 0, 0, 0, 0) ? -1 : rc;
	} else if (!strncmp(end, "pad ", 4)) {   /* a button of the controller, the way the console's go */
		static const struct { const char *name; uint32_t bit; } b[] = {
			{ "a", NX2_PAD_BTN_A }, { "b", NX2_PAD_BTN_B }, { "x", NX2_PAD_BTN_X }, { "y", NX2_PAD_BTN_Y },
			{ "up", NX2_PAD_BTN_UP }, { "down", NX2_PAD_BTN_DOWN },
			{ "left", NX2_PAD_BTN_LEFT }, { "right", NX2_PAD_BTN_RIGHT },
			{ "l", NX2_PAD_BTN_L }, { "r", NX2_PAD_BTN_R }, { "minus", NX2_PAD_BTN_MINUS },
		};
		struct nx2_pad_frame f = { 0 };
		for (size_t i = 0; i < sizeof(b) / sizeof(b[0]); i++)
			if (!strncmp(end + 4, b[i].name, strlen(b[i].name)) && (unsigned char)end[4 + strlen(b[i].name)] <= ';')
				f.buttons = b[i].bit;
		for (int i = 0; i < 12 && !rc; i++) {
			rc = nx2_phone_input_pad(&in, &f, EVERY_NS);
			nx2h_sleep_ns(EVERY_NS);
			if (i == 10)
				f.buttons = 0;
		}
	} else if (!strncmp(end, "quit", 4)) {
		leaves = 1;
	} else if (!strncmp(end, "shot", 4)) {
		nx2_buffers_capture_next();
	} else if (!strncmp(end, "sh ", 3)) {
		rc = in_phone(end + 3, (int)strcspn(end + 3, ";")) < 0 ? -1 : 0;
	} else if (!strcmp(end, "turn")) {
		nx2_phone_turn();
	} else if (!strncmp(end, "side ", 5)) {   /* as if the console were held that way */
		int side = (int)strtol(end + 5, NULL, 10);
		if (side >= 0 && side < 4)
			sample_pose((side == 3) - (side == 1), (side == 2) - (side == 0), 0, side);
	} else if (!strncmp(end, "imode ", 6)) {
		int mode = (int)strtol(end + 6, NULL, 10);
		if (mode >= 0 && mode <= 2)
			rc = nx2_phone_input_set_input_mode(&in, (enum nx2_input_mode)mode);
	} else if (!strncmp(end, "touch ", 6)) {
		char *p = (char *)end + 6;
		int tx = (int)strtol(p, &p, 10);
		int ty = (int)strtol(p, &p, 10);
		int down = (int)strtol(p, NULL, 10);
		if (down) {
			struct nx2_touch_point pt = { .finger_id = 0, .x = tx, .y = ty };
			rc = nx2_phone_input_touch_frame(&in, &pt, 1);
		} else {
			rc = nx2_phone_input_touch_frame(&in, NULL, 0);
		}
	} else {
		nx2p_log(NX2P_GUEST, NX2P_N, PH("CONTROL"), "ERROR", "not understood: %.60s", end);
	}
	nx2p_log(NX2P_GUEST, NX2P_N, PH("CONTROL"), "INFO", "%.60s", script);
	script = live ? NULL : strchr(script, ';');
	script = script ? script + 1 : NULL;
	live_line[0] = 0;
	return rc;
}
static int end_wanted(void) { return leaves || (nx2p_keys() & NX2P_KEY_PLUS) != 0; }
#endif

void control_line(const char *line)
{
	const int page = strstr(line, "Displayed com.android.launcher3") != NULL;
	if (page || !strcmp(line, "START ok /nx2"))
		up = 1;
	if (page && !home)
		home = nx2h_monotonic_ns();
}

uint64_t control_home(void) { return home; }

int control_game(void) { return open_ && in.game; }

int control_open(void)
{
	up = 0;
	sample_pose(0, 0, -1, -1);
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_GUEST, PH("CONTROL"), "nx2_phone_input_open()");
#ifdef NX2_SWITCH2
	leaves = 0;
	guarding = 1;
	if (nx2h_thread_create(&guard, guard_main, NULL, NULL, 64 * 1024, -1)) {
		guarding = 0;
		nx2p_log(NX2P_GUEST, NX2P_K, PH("CONTROL"), "ERROR", "no thread for Plus: the main thread looks at it");
	}
	hidInitializeKeyboard();
	hidInitializeMouse();
	(void)hidSetTouchScreenOutputRanges(1280, 720);
	hidInitializeTouchScreen();
#else
	script = getenv("NX2SIM_INPUT");
	if (script && *script == '@') {
		live = fopen(script + 1, "r");
		script = NULL;
	}
	begin = nx2h_monotonic_ns();
#endif
	int rc = nx2_phone_input_open(&in, NULL);
	open_ = !rc;
	wrong = 0;
	last = 0;
	if (open_)
		rc = nx2_phone_input_set_mode(&in, NX2_PAD_MODE_CURSOR);
	return nx2p_end(&s, !rc, (uint64_t)(int64_t)rc, "%s %s %s", nx2_phone_input_node(&in, NX2_PINP_DEV_KBD),
			nx2_phone_input_node(&in, NX2_PINP_DEV_MOUSE), nx2_phone_input_node(&in, NX2_PINP_DEV_PAD)) ? -1 : 0;
}

int control_left(void) { return __atomic_load_n(&leaves, __ATOMIC_ACQUIRE); }

int control_poll(uint64_t now)
{
	if (!open_)
		return (nx2p_keys() & NX2P_KEY_PLUS) != 0;
	if (now - last >= EVERY_NS) {
		last = now;
		int rc = game_poll(now);
		int pad_rc = far_poll(now) ? 0 : passed_on(now);
		if (!rc) rc = pad_rc;
		if (!rc) rc = nx2_phone_input_touch_tick(&in, now);
		if (rc && !wrong++)
			nx2p_log(NX2P_GUEST, NX2P_N, PH("CONTROL"), "ERROR", "what the user does does not arrive: %d", rc);
		pose_poll(now);
		signs_poll(now);
		first_page(now);
		helpers_poll();
		region_write();
	}
	return end_wanted();
}

void control_close(void)
{
#ifdef NX2_SWITCH2
	if (__atomic_exchange_n(&guarding, 0, __ATOMIC_ACQ_REL))
		nx2h_thread_join(guard);
#endif
	struct nx2_phone_input_stats s;
	if (!open_)
		return;
	if (game_fd >= 0) {
		lkl_sys_close(game_fd);
		game_fd = -1;
	}
	if (input_fd >= 0) {
		lkl_sys_close(input_fd);
		input_fd = -1;
	}
	last_guest_input_mode = -1;
	if (pose_fd >= 0) {
		lkl_sys_close(pose_fd);
		pose_fd = -1;
	}
	nx2_phone_input_stats(&in, &s);
	nx2p_put_u64(PH("CONTROL"), "input.keys", s.kbd_events, "");
	nx2p_put_u64(PH("CONTROL"), "input.mouse", s.mouse_events, "");
	nx2p_put_u64(PH("CONTROL"), "input.touch", s.touch_events, "");
	nx2p_put_u64(PH("CONTROL"), "input.pad", s.pad_events, "");
	nx2p_put_u64(PH("CONTROL"), "input.errors", s.write_errors + (uint64_t)wrong, "");
	nx2_phone_input_close(&in);
	open_ = 0;
}
