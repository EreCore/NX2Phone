/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone stage 5: the whole phone system. init with its own, unchanged start
 * script brings up every service, the Java system among them (disk "phone").
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * What happened up to the end is in 05_flight.bin, as in the stages before.
 */
#include <stdlib.h>
#include <string.h>
#include <lkl.h>

#include "app.h"
#include "buffers.h"
#include "nx2host.h"
#include "nx2flight.h"
#include "nx2p_log.h"
#include "nx2p_commit.h"
#include "picture.h"
#include "stage.h"
#include "tests.h"

#define PH(x) NX2P_STAGE "." x
#define say stage_say
#define SECONDS 7200            /* then it ends by itself, so that nobody fills the card with logs */

enum { PHONE, STEPS };
static const struct s1_test steps[STEPS] = {
	[PHONE] = { .name = "phone", .path = "-" },
};

static int prepare(void)
{
#ifdef NX2P_DEV
	(void)nx2flight_card(nx2p_log_dir());   /* says itself if it fails */
	nx2p_log_gather(1);
#else
	/* The release writes down what goes wrong, and how it began and ended. */
	nx2p_log_gather(1);
	nx2p_log_quiet(1);
#endif
	for (int i = 0; i < STEPS; i++)
		s1_tests[i] = steps[i];
	s1_count = STEPS;
	stage_resume();
	return 0;
}

/* on the card before the step begins */
static void begin(int i)
{
	s1_tests[i].fate = S1_STARTED;
	s1_tests[i].run = nx2p_log_run();
	s1_tests[i].ms = 0;
	(void)s1_state_save(stage_root);
}

static void end(int i, int good)
{
	s1_tests[i].fate = good ? S1_OK : S1_FAIL;
	(void)s1_state_save(stage_root);
	say("%-8s %s", s1_fate_name(s1_tests[i].fate), s1_tests[i].name);
}

static void run(struct nx2p_tally *t)
{
	char seconds[12];
	(void)t;
	if (s1_tests[PHONE].fate != S1_OPEN)
		return;
	say("[START ] Android");
	if (nx2p_app_exit_wanted())
		return;
	struct nx2_buffers_config cfg;
	picture_config(&cfg);
	if (!stage_gpu_start(&cfg)) {
		char *argv[] = { "/vendor/bin/nx2start", "-i", "-t", seconds,
			/* Let Zygote bind each package's private data and OBB paths.
			 * MediaProvider rejects direct FUSE lookups of these paths. */
			"-p", "persist.sys.vold_app_data_isolation_enabled=true", NULL };
		nx2p_snprintf(seconds, sizeof(seconds), "%d", SECONDS);
		begin(PHONE);
		int rc = picture_run(argv, SECONDS);
		stage_gpu_stop();
		if (nx2p_screen_open() == 0)
			stage_head();
		end(PHONE, picture_shown > 0 && !picture_died && !rc);
		return;
	}
	stage_gpu_stop();
	if (nx2p_screen_open() == 0)
		stage_head();
}

static void results(int cut_off)
{
	for (int i = 0; i < s1_count; i++) {
		char key[48];
		if (cut_off && s1_tests[i].fate == S1_STARTED)
			s1_tests[i].fate = S1_CRASH;
		nx2p_snprintf(key, sizeof(key), "s5.step.%.32s", s1_tests[i].name);
		nx2p_put_str(PH("RESULTS"), key, "%s", s1_fate_name(s1_tests[i].fate));
	}
	if (cut_off && s1_count)
		(void)s1_state_save(stage_root);
	picture_results("s5");
}

static int summary(void)
{
	int good = picture_shown > 0 && !picture_died && !picture_rc;
	for (int i = 0; i < s1_count; i++)
		say("%-8s %s", s1_fate_name(s1_tests[i].fate), s1_tests[i].name);
	picture_say(good);
	return !good;
}

static const char *const writable[] = { "/metadata", "/mnt", NULL };
const struct stage nx2p_stage = {
	/* Most of it is the kernel's file cache: every program loads the same 250 libraries, the
	 * runtime and the framework. With 512 MiB it had to forget them again and again, and the
	 * console read 3 GiB from the card in five minutes (run 0020). What it gets the programs do
	 * not have: of the console's 8.5 GiB this, the graphics driver and the programs all live. */
	/* Run 32 ran short of contiguous pages for a 1 MiB policy snapshot during boot, and it got 896 MiB.
	 * Since then half a GiB of files is no longer kept twice (nx2_cache_forget), or no longer read at all. */
	.title = "LineageOS 24", .kernel_mib = 544, .writable = writable, .data = 1,
	.kernel_args = "androidboot.hardware=nx2 androidboot.selinux=permissive "
		       "binder_pool_mb=96",
	.prepare = prepare, .run = run, .results = results, .summary = summary,
	.state = "s5-" NX2P_COMMIT ".txt",   /* a new build tries again what ended the old one */
	.fibers = 2,   /* with a thread of the console for each there is no picture: it has 128 (run 0022) */
	.retry_interrupted = 1, .control = 1, .memory = 1, .net = 1,
};
