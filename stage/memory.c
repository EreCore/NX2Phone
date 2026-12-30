/* SPDX-License-Identifier: GPL-2.0-or-later
 * Ends programs before memory runs out (memory.h).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "memory.h"

#include <stdlib.h>
#include <string.h>
#include <lkl.h>
#include <lkl_host.h>

#include "again.h"
#include "app.h"
#include "control.h"
#include "front.h"
#include "../rt/mm/low.h"
#include "../rt/mm/room.h"
#include "../rt/mm/va.h"
#include "../rt/proc/fiber.h"
#include "../rt/rt.h"
#include "nx2blk.h"
#include "nx2host.h"
#include "nx2p_log.h"
#include "stage.h"

#define PH(x) NX2P_STAGE "." x
enum { EVERY_MS = 200, GONE_MS = 3000, HURRY_MS = 500, URGENT_MS = 250, LIST_S = 60, PROGRAMS = 256, NONE = -10000 };

/* When less than this is left, programs with at least this value go. A Java
 * program takes 200 to 350 MiB, 70 places and 200 MiB below 4 GiB, and several
 * can start at the same time. */
struct level {
	unsigned mib;
	int places;
	unsigned heaps;         /* so many Java programs could still start, below 4 GiB */
	int value;
};
enum { LEVELS = 4 };
static const struct level levels[LEVELS] = {
	{ 900, 600, 2, 900 },
	/* Work that an app has put off, 250: it is done again later. The browser did some while a video app began, loaded its
	 * whole engine for that, and from 700 MiB there were 10 left within two seconds. */
	{ 700, 400, 1, 250 },
	{ 450, 250, 1, 200 },
	{ 80, 120, 0, 1 },
};
/* A game takes a GiB within its first seconds, faster than one after the other can end. What is
 * only kept in case, and the app before it, goes as soon as the game has begun. */
static const struct level in_game[LEVELS] = {
	{ 1400, 600, 2, 700 },
	{ 1000, 400, 1, 250 },
	{ 600, 250, 1, 200 },
	{ 150, 120, 0, 1 },
};

/* On the start page nobody needs more than there is: the game that was left stays, for the way back. As soon as another
 * app is in front, the levels above count for it. */
static const struct level at_start[LEVELS] = {
	{ 600, 600, 2, 900 },
	{ 400, 400, 1, 250 },
	{ 200, 250, 1, 200 },
	{ 80, 120, 0, 1 },
};

/* How long a program that has just started is spared, in ms. While Android starts, five begin within
 * four seconds. Spared for 20 s whatever was left, nobody could be ended, the memory ran out, and
 * system_server went with it: Android started a second time (run 0038). */
static unsigned young_ms(unsigned mib)
{
	return mib < 300 ? 0 : mib < 450 ? 3000 : mib < 700 ? 6000 : 20000;
}

static unsigned ended;
static int last_pid;
static uint64_t next, since, listed, told;

unsigned memory_ended(void) { return ended; }

/* ---- who waits for memory (rt/mm/room.h) ---- */
enum { WAITERS = 8, WAIT_MS = 4000, HOPE_MS = 1000, MOST_WAITED = 256 << 20, SPARE = 8 << 20 };
enum { IS_APP = 1 /* the system can do without it */, IS_SYSTEM = 2, NOBODY = 4 /* nobody else can go for it */ };
static struct waiter {
	int pid;                /* 0: nobody, -1: just being filled in */
	uint32_t ticket;        /* which wait it is */
	uint64_t bytes;
	uint64_t said;          /* ticket << 8 | what the main thread found out. Meanwhile somebody else may have this place, and it is not meant for him */
} waiter[WAITERS];
static int waiting;

/* So long after the start page what comes with it has started as well */
#define SETTLED_S 6
/* What every program reads was given away: back after so long, when so many MiB are free and no game runs */
#define BACK_S 60
#define ENOUGH 1400

