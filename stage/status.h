/* SPDX-License-Identifier: GPL-2.0-or-later
 * What is going on, as a picture, until the phone system shows one of its own.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * The GPU has the screen while a stage runs, so the text screen is closed. The
 * lines of the guests' log appear here instead of a black screen. All of it on
 * the main thread.
 */
#ifndef NX2P_STATUS_H
#define NX2P_STATUS_H
#include <stdint.h>

int status_open(const char *title);
void status_line(const char *line);
/* draws it if there is something new; some 5 ms, so not all the time */
void status_show(void);
void status_close(void);
#endif
