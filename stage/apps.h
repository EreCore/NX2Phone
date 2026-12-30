/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone - Project maintainer: EreCore (Dean Schroeder)
 * The user's own apps: what lies in the folder "apps" on the card is installed. */
#ifndef NX2P_STAGE_APPS_H
#define NX2P_STAGE_APPS_H
void apps_start(void);   /* /data is mounted, the phone does not run yet */
void apps_poll(void);    /* on the main thread, while the phone runs */
void apps_stop(void);    /* before the phone's programs are waited for */
#endif
