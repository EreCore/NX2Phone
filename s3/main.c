/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone stage 3: the first picture. The phone system's own SurfaceFlinger
 * and boot animation, unchanged from the official package, on our kernel, our
 * buffers and our driver. No Java, no input, no sound, no network.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * It goes step by step, as the first run on the console ended the game without
 * a word: small programs of the phone system without the GPU, the GPU alone,
 * both, and only then the picture. If a program ends the game, the next start
 * repeats it once with every system call and the page rights in the log, and
 * the one after that goes on behind it. Always watching costs too much: a line
 * takes 8 ms on the console, and the smallest program makes 2750 calls.
 *
 * guest/start/nx2start.cpp starts the services inside; what it and they say
 * goes into 04_android_init_logcat.log. A few pictures are saved beside the
 * logs as they were given to the screen.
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
#include "rt.h"
#include "stage.h"
#include "tests.h"

#define PH(x) NX2P_STAGE "." x
#define say stage_say
#define SECONDS 180             /* then it ends by itself */

enum { TRUE, LIST, SERVICES, GPU, BOTH, PICTURE, STEPS };
static const struct s1_test steps[STEPS] = {
	[TRUE] = { .name = "bionic", .path = "/system/bin/toybox", .args = "true", .seconds = 30 },
	[LIST] = { .name = "libraries", .path = "/system/bin/linker64", .args = "--list /system/bin/surfaceflinger", .seconds = 40 },
	[SERVICES] = { .name = "services", .path = "/vendor/bin/nx2start", .args = "-t 2 -s servicemanager", .seconds = 40 },
	[GPU] = { .name = "graphics", .path = "-" },
	[BOTH] = { .name = "graphics_bionic", .path = "/system/bin/toybox", .args = "true", .seconds = 30 },
	[PICTURE] = { .name = "first_picture", .path = "-" },
};
static char *const env[] = { "PATH=/system/bin:/vendor/bin", "HOME=/data", "TERM=dumb", NULL };
static char *const watched_env[] = { "PATH=/system/bin:/vendor/bin", "HOME=/data", "TERM=dumb", "LD_DEBUG=calls,timing", NULL };
static int watch = -1;      /* the step that ended the game last time */
static int recorded;

static int prepare(void)
{
	recorded = !nx2flight_card(nx2p_log_dir());   /* says itself if it fails */
	nx2p_log_gather(recorded);
	for (int i = 0; i < STEPS; i++)
		s1_tests[i] = steps[i];
	s1_count = STEPS;
	s1_state_file = "s3-" NX2P_COMMIT ".txt";   /* a new build tries again what ended the old one */
	s1_env = env;
	setenv("NX2_TRACE", "toybox,linker64,nx2start,servicemanager", 1);
	int crashed = s1_state_load(stage_root);
	/* not the picture: waiting for the card at each call, it does not come
	 * in time, and the recorder keeps all but the last milliseconds */
	int again = crashed >= 0 && steps[crashed].path[0] == '/' && !s1_tests[crashed].ms;
	for (int i = 0; i < STEPS; i++)
		if (i != crashed && s1_tests[i].fate == S1_CRASH && s1_tests[i].ms == 1)
			again = 0;   /* one step seen twice is enough, each start costs a minute */
	if (again) {
		watch = crashed;
		s1_tests[crashed].fate = S1_OPEN;
		say("The last run ended in step \"%s\". It is repeated and watched closely.", s1_tests[crashed].name);
		say("That takes up to two minutes.");
	} else if (crashed >= 0)
		say("The last run ended in step \"%s\". It goes on behind it.", s1_tests[crashed].name);
	if (crashed >= 0)
		(void)s1_state_save(stage_root);   /* says itself if it fails */
	return 0;
}

/* a step of the host itself: on the card before it begins */
static void begin(int i)
{
	s1_tests[i].fate = S1_STARTED;
	s1_tests[i].run = nx2p_log_run();
	s1_tests[i].ms = 0;
	(void)s1_state_save(stage_root);
#ifndef NX2_SWITCH2
	/* for the test: the game ends four seconds into this step */
	if (getenv("NX2P_S1_DIE") && !strcmp(getenv("NX2P_S1_DIE"), s1_tests[i].name)) {
		nx2p_log(NX2P_GUEST, NX2P_K, PH("TEST"), "INFO", "the game ends in four seconds");
		(void)alarm(4);
	}
#endif
}

