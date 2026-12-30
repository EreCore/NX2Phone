/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone stage 0, second part (S0X): ends the game on purpose, to learn
 * what is left on the card afterwards and whether a fault ever reaches us.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * One test per confirmation. Before a test starts, its name is on the card
 * (s0x.txt); the next start finds it there, reads what the dead run left, and
 * goes on with the next test. Nothing here changes the console: only files
 * below sdmc:/NX2Diagnostics/NX2Phone are written.
 */
#include <setjmp.h>
#include <string.h>

#include "app.h"
#include "crash_tests.h"
#include "early.h"
#include "nx2host.h"
#include "nx2p_log.h"
#include "nx2p_commit.h"
#include "nx2p_plat.h"
#include "post_mortem.h"
#include "runner.h"

#define PH(x) NX2P_STAGE "." x
#define MAX_TESTS 24

static struct { enum nx2p_fate fate; unsigned run; } state[MAX_TESTS];
static int lines_there = -1, lines_written;
static char root[256];

static void say(const char *text)
{
	nx2p_log(NX2P_PREBOOT, NX2P_N, PH("SCREEN"), "INFO", "%s", text);
	nx2p_screen_print(text);
}

/* ---- s0x.txt: "<test> <fate> <run>" per line ---- */
static void state_load(void)
{
	static char b[4096];
	char p[300];
	size_t n = 0;
	nx2p_snprintf(p, sizeof(p), "%s/s0x.txt", root);
	uint32_t e = plat_read(p, 0, b, sizeof(b) - 1, &n);
	b[n] = 0;
	nx2p_log(NX2P_CRASH, NX2P_K, PH("STATE"), "INFO", "%s: %zu bytes (%#x)", p, n, e);
	for (char *l = b; *l;) {
		char *next = strchr(l, '\n');
		if (next)
			*next++ = 0;
		char *w1 = strchr(l, ' '), *w2 = w1 ? strchr(w1 + 1, ' ') : NULL;
		if (w2) {
			*w1++ = 0;
			*w2++ = 0;
			unsigned v = 0;
			for (const char *c = w2; *c >= '0' && *c <= '9'; c++)
				v = v * 10 + (unsigned)(*c - '0');
			if (!strcmp(l, "n_lines")) {
				lines_there = 0;
				for (const char *c = w1; *c >= '0' && *c <= '9'; c++)
					lines_there = lines_there * 10 + (*c - '0');
				lines_written = (int)v;
			}
			for (int i = 0; i < nx2p_crash_test_count; i++)
				if (!strcmp(l, nx2p_crash_tests[i].id))
					for (int f = NX2P_OPEN; f <= NX2P_SKIPPED; f++)
						if (!strcmp(w1, nx2p_fate_name((enum nx2p_fate)f))) {
							state[i].fate = (enum nx2p_fate)f;
							state[i].run = v;
						}
		}
		if (!next)
			break;
		l = next;
	}
}

static int state_save(void)
{
	static char b[4096];
	char p[300];
	size_t n = 0;
	struct plat_file f = { 0 };
	for (int i = 0; i < nx2p_crash_test_count; i++)
		n += (size_t)nx2p_snprintf(b + n, sizeof(b) - n, "%s %s %u\n", nx2p_crash_tests[i].id, nx2p_fate_name(state[i].fate), state[i].run);
	if (lines_there >= 0)
		n += (size_t)nx2p_snprintf(b + n, sizeof(b) - n, "n_lines %d %d\n", lines_there, lines_written);
	nx2p_snprintf(p, sizeof(p), "%s/s0x.txt", root);
	uint32_t e = plat_open(&f, p);
	if (!e)
		e = plat_write(&f, 0, b, n, 1);
	plat_close(&f);
	if (e)
		nx2p_log(NX2P_CRASH, NX2P_K, PH("STATE"), "FAIL", "%s: %#x", p, e);
	return e ? -1 : 0;
}

static void results(void)
{
	char name[48];
	for (int i = 0; i < nx2p_crash_test_count; i++) {
		nx2p_snprintf(name, sizeof(name), "m1.%s", nx2p_crash_tests[i].id);
		nx2p_put_str(PH("RESULTS"), name, "%s", nx2p_fate_name(state[i].fate));
	}
	if (lines_there >= 0) {
		nx2p_put_u64(PH("RESULTS"), "m5.unflushed_lines_there", (uint64_t)lines_there, "");
		nx2p_put_u64(PH("RESULTS"), "m5.unflushed_lines_written", (uint64_t)lines_written, "");
	}
}

