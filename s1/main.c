/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone stage 1: our kernel on the console, tested by itself.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Boots the kernel with a small disk and runs every guest test that the
 * packages brought along (binder, buffers, processes, memory), then the ones
 * that need the GPU. No input, no network. A test may end the game: the next
 * start says which one it was and goes on behind it.
 */
#include <stdlib.h>

#include "app.h"
#include "buffers.h"
#include "nx2host.h"
#include "nx2p_log.h"
#include "stage.h"
#include "tests.h"

#define PH(x) NX2P_STAGE "." x
#define say stage_say

static int count[S1_FATES];

static void before(struct nx2p_tally *t)
{
	say("-- Threads");
	nx2p_run_list(nx2p_probes_thread, t);
}

static int prepare(void)
{
	const char *list = "/etc/nx2phone/tests.txt";
#ifndef NX2_SWITCH2
	if (getenv("NX2P_S1_LIST"))
		list = getenv("NX2P_S1_LIST");
#endif
	if (s1_load(list))
		return -1;
	int crashed = s1_state_load(stage_root);
	if (crashed >= 0)
		say("The last run ended in test %s. It goes on behind it.", s1_tests[crashed].name);
	return 0;
}

/* the open tests of one kind; -1: stop */
static int run_all(int gfx)
{
	int open = 0, at = 0;
	for (int i = 0; i < s1_count; i++)
		open += s1_tests[i].fate == S1_OPEN && s1_tests[i].gfx == gfx;
	for (int i = 0; i < s1_count; i++) {
		struct s1_test *t = &s1_tests[i];
		if (t->fate != S1_OPEN || t->gfx != gfx)
			continue;
		if (nx2p_app_exit_wanted())
			return -1;
		int rc = s1_run(t, stage_out, stage_root);
		say("%3d/%-3d %-8s %-32s %6u ms", ++at, open, s1_fate_name(t->fate), t->name, t->ms);
		if (rc)
			return -1;
	}
	return 0;
}

static void run(struct nx2p_tally *t)
{
	const struct nx2_buffers_config cfg = { .pace_60hz = -1, .use_external_egl_dpy = 1 };
	say("-- Tests (%d)", s1_count);
	if (run_all(0) || nx2h_fatal_requested())
		return;
	say("-- Graphics. The text disappears, then a test picture comes.");
	if (!stage_gpu_start(&cfg))
		(void)run_all(1);
	stage_gpu_stop();
	if (!nx2p_app_exit_wanted())
		nx2p_run_list(nx2p_probes_gpu_share, t);
	if (nx2p_screen_open() == 0)
		stage_head();
}

static void results(int cut_off)
{
	for (int i = 0; i < s1_count; i++) {
		char key[48];
		if (cut_off && s1_tests[i].fate == S1_STARTED)
			s1_tests[i].fate = S1_CRASH;
		count[s1_tests[i].fate]++;
		nx2p_snprintf(key, sizeof(key), "s1.%.40s", s1_tests[i].name);
		nx2p_put_str(PH("RESULTS"), key, "%s", s1_fate_name(s1_tests[i].fate));
	}
	if (cut_off && s1_count)
		(void)s1_state_save(stage_root);
	nx2p_put_u64(PH("TALLY"), "tally.tests", (uint64_t)s1_count, "");
	nx2p_put_u64(PH("TALLY"), "tally.tests_ok", (uint64_t)count[S1_OK], "");
}

static int summary(void)
{
	for (int i = 0, n = 0; i < s1_count; i++)
		if (s1_tests[i].fate != S1_OK && n++ < 25)
			say("%-8s %s", s1_fate_name(s1_tests[i].fate), s1_tests[i].name);
	say("%s: %d of %d tests passed, %d failed, %d crashes, %d open", count[S1_OPEN] || !s1_count ? "END" : "DONE", count[S1_OK], s1_count,
	    count[S1_FAIL] + count[S1_TIMEOUT], count[S1_CRASH], count[S1_OPEN]);
	return count[S1_OK] != s1_count || !s1_count;
}

static const char *const writable[] = { "/tmp", "/run", "/data", "/var/tmp", "/mnt", "/root", NULL };
const struct stage nx2p_stage = {
	.title = "Stage 1, kernel self-test", .kernel_mib = 512, .writable = writable,
	.before = before, .prepare = prepare, .run = run, .results = results, .summary = summary,
};
