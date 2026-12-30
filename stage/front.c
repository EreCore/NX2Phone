/* SPDX-License-Identifier: GPL-2.0-or-later
 * What ends while an app is in front (front.h).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "front.h"

#include <stddef.h>
#include <string.h>

#define MS 1000000ULL
enum {
	KEPT = 900, HELD = 600,         /* values: only kept in case; the app before this one, the start page, old services */
	YOUNG_MS = 5000,                /* Android calls a program unimportant until it knows better */
	APP_MS = 1500, GAME_MS = 300,   /* somebody who only passes by ends nothing; a game takes a GiB in its first seconds */
	BEFORE_MS = 12000,              /* so long the app before it waits for a quick way back, */
	PLENTY_MIB = 1500,              /* and longer when so much is free */
	SCARCE_MIB = 900, SCARCE_MS = 1500, SETTLED_MS = 6000,
	AGAIN_MS = 15000,               /* the start page takes 350 MiB: with it there is still more than is scarce */
	COMING_MS = 8000, COMING_MIB = 480,   /* the start page comes, and so much has to be free before it takes any of it, */
	BEGIN_MS = 500, LEFT_MIB = 150,       /* and so much while it does */
};

static int is(const char *name, const char *what) { return !strcmp(name, what); }

/* The app itself and its other programs, "org.example" and "org.example:page" */
static int belongs(const char *name, const char *app)
{
	const size_t l = strlen(app);
	return l && !strncmp(name, app, l) && (!name[l] || name[l] == ':');
}

/* The system asks something for the app that is in front, and that one is still there behind the question. Taken for an
 * app of its own, the game under it had been left, and ended (run 0058). */
static int is_question(const char *app)
{
	static const char *const asks[] = { "com.android.permissioncontroller", "com.android.packageinstaller", "com.android.intentresolver",
		"com.android.systemui", "android" };
	for (size_t i = 0; i < sizeof(asks) / sizeof(asks[0]); i++)
		if (is(app, asks[i]))
			return 1;
	return 0;
}

void front_apps_read(struct front_apps *a, const char *text)
{
	const int most = (int)(sizeof(a->app) / sizeof(a->app[0]));
	a->count = 0;
	while (*text && a->count < most) {
		const size_t l = strcspn(text, "\n");
		if (l > 1 && l <= sizeof(a->app[0].name) && (*text == '+' || *text == '-')) {
			memcpy(a->app[a->count].name, text + 1, l - 1);
			a->app[a->count].name[l - 1] = 0;
			a->app[a->count++].always = *text == '+';
		}
		text += l + (text[l] == '\n');
	}
}

int front_app_kind(const struct front_apps *a, const char *name)
{
	for (int i = 0; i < a->count; i++)
		if (belongs(name, a->app[i].name))
			return a->app[i].always ? APP_ALWAYS : APP_INSTALLED;
	return APP_OF_THE_PHONE;
}

static int was_ended(const struct front *f, const char *name)
{
	for (int i = 0; i < f->gone; i++)
		if (!strncmp(f->names[i], name, sizeof(f->names[i]) - 1))
			return 1;
	return 0;
}

const char *front_left(const struct front *f, const char *name)
{
	for (size_t i = 0; i < sizeof(f->left) / sizeof(f->left[0]); i++)
		if (belongs(name, f->left[i]))
			return belongs(name, f->app) ? NULL : f->left[i];
	return NULL;
}

static void keep_name(char *to, size_t size, const char *name)
{
	size_t l = strlen(name);
	l = l < size - 1 ? l : size - 1;
	memcpy(to, name, l);
	to[l] = 0;
}

static void leave(struct front *f)
{
	const int most = (int)(sizeof(f->left) / sizeof(f->left[0]));
	int at = 0;
	while (at < most - 1 && strcmp(f->left[at], f->app))
		at++;
	memmove(f->left + 1, f->left, (size_t)at * sizeof(f->left[0]));
	memcpy(f->left[0], f->app, sizeof(f->left[0]));
}

