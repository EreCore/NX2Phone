/* SPDX-License-Identifier: GPL-2.0-or-later
 * What ends while an app is in front, and what stays (stage/front.c).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <stdio.h>
#include <string.h>

#include "../../stage/front.h"

#define S 1000000000ULL
static int bad;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad = 1; } } while (0)

static struct front f;
static struct front_prog p[] = {
	{ 1, 100, 60000, "com.android.launcher3", 0, 0 },
	{ 2, 905, 60000, "com.android.calculator2", 0, 0 },
	{ 3, 905, 60000, "com.android.inputmethod.latin", 0, 0 },
	{ 4, 700, 60000, "org.example.before", 0, 0 },
	{ 5, 0, 60000, "org.example", 0, 0 },
	{ 6, 915, 60000, "org.example:page", 0, 0 },
	{ 7, -800, 60000, "system_server", 0, 0 },
	{ 8, 200, 60000, "org.example.music", 0, 0 },      /* the user hears it */
	{ 9, 905, 60000, "org.example.other", 0, 0 },      /* another app whose name begins like this one's */
};
enum { START, CALC, KEYS, BEFORE, ITSELF, PAGE, SYSTEM, MUSIC, OTHER, N };

static int judge(int what, const char *app, unsigned mib, uint64_t now) { return front_judge(&f, what, app, p, N, mib, now); }

