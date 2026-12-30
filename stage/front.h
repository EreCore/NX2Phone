/* SPDX-License-Identifier: GPL-2.0-or-later
 * What ends while an app is in front: everything that it does not need.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Nobody lists what an app needs. Android judges every program by who uses it, and a program that was ended and is back
 * while the same app is in front is needed by it: that one stays. The start page sleeps, and is back at once, as long as
 * there is room. When the app needs that memory as well, it goes too, and it is back before anybody asks for it as soon
 * as there is room again.
 * An app that was in front and is not any more has been left. Android may still call it important, for a video that
 * stands still for instance, and had the start page end instead (run 0056): when it gets tight, those go first.
 */
#ifndef NX2P_STAGE_FRONT_H
#define NX2P_STAGE_FRONT_H

#include <stdint.h>

enum { FRONT_UNKNOWN, FRONT_START /* the start page */, FRONT_APP, FRONT_GAME };

struct front_prog {
	int pid;
	int value;                      /* oom_score_adj: from 600 on it is only kept in case it is wanted again */
	unsigned age_ms;                /* since it was seen for the first time */
	const char *name;
	int always;                     /* the user lets this app run in the background for ever: it is not asked for here */
	int end;                        /* the answer: it goes */
};

/* The apps that did not come with the phone, and which of them the user lets run in the background for ever: Android's own
 * setting ("battery use: unrestricted"), told by ConsoleService. One name a line, '+' before those, '-' before the others. */
struct front_apps {
	int count;
	struct { char name[63], always; } app[96];
};
enum { APP_OF_THE_PHONE, APP_INSTALLED, APP_ALWAYS };

void front_apps_read(struct front_apps *a, const char *text);
/* What the app of this program ("org.example" or "org.example:page") is */
int front_app_kind(const struct front_apps *a, const char *name);
/* Who goes first when memory runs out, the largest number: whoever Android values least. What the user lets run for ever
 * comes after all of them, though Android calls it unimportant whenever it has nothing to do (a push service went before the start
 * page, run 0099). Only what is seen or heard right now matters more. */
int front_order(int value, int always);

struct front {
	int what;
	char app[64];
	uint64_t since;                 /* in front since then */
	uint64_t scarce, plenty;        /* memory has been so since then, 0: it is not */
	int no_start;                   /* the memory of the start page is needed: nobody may hold it */
	int gone;
	char names[32][64];             /* ended since this app is in front */
	char left[8][64];               /* apps that were in front before, the last one first */
};

/* What is in front now, and which of these go. Returns how many. */
int front_judge(struct front *f, int what, const char *app, struct front_prog *p, int n, unsigned free_mib, uint64_t now);
/* The app that was left and has this program, or NULL */
const char *front_left(const struct front *f, const char *name);

#endif
