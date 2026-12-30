/* SPDX-License-Identifier: GPL-2.0-or-later
 * What nobody else may read is taken out of a line before it goes into the log.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Apps write to Android's log what they like. One of them put its whole sign-in there, with the key to the user's account and
 * his address (run 0076), and all of it went to the card. Whoever sends us the log of a crash must not send that along.
 */
#ifndef NX2P_STAGE_SECRET_H
#define NX2P_STAGE_SECRET_H

/* Keys, passwords and mail addresses in this line, replaced in place. Has to see the whole line, not a piece of it. */
void secret_hide(char *line);

#endif