static void end(int i, int good)
{
	s1_tests[i].fate = good ? S1_OK : S1_FAIL;
	(void)s1_state_save(stage_root);
}

/* a program; 0: go on */
static int program(int i)
{
	if (s1_tests[i].fate != S1_OPEN)
		return 0;
	extern int nx2_trace;
	/* the page rights after each change of memory: only for the smallest
	 * program, a large one makes thousands of them */
	s1_watched = nx2_trace = i == watch;
	nx2p_log_gather(recorded && !nx2_trace);
	nx2_verify = nx2_trace && (i == TRUE || i == BOTH);
	s1_env = nx2_trace ? watched_env : env;
	if (nx2_trace)
		s1_tests[i].seconds = 180;
	int rc = s1_run(&s1_tests[i], stage_out, stage_root);
	s1_watched = nx2_trace = nx2_verify = 0;
	nx2p_log_gather(recorded);
	say("%-8s %-16s %6u ms", s1_fate_name(s1_tests[i].fate), s1_tests[i].name, s1_tests[i].ms);
	return rc;
}

static void run(struct nx2p_tally *t)
{
	struct nx2_buffers_config cfg;
	char seconds[12], *argv[] = { "/vendor/bin/nx2start", "-t", seconds, NULL };
	(void)t;
	picture_config(&cfg);
	nx2p_snprintf(seconds, sizeof(seconds), "%d", SECONDS);
	say("-- Programs of the phone, without graphics yet");
	if (program(TRUE))
		return;
	const int bionic = s1_tests[TRUE].fate != S1_CRASH;
	if (bionic && (program(LIST) || program(SERVICES)))
		return;
	if (s1_tests[GPU].fate == S1_OPEN) {
		say("-- Graphics alone. The screen is black for three seconds.");
		begin(GPU);
		int rc = stage_gpu_start(&cfg);
		int leave = !rc && picture_wait_or_key(3000);
		stage_gpu_stop();
		if (nx2p_screen_open() == 0)
			stage_head();
		end(GPU, !rc);
		say("%-8s %s", s1_fate_name(s1_tests[GPU].fate), s1_tests[GPU].name);
		if (leave)
			return;
	}
	if (!bionic || s1_tests[GPU].fate != S1_OK || s1_tests[PICTURE].fate != S1_OPEN) {
		say("No picture this time, a step before it is not in order.");
		return;
	}
	say("-- The first picture");
	if (s1_tests[TRUE].fate != S1_OK || s1_tests[LIST].fate != S1_OK || s1_tests[SERVICES].fate != S1_OK)
		say("A step before it was not in order. It is tried all the same.");
	say("The screen goes black now. After about 10 to 30 seconds");
	say("the start animation begins. Plus ends it, otherwise it ends after");
	say("It ends by itself after %d minutes.", SECONDS / 60);
	if (picture_wait_or_key(6000))
		return;
	if (!stage_gpu_start(&cfg) && !program(BOTH)) {
		begin(PICTURE);
		int rc = picture_run(argv, SECONDS);
		end(PICTURE, picture_shown > 0 && !picture_died && !rc);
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
		nx2p_snprintf(key, sizeof(key), "s3.step.%.32s", s1_tests[i].name);
		nx2p_put_str(PH("RESULTS"), key, "%s", s1_fate_name(s1_tests[i].fate));
	}
	if (cut_off && s1_count)
		(void)s1_state_save(stage_root);
	picture_results("s3");
}

static int summary(void)
{
	int good = picture_shown > 0 && !picture_died;
	for (int i = 0; i < s1_count; i++)
		say("%-8s %s", s1_fate_name(s1_tests[i].fate), s1_tests[i].name);
	picture_say(good);
	return !good;
}

static const char *const writable[] = { "/data", "/mnt", NULL };
const struct stage nx2p_stage = {
	.title = "Stage 3, the first picture", .kernel_mib = 512, .writable = writable,
	.prepare = prepare, .run = run, .results = results, .summary = summary,
};