int main(void)
{
	uint64_t t = 100 * S;
	/* on the start page nothing ends, and nobody who only passes by ends anything */
	CHECK(judge(FRONT_START, "com.android.launcher3", 300, t) == 0);
	CHECK(judge(FRONT_START, "com.android.launcher3", 300, t + 60 * S) == 0 && !f.no_start);
	t += 100 * S;
	CHECK(judge(FRONT_APP, "org.example", 2000, t) == 0);
	CHECK(judge(FRONT_APP, "org.example", 2000, t + S) == 0);
	/* what is only kept in case goes at once. The keyboard, the page it came from and its own programs stay */
	p[OTHER].age_ms = 1000;
	CHECK(judge(FRONT_APP, "org.example", 2000, t + 2 * S) == 1 && p[CALC].end);
	p[OTHER].age_ms = 6000;
	CHECK(judge(FRONT_APP, "org.example", 2000, t + 7 * S) == 1 && p[OTHER].end);
	/* both are back: this app needs them */
	CHECK(judge(FRONT_APP, "org.example", 2000, t + 10 * S) == 0);
	/* the app before it: only when there is not plenty, and not at once */
	CHECK(judge(FRONT_APP, "org.example", 2000, t + 13 * S) == 0);
	CHECK(judge(FRONT_APP, "org.example", 1400, t + 14 * S) == 1 && p[BEFORE].end);
	/* another app: what the one before needed counts no longer */
	t += 100 * S;
	p[BEFORE].value = 0;
	p[ITSELF].value = 700;
	CHECK(judge(FRONT_APP, "org.example.before", 1200, t) == 0);
	CHECK(judge(FRONT_APP, "org.example.before", 1200, t + 2 * S) == 3 && p[CALC].end && p[PAGE].end && p[OTHER].end && !p[KEYS].end);
	CHECK(judge(FRONT_APP, "org.example.before", 1200, t + 12 * S) == 1 && p[ITSELF].end);
	CHECK(!f.no_start);
	/* memory stays scarce: the start page is let go, but it ends only when nobody holds it any more */
	CHECK(judge(FRONT_APP, "org.example.before", 800, t + 20 * S) == 0 && !f.no_start);
	CHECK(judge(FRONT_APP, "org.example.before", 1000, t + 21 * S) == 0 && judge(FRONT_APP, "org.example.before", 800, t + 22 * S) == 0 && !f.no_start);
	CHECK(judge(FRONT_APP, "org.example.before", 800, t + 24 * S) == 0 && f.no_start && !p[START].end);
	p[START].value = 600;
	CHECK(judge(FRONT_APP, "org.example.before", 800, t + 25 * S) == 1 && p[START].end);
	p[START].value = -1000;                         /* it is gone */
	CHECK(judge(FRONT_APP, "org.example.before", 1200, t + 60 * S) == 0 && f.no_start);
	/* there is room again, for a while: it comes back before anybody asks for it */
	CHECK(judge(FRONT_APP, "org.example.before", 1600, t + 61 * S) == 0 && f.no_start);
	CHECK(judge(FRONT_APP, "org.example.before", 1600, t + 70 * S) == 0 && f.no_start);
	CHECK(judge(FRONT_APP, "org.example.before", 1600, t + 77 * S) == 0 && !f.no_start);
	/* a game: everything at once, the keyboard too, and the start page does not come back in the middle of it */
	t += 200 * S;
	p[START].value = 100;
	CHECK(judge(FRONT_GAME, "org.example.game", 1000, t) == 0);
	CHECK(judge(FRONT_GAME, "org.example.game", 1000, t + S / 2) == 5 && p[KEYS].end == 1 && p[MUSIC].end == 0 && p[SYSTEM].end == 0 && p[START].end == 0);
	for (int i = 0; i < N; i++)
		p[i].value = i == START ? 100 : 0;
	CHECK(judge(FRONT_GAME, "org.example.game", 400, t + 7 * S) == 0 && judge(FRONT_GAME, "org.example.game", 400, t + 9 * S) == 0 && f.no_start);
	CHECK(judge(FRONT_GAME, "org.example.game", 2000, t + 90 * S) == 0 && f.no_start);
	/* from one app to the next it stays away, on the start page it is wanted at once */
	CHECK(judge(FRONT_APP, "org.example", 1000, t + 91 * S) == 0 && f.no_start);
	CHECK(judge(FRONT_START, "com.android.launcher3", 400, t + 92 * S) == 0 && !f.no_start);
	/* The start page comes while the browser left behind has everything: its page goes first, then as much as is needed.
	 * Android still says 50 for a video that stands still (run 0056) */
	static struct front_prog b[] = {
		{ 20, 50, 60000, "org.example.browser", 0, 0 },
		{ 21, 50, 60000, "org.example.browser:page", 0, 0 },
		{ 22, 100, 100, "com.android.launcher3", 0, 0 },
		{ 23, 201, 60000, "com.android.inputmethod.latin", 0, 0 },
	};
	t += 300 * S;
	CHECK(front_judge(&f, FRONT_APP, "org.example.browser", b, 4, 340, t) == 0);
	CHECK(front_judge(&f, FRONT_START, "com.android.launcher3", b, 4, 340, t + 5 * S) == 1 && b[1].end && !b[0].end && !b[2].end);
	CHECK(front_left(&f, "org.example.browser") && front_left(&f, "org.example.browser:page") && !front_left(&f, "org.example.browserlike"));
	b[1].value = -1000;
	CHECK(front_judge(&f, FRONT_START, "com.android.launcher3", b, 4, 900, t + 6 * S) == 0);
	CHECK(front_judge(&f, FRONT_START, "com.android.launcher3", b, 4, 300, t + 7 * S) == 0);         /* it takes it right now */
	CHECK(front_judge(&f, FRONT_START, "com.android.launcher3", b, 4, 100, t + 8 * S) == 1 && b[0].end);
	/* later, or when it was there all the time, nobody goes for it */
	CHECK(front_judge(&f, FRONT_START, "com.android.launcher3", b, 4, 300, t + 20 * S) == 0);
	CHECK(front_judge(&f, FRONT_APP, "org.example.browser", b, 4, 340, t + 30 * S) == 0 && !front_left(&f, "org.example.browser"));
	/* there is enough for both: the video goes on when somebody comes back */
	b[1].value = 50;
	CHECK(front_judge(&f, FRONT_START, "com.android.launcher3", b, 4, 690, t + 35 * S) == 0);
	CHECK(front_judge(&f, FRONT_START, "com.android.launcher3", b, 4, 410, t + 35 * S + S / 5) == 1);  /* somebody else took it */
	CHECK(front_judge(&f, FRONT_START, "com.android.launcher3", b, 4, 380, t + 35 * S + 2 * S / 5) == 0);
	CHECK(front_judge(&f, FRONT_APP, "org.example.browser", b, 4, 340, t + 37 * S) == 0);
	b[2].age_ms = 60000;
	CHECK(front_judge(&f, FRONT_START, "com.android.launcher3", b, 4, 340, t + 40 * S) == 0);
	/* a program that is only kept in case goes before the game, and nobody whom the system still holds */
	{
		static struct front_prog g[] = {
			{ 30, 0, 60000, "org.example.game", 0, 0 },
			{ 31, 905, 9000, "com.android.permissioncontroller", 0, 0 },
			{ 32, 100, 90000, "org.example.held", 0, 0 },
		};
		CHECK(front_judge(&f, FRONT_GAME, "org.example.game", g, 3, 290, t + 41 * S) == 0);
		CHECK(front_judge(&f, FRONT_START, "com.android.launcher3", g, 3, 290, t + 41 * S + S / 5) == 1 && g[1].end && !g[0].end);
		CHECK(front_judge(&f, FRONT_START, "com.android.launcher3", g, 3, 300, t + 41 * S + 2 * S / 5) == 0);
		g[1].value = 100;
		CHECK(front_judge(&f, FRONT_START, "com.android.launcher3", g, 3, 100, t + 42 * S) == 1 && g[0].end);
	}
	/* a question of the system belongs to the app that asks: the game under it is still in front */
	CHECK(front_judge(&f, FRONT_GAME, "org.example.game", b, 4, 900, t + 42 * S) == 0 && f.what == FRONT_GAME);
	CHECK(front_judge(&f, FRONT_APP, "com.android.permissioncontroller", b, 4, 900, t + 43 * S) >= 0 && f.what == FRONT_GAME);
	CHECK(!strcmp(f.app, "org.example.game") && !front_left(&f, "org.example.game") && f.since == t + 42 * S);
	CHECK(front_judge(&f, FRONT_GAME, "org.example.game", b, 4, 900, t + 44 * S) >= 0 && f.since == t + 42 * S);
	CHECK(front_judge(&f, FRONT_START, "com.android.launcher3", b, 4, 900, t + 45 * S) == 0 && front_left(&f, "org.example.game"));
	CHECK(front_judge(&f, FRONT_APP, "com.android.permissioncontroller", b, 4, 900, t + 46 * S) == 0 && f.what == FRONT_APP);
	/* the last eight apps are remembered, each once */
	for (int i = 0; i < 20; i++) {
		char name[40];
		snprintf(name, sizeof(name), "org.example.n%d", i % 9);
		(void)front_judge(&f, FRONT_APP, name, b, 4, 2000, t + (50 + (uint64_t)i) * S);
	}
	CHECK(front_left(&f, "org.example.n0") && front_left(&f, "org.example.n2:x") && !front_left(&f, "org.example.n1") && !front_left(&f, "org.example.browser"));
	/* many names, and long ones */
	static char names[60][90];
	static struct front_prog many[60];
	for (int i = 0; i < 60; i++) {
		snprintf(names[i], sizeof(names[i]), "org.example.%070d", i);
		many[i] = (struct front_prog){ 100 + i, 905, 60000, names[i], 0, 0 };
	}
	CHECK(front_judge(&f, FRONT_APP, names[3], many, 60, 2000, t + 200 * S) == 0);
	CHECK(front_judge(&f, FRONT_APP, names[3], many, 60, 2000, t + 203 * S) > 0 && f.gone <= 32);
	/* what the user lets run in the background for ever stays, with its other programs */
	static struct front_apps list;
	front_apps_read(&list, "+org.example.push\n-org.example.push2\n-org.example.game\n\n\n");
	CHECK(list.count == 3);
	CHECK(front_app_kind(&list, "org.example.push") == APP_ALWAYS && front_app_kind(&list, "org.example.push:persistent") == APP_ALWAYS);
	CHECK(front_app_kind(&list, "org.example.push2") == APP_INSTALLED && front_app_kind(&list, "org.example.pus") == APP_OF_THE_PHONE);
	CHECK(front_app_kind(&list, "com.android.systemui") == APP_OF_THE_PHONE);
	struct front_prog q[] = { { 1, 0, 60000, "org.example.game", 0, 0 }, { 2, 905, 60000, "org.example.push", 1, 0 },
				  { 3, 905, 60000, "org.example.other", 0, 0 } };
	(void)front_judge(&f, FRONT_GAME, "org.example.game", q, 3, 2000, t + 300 * S);
	CHECK(front_judge(&f, FRONT_GAME, "org.example.game", q, 3, 2000, t + 302 * S) == 1 && !q[1].end && q[2].end);
	(void)front_judge(&f, FRONT_START, "com.android.launcher3", q, 3, 100, t + 303 * S);
	CHECK(!q[1].end);
	/* and it goes last, but before what is in use */
	CHECK(front_order(200, 0) > front_order(905, 1) && front_order(700, 0) > front_order(200, 0));
	CHECK(front_order(905, 1) > front_order(500, 1) && front_order(500, 1) > front_order(100, 0) && front_order(100, 0) > front_order(0, 0));
	/* half a list, no list, and one that is too long */
	front_apps_read(&list, "junk\n+\n-x");
	CHECK(list.count == 1 && front_app_kind(&list, "x") == APP_INSTALLED);
	front_apps_read(&list, "");
	CHECK(!list.count && front_app_kind(&list, "x") == APP_OF_THE_PHONE);
	static char longest[96 * 80 * 2];
	for (int i = 0; i < 150; i++)
		snprintf(longest + strlen(longest), 80, "+org.example.%d.%0*d\n", i, i % 60 + 1, i);
	front_apps_read(&list, longest);
	CHECK(list.count == 96 && front_app_kind(&list, "org.example.0.0") == APP_ALWAYS);
	printf(bad ? "FAILED\n" : "ok\n");
	return bad;
}
