/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone stage 1: the list of guest tests, their fate, and running one.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_S1_TESTS_H
#define NX2P_S1_TESTS_H

enum s1_fate { S1_OPEN = 0, S1_STARTED, S1_OK, S1_FAIL, S1_TIMEOUT, S1_CRASH, S1_FATES };
const char *s1_fate_name(enum s1_fate f);

struct s1_test {
	char name[40], path[80], args[96];
	int status, seconds, gfx;        /* the exit status that is right; the limit; needs the buffers of the GPU */
	enum s1_fate fate;
	unsigned run, ms;                /* when it ran last */
	int got;                         /* the status it ended with */
};
extern struct s1_test s1_tests[];
extern int s1_count;
/* what a stage may change before it begins: the list of fates and the programs' environment */
extern const char *s1_state_file;
extern char *const *s1_env;
/* 1: this run of a test is watched closely. Kept as its time while it runs, so
 * the next start knows how it was when the game ended. */
extern int s1_watched;

/* /etc/nx2phone/tests.txt of the mounted disk; 0 or a negative errno */
int s1_load(const char *guest_path);
/* What earlier runs found (s1.txt beside the runs): a test that was started
 * and never ended has crashed. Returns its index or -1. */
int s1_state_load(const char *root);
int s1_state_save(const char *root);
/* fd: where the guests write to (a pipe of the kernel). 0: go on, -1: guests
 * are left that nothing ends, or the game is being closed. */
int s1_run(struct s1_test *t, int fd, const char *root);
#endif
