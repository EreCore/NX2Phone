/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone stage 4: the phone system starts itself. Its own init, unchanged
 * from the official package, is process 1 and brings up the services; so far
 * those that a picture needs (os/init/nx2phone-picture.rc).
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * First without the GPU, then with it: if init's part ends the game, that has
 * nothing to do with the driver. A step that ended the game is not tried again
 * before the next round. What happened up to the end is in 05_flight.bin.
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
#define SECONDS 180             /* then the picture ends by itself */
#define ALONE 20                /* seconds for the start without a picture */

enum { ALONE_STEP, PICTURE, STEPS };
static const struct s1_test steps[STEPS] = {
	[ALONE_STEP] = { .name = "init", .path = "-" },
	[PICTURE] = { .name = "init_picture", .path = "-" },
};

static int prepare(void)
{
	if (!nx2flight_card(nx2p_log_dir()))    /* says itself if it fails */
		nx2p_log_gather(1);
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
	if (s1_tests[ALONE_STEP].fate == S1_OPEN) {
		char *argv[] = { "/vendor/bin/nx2start", "-i", "-t", seconds, NULL };
		say("-- The real start program of the phone, without a picture yet");
		say("This takes about %d seconds.", ALONE + 5);
		nx2p_snprintf(seconds, sizeof(seconds), "%d", ALONE);
		begin(ALONE_STEP);
		int rc = picture_run(argv, ALONE);
		end(ALONE_STEP, !rc && !picture_died);
	}
	if (s1_tests[PICTURE].fate != S1_OPEN)
		return;
	say("-- The same with a picture");
	say("The screen goes black now. After about 10 to 30 seconds");
	say("the start animation begins. Plus ends it, otherwise it ends after");
	say("It ends by itself after %d minutes.", SECONDS / 60);
	if (picture_wait_or_key(6000))
		return;
	struct nx2_buffers_config cfg;
	picture_config(&cfg);
	if (!stage_gpu_start(&cfg)) {
		char *argv[] = { "/vendor/bin/nx2start", "-i", "-t", seconds, "-p", "ro.nx2.picture=1", NULL };
		nx2p_snprintf(seconds, sizeof(seconds), "%d", SECONDS);
		begin(PICTURE);
		int rc = picture_run(argv, SECONDS);
		stage_gpu_stop();
		if (nx2p_screen_open() == 0)
			stage_head();
		end(PICTURE, picture_shown > 0 && !picture_died && !rc);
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
		nx2p_snprintf(key, sizeof(key), "s4.step.%.32s", s1_tests[i].name);
		nx2p_put_str(PH("RESULTS"), key, "%s", s1_fate_name(s1_tests[i].fate));
	}
	if (cut_off && s1_count)
		(void)s1_state_save(stage_root);
	picture_results("s4");
}

static int summary(void)
{
	int good = picture_shown > 0 && !picture_died && !picture_rc;
	for (int i = 0; i < s1_count; i++)
		say("%-8s %s", s1_fate_name(s1_tests[i].fate), s1_tests[i].name);
	picture_say(good);
	return !good;
}

static const char *const writable[] = { "/data", "/mnt", NULL };
const struct stage nx2p_stage = {
	.title = "Stage 4, the real start", .kernel_mib = 512, .writable = writable,
	.kernel_args = "androidboot.hardware=nx2 androidboot.selinux=permissive "
		       "androidboot.init_rc=/system/etc/init/hw/nx2phone-picture.rc",
	.prepare = prepare, .run = run, .results = results, .summary = summary,
	.state = "s4-" NX2P_COMMIT ".txt",   /* a new build tries again what ended the old one */
	.fibers = 1,
};