/* A web page inside an app keeps this many addresses at least. Its first tries, from 260 GiB down, are more than it
 * can have (rt/mm/mm.c, reserve); nobody has to go for those. */
#define KEEPS (8ULL << 30)
#define MOST_ADDRESSES NX2_VA_MOST_AT_ONCE

/* Is there room for this many bytes? Large areas may consist of pieces from 1 MiB on (rt/mm/mm.c, commit_wdata). */
static int fits(uint64_t bytes)
{
	if (bytes & NX2_ROOM_ADDRESSES)
		return nx2_va_largest() >= (bytes & ~NX2_ROOM_ADDRESSES);
	struct nx2h_stats m;
	nx2h_stats(&m);
	return m.mem_free > bytes + SPARE && (m.pool_largest >= bytes + SPARE / 8 ||
					      (bytes > 1 << 20 && m.pool_largest >= 2 << 20 && m.pool_free > bytes + 4 * (uint64_t)SPARE));
}

static unsigned told_about(const struct waiter *w, uint32_t ticket)
{
	const uint64_t said = __atomic_load_n(&w->said, __ATOMIC_ACQUIRE);
	return (uint32_t)(said >> 8) == ticket ? (unsigned)(said & 0xff) : 0;
}

/* On the thread of the program that got nothing. */
static int make_room(int pid, uint64_t bytes)
{
	static uint32_t tickets;
	/* it tries how much there is, or addresses are missing and not memory: that it has to hear */
	const int addresses = !!(bytes & NX2_ROOM_ADDRESSES);
	const uint64_t size = bytes & ~NX2_ROOM_ADDRESSES;
	if (addresses ? size < NX2_VA_HUGE || size > MOST_ADDRESSES : size > MOST_WAITED)
		return NX2_ROOM_NONE;
	if (fits(bytes))
		return NX2_ROOM_NONE;
	struct waiter *w = NULL;
	int ms = 0;
	for (; !w; ms += 5) {
		for (int i = 0, none = 0; i < WAITERS && !w; i++, none = 0)
			if (__atomic_compare_exchange_n(&waiter[i].pid, &none, -1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
				w = &waiter[i];
		if (!w && (ms >= WAIT_MS || fits(bytes)))
			return NX2_ROOM_AGAIN;
		if (!w)
			nx2p_fiber_sleep(5000000);
	}
	const uint32_t ticket = __atomic_add_fetch(&tickets, 1, __ATOMIC_RELAXED);
	w->bytes = bytes;
	__atomic_store_n(&w->ticket, ticket, __ATOMIC_RELEASE);
	__atomic_store_n(&w->pid, pid, __ATOMIC_RELEASE);
	__atomic_add_fetch(&waiting, 1, __ATOMIC_ACQ_REL);
	int what = NX2_ROOM_AGAIN;
	for (ms = 0; !fits(bytes); ms += 5) {
		/* An app that goes on without the memory would take the game along that all of this runs in. The
		 * system is told, it knows what to do. */
		const unsigned is = told_about(w, ticket);
		if (ms >= WAIT_MS || ((is & NOBODY) && ((is & IS_APP) || ms >= HOPE_MS))) {
			what = is & IS_APP && !addresses ? NX2_ROOM_END : NX2_ROOM_NONE;
			break;
		}
		nx2p_fiber_sleep(5000000);
	}
	__atomic_sub_fetch(&waiting, 1, __ATOMIC_ACQ_REL);
	__atomic_store_n(&w->pid, 0, __ATOMIC_RELEASE);
	nx2p_log(NX2P_GUEST, NX2P_K, PH("MEMORY"), what == NX2_ROOM_AGAIN ? "INFO" : "WARN", "pid %d waited %d ms for %llu %s: %s", pid, ms,
		 (unsigned long long)(size >> (addresses ? 30 : 10)), addresses ? "GiB of addresses" : "KiB", what == NX2_ROOM_AGAIN ? "there is room" : what == NX2_ROOM_END ? "none, and it has to go" : "none");
	return what;
}

static int waits(int pid)
{
	for (int i = 0; i < WAITERS; i++)
		if (__atomic_load_n(&waiter[i].pid, __ATOMIC_ACQUIRE) == pid)
			return 1;
	return 0;
}

void memory_close(void) { __atomic_store_n(&nx2_make_room, NULL, __ATOMIC_RELEASE); }

static int value_of(int pid)
{
	char b[48];
	nx2p_snprintf(b, sizeof(b), "/proc/%d/oom_score_adj", pid);
	long fd = lkl_sys_open(b, LKL_O_RDONLY, 0);
	if (fd < 0)
		return NONE;
	long n = lkl_sys_read((unsigned)fd, b, sizeof(b) - 1);
	lkl_sys_close((unsigned)fd);
	if (n <= 0)
		return NONE;
	b[n] = 0;
	return (int)strtol(b, NULL, 10);
}

/* Whatever its value says: only what Zygote made. The rest of the system
 * would take the phone with it. */
static int is_app(int pid)
{
	char exe[96];
	return nx2_proc_exe(pid, exe, sizeof(exe)) && !strcmp(exe, "/system/bin/app_process64");
}

/* When this program was seen for the first time. The table follows the list of all programs, so nobody is in it who has
 * ended. And whoever ends before Android has judged it for the first time, which it does as soon as the program reports,
 * is not missed there: Android goes on waiting, and starts it for nobody (run 0063). It is told here. */
static void name_at_start(int pid, char *b, size_t n)
{
	static const char key[] = "--nice-name=";
	char line[700];
	long l = nx2_proc_cmdline(pid, line, sizeof(line) - 1);
	b[0] = 0;
	line[l > 0 ? (size_t)l : 0] = 0;
	for (const char *w = line; l > 0 && w < line + l; w += strlen(w) + 1)
		if (!strncmp(w, key, sizeof(key) - 1))
			nx2p_snprintf(b, n, "%s", w + sizeof(key) - 1);
	b[strcspn(b, ":")] = 0;                 /* the app of a program beside it */
}

static uint64_t first_seen(int pid, const int *pids, int n, uint64_t now)
{
	enum { NATIVE = -1, STARTS, REPORTED };
	static struct { int pid, state; uint64_t at; char app[64]; } seen[PROGRAMS];
	static uint64_t renewed;
	if (renewed != now) {
		renewed = now;
		for (int i = 0; i < PROGRAMS; i++) {
			int there = 0;
			for (int k = 0; k < n && !there && seen[i].pid; k++)
				there = pids[k] == seen[i].pid;
			if (there && seen[i].state == STARTS) {
				if (!is_app(seen[i].pid))
					seen[i].state = NATIVE;
				else if (value_of(seen[i].pid) > -1000)
					seen[i].state = REPORTED;
				else if (!seen[i].app[0])
					name_at_start(seen[i].pid, seen[i].app, sizeof(seen[i].app));
			}
			if (there || !seen[i].pid)
				continue;
			if (seen[i].state == STARTS && seen[i].app[0]) {
				nx2p_log(NX2P_GUEST, NX2P_K, PH("MEMORY"), "WARN", "%s (pid %d) ended after %u ms, before it reported to Android",
					 seen[i].app, seen[i].pid, (unsigned)((now - seen[i].at) / 1000000));
				if (control_stop_app)
					control_stop_app(seen[i].app);
			}
			seen[i].pid = 0;
		}
		for (int k = 0, f = 0; k < n; k++) {
			int known = 0;
			for (int i = 0; i < PROGRAMS && !known; i++)
				known = seen[i].pid == pids[k];
			for (; !known && f < PROGRAMS; f++)
				if (!seen[f].pid) {
					seen[f].pid = pids[k];
					seen[f].state = STARTS;
					seen[f].at = now;
					seen[f].app[0] = 0;
					break;
				}
		}
	}
	for (int i = 0; i < PROGRAMS; i++)
		if (seen[i].pid == pid)
			return seen[i].at;
	return now;
}

static const char *name_of(int pid, char *b, size_t n)
{
	long l = nx2_proc_cmdline(pid, b, n - 1);
	b[l > 0 ? (size_t)l : 0] = 0;
	if (!b[0] && !nx2_proc_exe(pid, b, n))
		nx2p_snprintf(b, n, "?");
	return b;
}

/* every program and its value, for whoever reads the log */
static void list(const int *pids, int n)
{
	char line[900] = "", name[96];
	for (int i = 0; i < n; i++) {
		int v = value_of(pids[i]);
		if (v < -999)   /* what the system starts and never judges */
			continue;
		size_t l = strlen(line);
		nx2p_snprintf(line + l, sizeof(line) - l, "%s%s %d", l ? ", " : "", name_of(pids[i], name, sizeof(name)), v);
	}
	nx2p_log(NX2P_GUEST, NX2P_N, PH("MEMORY"), "INFO", "values: %s", line);
	nx2_va_say();
}

/* The system UI holds the start page, and would start it again at once (run 0044: 77 times). That is
 * for front_poll, which has it let go first. */
static int never_kill(const char *name)
{
	return !strcmp(name, "com.android.launcher3");
}

/* Ended, they are missed at the next touch: the user's files, and the keyboard on the screen. It takes the console
 * more than three seconds to start that again, and it was ended every half minute (run 0029). */
static int needed_at_once(const char *name)
{
	return !strcmp(name, "com.android.providers.media.module") || !strcmp(name, "com.android.inputmethod.latin") ||
	       strstr(name, ":sandboxed_process") != NULL;   /* a page inside an app, which would end with it */
}

/* Small ring of recently killed PIDs/names so a dying process is never killed
 * five times in 3 s (keychain in run 0044) and bound services never thrash. */
static struct { int pid; uint64_t at; char name[64]; } recent[8];
static unsigned recent_next;

static int recently_killed_pid(int pid, uint64_t now)
{
	for (size_t i = 0; i < sizeof(recent) / sizeof(recent[0]); i++)
		if (recent[i].pid == pid && now - recent[i].at < 5000000000ULL)
			return 1;
	return 0;
}

static int recently_killed_bound(const char *name, uint64_t now)
{
	for (size_t i = 0; i < sizeof(recent) / sizeof(recent[0]); i++)
		if (recent[i].name[0] && !strcmp(recent[i].name, name) &&
		    now - recent[i].at < 30000000000ULL)
			return 1;
	return 0;
}

static void remember(int pid, const char *name, uint64_t now)
{
	const unsigned slot = recent_next++ % (sizeof(recent) / sizeof(recent[0]));
	recent[slot].pid = pid;
	recent[slot].at = now;
	nx2p_snprintf(recent[slot].name, sizeof(recent[slot].name), "%s", name);
	last_pid = pid;
	since = now;
	ended++;
}

/* An app is in front: what it does not need goes, all at once (front.h) */
static struct front front;
/* Whom somebody holds, so that ending it gives nothing (again.h) */
static struct again again;
/* The apps that did not come with the phone, and which of them may run in the background for ever (front.h) */
static struct front_apps installed;

static void installed_poll(uint64_t now)
{
	static uint64_t next_look;
	static char text[8192];
	if (!control_apps || now < next_look)
		return;
	next_look = now + 1000000000ULL;
	if (control_apps(text, sizeof(text)))
		front_apps_read(&installed, text);
}

/* Android judges a program as soon as it reports, and until then nobody could end it: a game's advertising had the browser
 * started, that took the last 400 MiB within ten seconds, and the game had to go (run 0077). Such a program is worth less
 * than one that is seen, but only when nothing else is left, and only an app that was installed and is not in front. One
 * of the phone's own may be just what the app in front is waiting for. */
static int worth_at_start(int pid)
{
	enum { NOT_YET = -1000, BEGINS = 150 };
	char app[64];
	if (front.what < FRONT_APP)
		return NOT_YET;
	name_at_start(pid, app, sizeof(app));
	return app[0] && strcmp(app, front.app) && front_app_kind(&installed, app) == APP_INSTALLED ? BEGINS : NOT_YET;
}

/* What a program is worth. Whoever was left is worth no more than one that the user only hears, even if Android still
 * calls it important, and a program beside it even less: without its page the browser is still there. From the first
 * moment on: a game that begins needs its memory then, and had to end itself (run 0059). */
static int worth_of(int pid)
{
	char name[96];
	const int v = is_app(pid) ? value_of(pid) : NONE;
	if (v == -1000)
		return worth_at_start(pid);
	if (v < 0 || v > 200 || !front_left(&front, name_of(pid, name, sizeof(name))))
		return v;
	return strchr(name, ':') ? 201 : 200;
}

/* Of an app that was left also its services end. With one that it has called important, Android had the browser there again
 * after five seconds, three times while a game began (run 0058). */
static void end(int pid, const char *name, uint64_t now)
{
	const char *left = strchr(name, ':') ? NULL : front_left(&front, name);
	const int serves = left && value_of(pid) < 600;
	(void)nx2_guest_kill(pid, 9);
	again_ended(&again, name, first_seen(pid, NULL, 0, now), now);
	remember(pid, name, now);
	if (serves && control_stop_app)
		control_stop_app(left);
}

static void front_poll(const int *pids, int n, unsigned mib, uint64_t now)
{
	enum { OFTEN_MS = 400, SOON_MS = 200 };
	static struct front_prog prog[PROGRAMS];
	static char names[PROGRAMS][64];
	static uint64_t judge;
	char app[64], line[700] = "";
	if (!control_front || !control_start_page || now < judge)
		return;
	const int what = control_front(app, sizeof(app)), was_gone = front.no_start;
	judge = now + (what == FRONT_START ? SOON_MS : OFTEN_MS) * 1000000ULL;
	int apps = 0;
	/* on the start page it is only about the seconds in which that comes, and only when there is little */
	for (int i = 0; (what >= FRONT_APP || (what == FRONT_START && mib < 600)) && i < n; i++) {
		if (!is_app(pids[i]))
			continue;
		prog[apps] = (struct front_prog){ .pid = pids[i], .value = value_of(pids[i]), .name = names[apps],
						  .age_ms = (unsigned)((now - first_seen(pids[i], pids, n, now)) / 1000000) };
		prog[apps].always = front_app_kind(&installed, name_of(pids[i], names[apps], sizeof(names[0]))) == APP_ALWAYS;
		apps++;
	}
	const int going = front_judge(&front, what, app, prog, apps, mib, now);
	control_start_page(!front.no_start);
	if (front.no_start != was_gone && what >= FRONT_APP)
		nx2p_log(NX2P_GUEST, NX2P_K, PH("MEMORY"), "INFO", "%s is in front, %u MiB are free: %s", front.app, mib,
			 front.no_start ? "the start page is let go" : "the start page comes back");
	if (!going)
		return;
	for (int i = 0; i < apps; i++) {
		if (!prog[i].end)
			continue;
		const size_t l = strlen(line);
		nx2p_snprintf(line + l, sizeof(line) - l, "%s%s (%d)", l ? ", " : "", prog[i].name, prog[i].value);
		end(prog[i].pid, prog[i].name, now);
	}
	nx2p_log(NX2P_GUEST, NX2P_K, PH("MEMORY"), "INFO", "%s is in front, %u MiB are free, and does not need: %s", front.app, mib, line);
}

void memory_poll(uint64_t now)
{
	static int pids[PROGRAMS];
	struct nx2h_stats m;
	struct nx2p_low_info low;
	const int urgent = __atomic_load_n(&waiting, __ATOMIC_ACQUIRE);
	if (!urgent && now < next)
		return;
	next = now + EVERY_MS * 1000000ULL;
	if (!nx2_make_room)
		__atomic_store_n(&nx2_make_room, make_room, __ATOMIC_RELEASE);
	int n = nx2_guest_pids(pids, PROGRAMS);
	if (now - listed > LIST_S * 1000000000ULL) {
		if (listed) {
			list(pids, n);
			nx2h_report("once a minute");   /* on the console also what the driver and the kernel left */
			nx2_blk_report(nx2_blk_primary());
		}
		listed = now;
	}
	(void)first_seen(0, pids, n, now);   /* keeps the table up to date */
	const int game = control_game && control_game();
	installed_poll(now);
	/* The start is over: what it had for reading ahead goes to what every program reads again */
	static int settled;
	static uint64_t let_go;                /* when it was given away for a program */
	const uint64_t home = control_home ? control_home() : 0;
	if (!settled && home && now - home > SETTLED_S * 1000000000ULL && (!let_go || now - let_go > BACK_S * 1000000000ULL))
		settled = nx2_blk_settle(nx2_blk_primary());
	nx2h_stats(&m);
	nx2p_low_info(&low);
	const unsigned piece = (unsigned)(m.pool_largest >> 20);
	unsigned mib = (unsigned)((m.pool_free < m.mem_free ? m.pool_free : m.mem_free) >> 20);
	front_poll(pids, n, mib, now);
	if (settled && let_go && !game && mib > ENOUGH && now - let_go > BACK_S * 1000000000ULL)
		settled = let_go = 0;          /* there is room for it again */
	/* Large blocks are put together out of small pieces (host/joined.h). Only when nothing but crumbs is left, somebody
	 * goes for that, and nobody whom the system would start again at once (run 0044). */
	if (piece < (game ? 16 : 8) && mib > 449)
		mib = 449;
	/* What the one before had comes back when it is gone: after 0.1 s, but after more than one with
	 * nothing left (run 0038). Then the next goes as well. */
	if (last_pid && now - since < (urgent ? URGENT_MS : mib < 300 ? HURRY_MS : GONE_MS) * 1000000ULL)
		for (int i = 0; i < n; i++)
			if (pids[i] == last_pid)
				return;
	const int before = last_pid;
	last_pid = 0;
	const int places = nx2h_info()->max_image_maps - m.image_maps;
	int least = 0;
	const struct level *l = game ? in_game : front.what == FRONT_START ? at_start : levels;
	for (int i = 0; i < LEVELS; i++)
		if (mib < l[i].mib || places < l[i].places || low.heaps < l[i].heaps)
			least = l[i].value;
	/* Who waits, and the app among them that matters least: for it nobody goes who matters more */
	struct { struct waiter *w; int pid, value; uint32_t ticket; unsigned is; } asks[WAITERS];
	int asking = 0, first = -1, addresses = 0;
	for (int i = 0; urgent && i < WAITERS; i++) {
		const int pid = __atomic_load_n(&waiter[i].pid, __ATOMIC_ACQUIRE);
		const uint32_t ticket = __atomic_load_n(&waiter[i].ticket, __ATOMIC_ACQUIRE);
		least = 1;
		if (pid <= 0 || __atomic_load_n(&waiter[i].pid, __ATOMIC_ACQUIRE) != pid)
			continue;
		const int value = worth_of(pid);
		const unsigned is = value >= 0 ? IS_APP : IS_SYSTEM;
		if (!told_about(&waiter[i], ticket))
			__atomic_store_n(&waiter[i].said, (uint64_t)ticket << 8 | is, __ATOMIC_RELEASE);
		asks[asking].w = &waiter[i];
		asks[asking].pid = pid;
		asks[asking].value = value;
		asks[asking].ticket = ticket;
		asks[asking].is = is;
		addresses += !!(waiter[i].bytes & NX2_ROOM_ADDRESSES);
		if (is == IS_APP && (first < 0 || value > asks[first].value))
			first = asking;
		asking++;
	}
	if (!least)
		return;
	/* Before a program goes that somebody uses: 96 MiB that only make the next one start faster */
	if (least <= 200 && settled && !let_go && nx2_blk_let_go(nx2_blk_primary())) {
		let_go = now;
		return;
	}
	addresses = addresses && addresses == asking;     /* memory comes first, and with it often enough the addresses */
	/* Android calls a program unimportant until it knows better. One that has
	 * only just started is about to be needed, and without the one that keeps
	 * the user's files no app can read or play any: these two only when nothing
	 * else is left. */
	int most = NONE, first_to_go = NONE, who = 0, going = 0;
	char name[96];
	for (int i = 0; i < n; i++) {
		going |= recently_killed_pid(pids[i], now);      /* what it had is still to come back */
		const int v = worth_of(pids[i]);
		if (v < least || pids[i] == before || recently_killed_pid(pids[i], now) || (urgent && waits(pids[i])))
			continue;
		const char *nm = name_of(pids[i], name, sizeof(name));
		const int always = front_app_kind(&installed, nm) == APP_ALWAYS, order = front_order(v, always);
		if (order <= first_to_go)
			continue;
		if (never_kill(nm) || (addresses && nx2_proc_huge(pids[i]) < KEEPS))
			continue;
		if (v <= 100 && recently_killed_bound(nm, now))
			continue;
		/* what the user lets run for ever goes when the app in front would have to go otherwise, and Android starts it again */
		if (least > 1 && mib >= (game ? 300 : 160) && always)
			continue;
		if (least > 1 && (now - first_seen(pids[i], pids, n, now) < young_ms(mib) * 1000000ULL ||
				  needed_at_once(nm)))
			continue;
		if (least > 1 && v < 600 && again_held(&again, nm, first_seen(pids[i], pids, n, now))) {
			static int said;
			if (said != pids[i])
				nx2p_log(NX2P_GUEST, NX2P_K, PH("MEMORY"), "INFO", "%u MiB are free, and %s (pid %d, value %d) is back whenever it is ended: it stays",
					 mib, nm, pids[i], v);
			said = pids[i];
			continue;
		}
		first_to_go = order;
		most = v;
		who = pids[i];
	}
	if (who && !(first >= 0 && asks[first].value > most)) {
		const char *nm = name_of(who, name, sizeof(name));
		char begins[64];
		if (nm[0] == '/') {             /* not even its name is its own yet */
			name_at_start(who, begins, sizeof(begins));
			nm = begins[0] ? begins : nm;
		}
		if (addresses)
			nx2p_log(NX2P_GUEST, NX2P_K, PH("MEMORY"), "INFO", "addresses are short (largest piece %u GiB): the next is ended for them",
				 (unsigned)(nx2_va_largest() >> 30));
		nx2p_log(NX2P_GUEST, NX2P_K, PH("MEMORY"), "INFO", "%u MiB (largest piece %u), %d places and room for %u heaps are left%s: %s (pid %d, value %d) is ended",
			 (unsigned)(m.pool_free >> 20), piece, places, low.heaps, game ? " in a game" : "", nm, who, most);
		end(who, nm, now);
	} else if (urgent) {
		/* Four waited while the phone started, and all of them heard that there is nothing. It is enough if one
		 * goes, and only when nobody is on his way out already. The others get what he leaves. */
		for (int i = 0; !before && !going && i < asking; i++) {
			if (first >= 0 && i != first)
				continue;
			__atomic_store_n(&asks[i].w->said, (uint64_t)asks[i].ticket << 8 | asks[i].is | NOBODY, __ATOMIC_RELEASE);
			if (first >= 0)
				remember(asks[i].pid, name_of(asks[i].pid, name, sizeof(name)), now);
		}
	} else if (now - told > LIST_S * 1000000000ULL) {
		told = now;
		nx2p_log(NX2P_GUEST, NX2P_K, PH("MEMORY"), "WARN", "%u MiB (largest piece %u), %d places and room for %u heaps are left, and no program has a value from %d on",
			 (unsigned)(m.pool_free >> 20), piece, places, low.heaps, least);
	}
}