/* The start page is on its way, and what is needed for it goes: first whoever is only kept in case, then a program beside
 * the app that was left, which leaves more than a page of the browser needs, and the app itself last. It should still be
 * there for the way back. Nobody whom the system holds: the program with the questions was there again half a second
 * later, and without the memory for it (run 0063). */
static int make_way(struct front *f, struct front_prog *p, int n, unsigned free_mib, uint64_t here)
{
	struct front_prog *who = NULL;
	int most = 0;
	if (here >= COMING_MS || free_mib >= (here < BEGIN_MS && !f->gone ? COMING_MIB : LEFT_MIB))
		return 0;
	for (int i = 0; i < n; i++) {
		if (is(p[i].name, "com.android.launcher3") && p[i].age_ms >= COMING_MS)
			return 0;               /* it was there all the time */
		const int left = front_left(f, p[i].name) != NULL;
		const int rank = p[i].value < 0 || p[i].always || is(p[i].name, "com.android.launcher3") ? 0 :
				 p[i].value >= HELD && !left ? 3 : !left ? 0 : strchr(p[i].name, ':') ? 2 : 1;
		if (rank > most) {
			most = rank;
			who = &p[i];
		}
	}
	if (!who)
		return 0;
	who->end = 1;
	f->gone++;                              /* that first has to come back */
	return 1;
}

int front_judge(struct front *f, int what, const char *app, struct front_prog *p, int n, unsigned free_mib, uint64_t now)
{
	if (what >= FRONT_APP && f->what >= FRONT_APP && is_question(app)) {
		what = f->what;
		app = f->app;
	}
	const int game = what == FRONT_GAME;
	int going = 0;
	for (int i = 0; i < n; i++)
		p[i].end = 0;
	if (what != f->what || (app != f->app && strncmp(app, f->app, sizeof(f->app) - 1))) {
		const int start_was_gone = f->no_start && what >= FRONT_APP;
		if (f->what >= FRONT_APP)
			leave(f);
		memset(f, 0, offsetof(struct front, left));
		f->what = what;
		f->since = now;
		f->no_start = start_was_gone;
		keep_name(f->app, sizeof(f->app), app);
	}
	const uint64_t here = (now - f->since) / MS;
	if (what < FRONT_APP)
		return what == FRONT_START ? make_way(f, p, n, free_mib, here) : 0;
	if (here < (game ? GAME_MS : APP_MS))
		return 0;

	for (int i = 0; i < n; i++) {
		struct front_prog *q = &p[i];
		if (q->value < HELD || q->always || belongs(q->name, f->app) || strstr(q->name, ":sandboxed_process"))
			continue;
		if (is(q->name, "com.android.launcher3")) {
			q->end = f->no_start;           /* below 600 somebody still holds it, and it would be back at once */
		} else if (q->age_ms < YOUNG_MS || was_ended(f, q->name)) {
			continue;
		} else if (is(q->name, "com.android.inputmethod.latin")) {
			q->end = game;                  /* it takes more than three seconds until it is there again */
		} else {
			q->end = q->value >= KEPT || game || (here >= BEFORE_MS && free_mib < PLENTY_MIB);
		}
		if (!q->end)
			continue;
		going++;
		if (f->gone < (int)(sizeof(f->names) / sizeof(f->names[0])))
			keep_name(f->names[f->gone++], sizeof(f->names[0]), q->name);
	}

	/* What goes now comes back first. After that it shows whether the start page has to go as well. */
	f->scarce = free_mib < SCARCE_MIB && !going ? (f->scarce ? f->scarce : now) : 0;
	f->plenty = free_mib >= PLENTY_MIB && !game ? (f->plenty ? f->plenty : now) : 0;
	if (f->scarce && here >= SETTLED_MS && now - f->scarce >= SCARCE_MS * MS)
		f->no_start = 1;
	else if (f->plenty && now - f->plenty >= AGAIN_MS * MS)
		f->no_start = 0;
	return going;
}

int front_order(int value, int always)
{
	enum { NOTICED = 200, BEFORE = 1000 };      /* Android's values end at 999 */
	return value >= NOTICED && !always ? value + BEFORE : value;
}
