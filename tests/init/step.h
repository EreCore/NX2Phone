/* SPDX-License-Identifier: GPL-2.0-or-later
 * One line per checked step for the start-up tests, and a list of gaps that
 * are known: a known gap is printed but does not fail the test, anything
 * else that goes wrong does. A gap that has been closed is named, so that it
 * leaves the list in tests/init/CMakeLists.txt.
 * Project maintainer: EreCore (Dean Schroeder) */
#ifndef NX2P_STEP_H
#define NX2P_STEP_H

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static struct { const char *known; int ok, gaps, bad; const char *seen[64]; int nseen; } sc;

static inline double now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

/* argv: --known=a,b,c names the gaps this runtime is known to have */
static inline void sc_init(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	for (int i = 1; i < argc; i++)
		if (!strncmp(argv[i], "--known=", 8))
			sc.known = argv[i] + 8;
}

static inline int sc_known(const char *gap)
{
	size_t n = gap ? strlen(gap) : 0;
	for (const char *p = sc.known; n && p && *p;) {
		size_t l = strcspn(p, ",");
		if (l == n && !strncmp(p, gap, n))
			return 1;
		p += l + (p[l] == ',');
	}
	return 0;
}

/* good: the step did what Linux does. gap: the name in the list, or NULL when
 * there is no excuse. */
__attribute__((format(printf, 3, 4)))
static inline int step(int good, const char *gap, const char *fmt, ...)
{
	int e = errno;
	char what[400];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(what, sizeof(what), fmt, ap);
	va_end(ap);
	if (good) {
		sc.ok++;
		printf("OK      %s\n", what);
	} else if (sc_known(gap)) {
		sc.gaps++;
		printf("GAP  [%s] %s (errno %d %s)\n", gap, what, e, strerror(e));
	} else {
		sc.bad++;
		printf("ERROR  %s%s%s%s (errno %d %s)\n", gap ? "[" : "", gap ? gap : "", gap ? "] " : "", what, e, strerror(e));
	}
	if (!good && gap && sc.nseen < 64) {
		int have = 0;
		for (int i = 0; i < sc.nseen; i++)
			have |= !strcmp(sc.seen[i], gap);
		if (!have)
			sc.seen[sc.nseen++] = gap;
	}
	return good;
}
/* a system call: 0 or more is good */
#define call(gap, expr) ({ errno = 0; long _r = (long)(expr); step(_r >= 0, gap, "%s = %ld", #expr, _r); _r; })

static inline int sc_end(void)
{
	for (const char *p = sc.known; p && *p;) {
		size_t l = strcspn(p, ",");
		int have = 0;
		for (int i = 0; i < sc.nseen; i++)
			have |= strlen(sc.seen[i]) == l && !strncmp(sc.seen[i], p, l);
		if (l && !have)
			printf("CLOSED [%.*s]: take it off the list in tests/init/CMakeLists.txt\n", (int)l, p);
		p += l + (p[l] == ',');
	}
	printf("%d steps right, %d known gaps, %d errors\n", sc.ok, sc.gaps, sc.bad);
	return sc.bad ? 1 : 0;
}

#endif
