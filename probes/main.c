/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone stage 0, safe part: measures what the console offers.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Runs by itself from start to end, needs no input and no network, and does
 * nothing that NX2PC has not done on this console before, except looking.
 * What might end the game is in crash_main.c (S0X).
 */
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#ifdef NX2_SWITCH2
#include <switch.h>
#endif

#include "app.h"
#include "early.h"
#include "nx2host.h"
#include "nx2p_log.h"
#include "nx2p_commit.h"
#include "nx2p_plat.h"
#include "post_mortem.h"
#include "runner.h"

#define PH(x) NX2P_STAGE "." x

static void say(const char *text)
{
	nx2p_log(NX2P_PREBOOT, NX2P_N, PH("SCREEN"), "INFO", "%s", text);
	nx2p_screen_print(text);
}

static void head(void)
{
	nx2p_screen_clear();
	nx2p_screen_print(NX2P_NAME " " NX2P_BUILD_ID " - stage 0, measurement");
	nx2p_screen_print(NX2P_CREDIT);
	nx2p_screen_print("");
}

int main(int argc, char **argv)
{
	static jmp_buf back;
	static struct nx2p_tally t;
	static volatile int fatal;
	static int hrc = NX2H_EINVAL;   /* static: longjmp() may come after it was set */
	char b[200];
#ifndef NX2_SWITCH2
	/* on the console early/init.c has opened the log long before */
	const struct nx2p_log_options o = { .root = argc > 1 ? argv[1] : "sd/NX2Diagnostics/NX2Phone", .stage = NX2P_STAGE };
	nx2p_thread_name("main");
	if (nx2p_log_open(&o))
		return 2;
#endif
	nx2p_log(NX2P_PREBOOT, NX2P_K, PH("MAIN"), "INFO", "main reached, started as %s", argc > 0 && argv && argv[0] ? argv[0] : "?");
	int app = nx2p_app_open();
	head();
	if (app)
		say("Warning: screen or buttons are not completely ready");
	nx2p_watch(1);
	nx2p_post_mortem();

	if (setjmp(back)) {
		/* an abort of a library, or an exception that did reach us */
		fatal = 1;
		nx2p_log(NX2P_PREBOOT, NX2P_K, PH("MAIN"), "ERROR", "the measurement was cut off: %s", nx2h_fatal_reason());
		goto results;
	}
	nx2h_arm_main_recovery(&back);
	struct nx2p_step s;
#ifdef NX2_SWITCH2
	nx2h_heap_baseline();
#endif
	nx2p_write_map("before the host layer");
	nx2p_begin(&s, NX2P_PREBOOT, PH("HOST"), "nx2h_init()");
	hrc = nx2h_init();
	const struct nx2h_info *hi = nx2h_info();
	if (nx2p_end(&s, hrc == 0, (uint64_t)(int64_t)hrc, "%s | title=%s profile=%s guest_memory=%llu MiB image_window=%#llx+%llu GiB", nx2h_strerror(hrc),
		     hi->host_title, hi->profile, (unsigned long long)(hi->mem_avail_at_start >> 20), (unsigned long long)hi->image_lo,
		     (unsigned long long)((hi->image_hi - hi->image_lo) >> 30)))
		say("The host layer does not start, its measurements are left out.");
	if (!hrc && strcmp(hi->profile, "mkw"))
		say("NOTE: This is not Mario Kart World. Other games may have too little kernel memory.");
	nx2p_begin(&s, NX2P_PREBOOT, PH("HOST.THREADS"), "nx2h_thread_selftest()");
	int tid = hrc ? 0 : nx2h_thread_selftest();
	(void)nx2p_end(&s, tid == 1, (uint64_t)(int64_t)tid, "a thread sees the id that create returned");

	static const struct { const char *title; const struct nx2p_probe *list; int needs_host; } lists[] = {
		{ "Environment", nx2p_probes_env, 0 },
		{ "Memory and images", nx2p_probes_memory, 1 },
		{ "Threads", nx2p_probes_thread, 1 },
		{ "Memory card", nx2p_probes_card, 0 },
	};
	for (unsigned i = 0; i < sizeof(lists) / sizeof(lists[0]); i++) {
		nx2p_snprintf(b, sizeof(b), "-- %u of 5: %s", i + 1, lists[i].title);
		say(b);
		if (lists[i].needs_host && hrc) {
			nx2p_log(NX2P_PREBOOT, NX2P_K, PH("MAIN"), "SKIP", "%s needs the host layer", lists[i].title);
			t.skipped++;
			continue;
		}
		nx2p_run_list(lists[i].list, &t);
	}
	/* the driver may end the game: what is known so far must be on the card */
	(void)nx2p_write_results();
	say("-- 5 of 5: Graphics. The text disappears for a moment.");
	nx2p_log_flush();
	nx2p_screen_close();
	nx2p_run_list(nx2p_probes_gpu, &t);
	if (nx2p_screen_open() == 0)
		head();
	nx2p_write_map("after all measurements");

results:
	nx2p_log_screen(nx2p_screen_print);
	nx2p_put_u64(PH("TALLY"), "tally.run", (uint64_t)t.run, "");
	nx2p_put_u64(PH("TALLY"), "tally.ok", (uint64_t)t.ok, "");
	nx2p_put_u64(PH("TALLY"), "tally.failed", (uint64_t)t.failed, "");
	nx2p_put_u64(PH("TALLY"), "tally.skipped", (uint64_t)t.skipped, "");
	nx2p_put_u64(PH("TALLY"), "tally.leaks", (uint64_t)t.leaks, "");
	nx2p_put_bool(PH("TALLY"), "tally.cut_off", fatal);
	int wrote = nx2p_write_results();
	struct nx2p_log_stats ls;
	nx2p_log_stats(&ls);
	head();
	nx2p_snprintf(b, sizeof(b), "DONE: %d measurements, %d worked, %d did not, %d left out", t.run, t.ok, t.failed, t.skipped);
	say(b);
	if (t.leaks) {
		nx2p_snprintf(b, sizeof(b), "%d measurements did not give everything back (see the log)", t.leaks);
		say(b);
	}
	if (fatal)
		say("The measurement was broken off, report in 99_crash_dump.log");
	if (wrote || !nx2p_log_is_open() || ls.write_errors || ls.lost)
		say("NOTE: The log is incomplete. Is the memory card full?");
	nx2p_snprintf(b, sizeof(b), "Log: %s", nx2p_log_dir()[0] ? nx2p_log_dir() : "none, the memory card cannot be written to");
	say(b);
	say("");
	say("Plus: quit");
	nx2p_log_flush();
	nx2p_watch(0);
	while (!nx2p_app_exit_wanted() && !(nx2p_keys() & NX2P_KEY_PLUS))
		nx2h_sleep_ns(16000000);

	int closing = nx2p_app_exit_wanted();
	nx2h_disarm_main_recovery();
	nx2p_screen_close();   /* its two pictures are lent to the GPU: nx2h_fini() would count them */
	nx2p_begin(&s, NX2P_PREBOOT, PH("HOST"), "nx2h_fini()");
	int odd = hrc ? 0 : nx2h_fini();
	(void)nx2p_end(&s, odd == 0, (uint64_t)odd, "blocks still lent");
	nx2p_app_close();
	const char *why = fatal ? "cut off" : closing ? "closed from the HOME menu" : "finished";
#ifdef NX2_SWITCH2
	nx2p_leave(fatal || closing ? NX2P_LEAVE_GAME : NX2P_LEAVE_MENU, why);
#else
	nx2p_log_close(why);
#endif
	return fatal ? 3 : t.failed ? 1 : 0;
}