/* what the run before left, and which test it was in */
static void look_back(void)
{
	const struct nx2p_post_mortem *pm = nx2p_post_mortem();
	char b[200];
	int which = -1;
	for (int i = 0; i < nx2p_crash_test_count; i++)
		if (state[i].fate == NX2P_STARTED)
			which = i;
	if (which >= 0) {
		/* our own report in there means that the exception did reach us, even if
		 * the program did not get any further */
		state[which].fate = pm->found && pm->reported ? NX2P_DELIVERED : NX2P_KILLED;
		nx2p_snprintf(b, sizeof(b), "S0X test      %s, run %04u: %s", nx2p_crash_tests[which].id, state[which].run, nx2p_fate_name(state[which].fate));
		nx2p_post_mortem_add(b, NULL);
		nx2p_log(NX2P_CRASH, NX2P_K, PH("POST"), "INFO", "%s", b);
	}
	if (pm->survived >= 0 && lines_there < 0) {
		lines_there = pm->survived;
		lines_written = pm->series;
	}
	if (pm->found) {
		nx2p_snprintf(b, sizeof(b), "The last run did not finish%s%s", which >= 0 ? " in Test " : ".", which >= 0 ? nx2p_crash_tests[which].id : "");
		say(b);
		say("Reading Horizon's error reports ...");
	}
	int n = nx2p_erpt_collect(pm->found ? pm->dir : NULL, nx2p_post_mortem_add, NULL);
	nx2p_put_i64(PH("RESULTS"), "m9.reports", n, "");
	if (pm->found) {
		nx2p_snprintf(b, sizeof(b), n < 0 ? "The error reports cannot be reached (see the log)" : "%d new error reports saved", n);
		say(b);
	}
	nx2p_post_mortem_close();
	if (which >= 0 || pm->survived >= 0)
		(void)state_save();   /* logs its own failure */
}

static int next_test(void)
{
	for (int want = 1; want >= 0; want--)
		for (int i = 0; i < nx2p_crash_test_count; i++)
			if (state[i].fate == NX2P_OPEN && nx2p_crash_tests[i].important == want)
				return i;
	return -1;
}

static void menu(int sel)
{
	static const char *const words[] = { "open", "started", "ends the game", "reaches us", "ran through", "own report", "not needed" };
	char b[120];
	nx2p_screen_clear();
	nx2p_screen_print(NX2P_NAME " " NX2P_BUILD_ID " - stage 0, crash tests");
	nx2p_screen_print(NX2P_CREDIT);
	nx2p_screen_print("");
	for (int i = 0; i < nx2p_crash_test_count; i++) {
		nx2p_snprintf(b, sizeof(b), "%c %2d%c %-38s %s", i == sel ? '>' : ' ', i + 1, nx2p_crash_tests[i].important ? '*' : ' ',
			      nx2p_crash_tests[i].title, words[state[i].fate]);
		nx2p_screen_print(b);
	}
	nx2p_screen_print("");
	nx2p_screen_print("* = important for the plan");
	nx2p_screen_print("Up/Down: choose   A: start the test   Plus: leave");
	if (next_test() < 0)
		nx2p_screen_print("All tests have run. Please send back the logs.");
	else
		nx2p_screen_print("If a test ends the game: start the game and this program again.");
}

/* waits for one of the keys, 0 if the game is being closed */
static uint32_t wait_keys(uint32_t which)
{
	for (;;) {
		if (nx2p_app_exit_wanted())
			return 0;
		uint32_t k = nx2p_keys() & which;
		if (k)
			return k;
		nx2p_beat();
		nx2h_sleep_ns(16000000);
	}
}

static jmp_buf back;

static void run_test(int which)
{
	static char phase[MAX_TESTS][32];
	/* static: longjmp() comes back to them */
	static struct nx2p_step s;
	static uint64_t before;
	static int i;
	i = which;
	const struct nx2p_crash_test *const t = &nx2p_crash_tests[which];
	int n = nx2p_snprintf(phase[i], sizeof(phase[i]), PH("CRASH.%s"), t->id);
	for (char *c = phase[i]; n-- > 0; c++)
		if (*c >= 'a' && *c <= 'z')
			*c = (char)(*c - 'a' + 'A');
	if (t->kills) {
		nx2p_screen_print("");
		nx2p_screen_print("This test will probably end the game.   A: start   B: back");
		if (wait_keys(NX2P_KEY_A | NX2P_KEY_B) != NX2P_KEY_A)
			return;
	}
	state[i].fate = NX2P_STARTED;
	state[i].run = nx2p_log_run();
	if (state_save()) {
		say("The state cannot be saved, the test is left out.");
		state[i].fate = NX2P_OPEN;
		return;
	}
	before = nx2p_exception_count();
	nx2p_write_map(t->id);
	nx2p_begin(&s, NX2P_CRASH, phase[i], "%s: %s", t->id, t->title);
	nx2p_log_flush();
	enum nx2p_fate f;
	if (!setjmp(back)) {
		nx2h_arm_main_recovery(&back);
		f = t->run();
	} else {
		/* the hook of an abort or the exception handler brought us back */
		f = nx2p_exception_count() != before ? NX2P_DELIVERED : NX2P_REPORTED;
	}
	nx2h_fatal_clear();   /* the next test may start threads again */
	nx2h_disarm_main_recovery();
	state[i].fate = f;
	(void)nx2p_end(&s, 1, nx2p_exception_count() - before, "%s: %s", nx2p_crash_tests[i].id, nx2p_fate_name(f));
	(void)state_save();
}

