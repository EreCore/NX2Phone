/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone - after a run that did not end: what the next start can find out.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Horizon probably ends the process without giving us a chance to write. Then
 * everything that is known lies on the card already: the last lines of
 * master.log, the black box, and Horizon's own error report. The next start
 * puts them together and adds them to the old run's 99_crash_dump.log.
 */
#ifndef NX2P_POST_MORTEM_H
#define NX2P_POST_MORTEM_H

struct nx2p_post_mortem {
	int found;                   /* a run before this one did not end */
	int reported;                /* it wrote a crash report itself */
	char dir[300];               /* its folder */
	char last_step[256];         /* its last START without OK or FAIL, "" if none */
	char last_line[256];         /* its last line */
	int survived;                /* lines of class N of the marker series that are there, -1: no such series */
	int series;                  /* how many were written */
};
/* Does the work once and returns the findings. */
const struct nx2p_post_mortem *nx2p_post_mortem(void);

/* one more line for the old run's report; at the end: close it */
void nx2p_post_mortem_add(const char *text, void *arg);
void nx2p_post_mortem_close(void);

/* early/erpt.c: Horizon's error reports, read only.
 * into: folder for the new ones, NULL: only remember which there are.
 * Returns the number of new reports copied, or -1 (then a FAIL line says why). */
int nx2p_erpt_collect(const char *into, void (*line)(const char *text, void *arg), void *arg);
#endif
