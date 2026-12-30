/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone stage 0, second part: tests that may end the game.
 * Project maintainer: EreCore (Dean Schroeder) */
#ifndef NX2P_CRASH_TESTS_H
#define NX2P_CRASH_TESTS_H
#include <stdint.h>

/* how a test can end */
enum nx2p_fate {
	NX2P_OPEN = 0,          /* not tried yet */
	NX2P_STARTED,           /* began, nothing else known: the process ended there */
	NX2P_KILLED,            /* the next start found it like that */
	NX2P_DELIVERED,         /* the exception reached our handler and we went on */
	NX2P_RETURNED,          /* the call came back, result in the log */
	NX2P_REPORTED,          /* our own report was written and the program went on */
	NX2P_SKIPPED
};
const char *nx2p_fate_name(enum nx2p_fate f);

struct nx2p_crash_test {
	const char *id;         /* "null_read": in s0x.txt and as m1.null_read */
	const char *title;      /* German, ASCII, at most 44 characters */
	int important;          /* 1: decides something in the plan */
	int kills;              /* 1: will probably end the game, 0: should come back */
	enum nx2p_fate (*run)(void);
};
extern const struct nx2p_crash_test nx2p_crash_tests[];
extern const int nx2p_crash_test_count;
uint64_t nx2p_exception_count(void);
#endif