int main(int argc, char **argv)
{
	struct nx2p_step s;
#ifndef NX2_SWITCH2
	const struct nx2p_log_options o = { .root = argc > 1 ? argv[1] : "sd/NX2Diagnostics/NX2Phone", .stage = NX2P_STAGE };
	nx2p_snprintf(root, sizeof(root), "%s", o.root);
	nx2p_thread_name("main");
	if (nx2p_log_open(&o))
		return 2;
#else
	nx2p_snprintf(root, sizeof(root), "%s", NX2P_DIAG_ROOT);
#endif
	nx2h_main_thread();
	nx2p_log(NX2P_PREBOOT, NX2P_K, PH("MAIN"), "INFO", "main reached, started as %s", argc > 0 && argv && argv[0] ? argv[0] : "?");
	int app = nx2p_app_open();
	nx2p_watch(1);
	if (app)
		say("Warning: screen or buttons are not completely ready");
	if (!nx2p_log_is_open()) {
		say("The memory card cannot be written to. Without a log these tests make no sense.");
		say("Plus: quit");
		(void)wait_keys(NX2P_KEY_PLUS);
		nx2p_app_close();
#ifdef NX2_SWITCH2
		nx2p_leave(NX2P_LEAVE_MENU, "no card");
#endif
		return 2;
	}
	state_load();
	look_back();
#ifdef NX2_SWITCH2
	nx2h_heap_baseline();
#endif
	nx2p_begin(&s, NX2P_PREBOOT, PH("HOST"), "nx2h_init()");
	int hrc = nx2h_init();
	(void)nx2p_end(&s, hrc == 0, (uint64_t)(int64_t)hrc, "%s, profile %s", nx2h_strerror(hrc), nx2h_info()->profile);
	results();
	/* what another game does with a fault says nothing about the one we need */
	const int right_game = !strncmp(nx2h_info()->profile, "mkw", 3);
	if (!right_game) {
		say("WRONG GAME: please start NX2Phone S0X in Mario Kart World.");
		say("Plus: quit");
		(void)wait_keys(NX2P_KEY_PLUS);
	}

	int sel = next_test();
	if (sel < 0)
		sel = 0;
	if (right_game)
		menu(sel);
	while (right_game) {
		uint32_t k = wait_keys(NX2P_KEY_A | NX2P_KEY_UP | NX2P_KEY_DOWN | NX2P_KEY_PLUS);
		if (!k || (k & NX2P_KEY_PLUS))
			break;
		if (k & NX2P_KEY_UP)
			sel = (sel + nx2p_crash_test_count - 1) % nx2p_crash_test_count;
		if (k & NX2P_KEY_DOWN)
			sel = (sel + 1) % nx2p_crash_test_count;
		if (k & NX2P_KEY_A) {
			run_test(sel);
			results();
			int n = next_test();
			if (n >= 0)
				sel = n;
		}
		menu(sel);
	}
	(void)nx2p_write_results();   /* logs its own failure */
	nx2p_watch(0);
	int closing = nx2p_app_exit_wanted();
	nx2p_begin(&s, NX2P_PREBOOT, PH("HOST"), "nx2h_fini()");
	int odd = hrc ? 0 : nx2h_fini();
	(void)nx2p_end(&s, odd == 0, (uint64_t)odd, "blocks still lent");
	nx2p_app_close();
#ifdef NX2_SWITCH2
	/* after a fault that came back the program has seen better days: let the game close */
	nx2p_leave(closing || nx2p_exception_count() ? NX2P_LEAVE_GAME : NX2P_LEAVE_MENU, closing ? "closed from the HOME menu" : "finished");
#else
	nx2p_log_close(closing ? "closed" : "finished");
#endif
	return 0;
}
