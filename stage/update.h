/* SPDX-License-Identifier: GPL-2.0-or-later
 * A new version of the phone's system that came over the connection to the PC, put in place before the disks are
 * opened. Only in the Dev edition, and it does the same for the Release beside it.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * The PC knows what is on the card and sends what is different (tools/release/update.py):
 *   root-00.pak ...   the pieces of the system disk that have changed (kernel/pack.h), the one with its name last
 *   super             the superblocks of the disk it is made for and of the one it makes
 *   start.pak.rez ... how the packs beside the disk are put together out of the old ones and what is here, and "rest"
 *   <edition>.manifest, start.ani
 *   ready             comes last, "NX2UPDATE1 <bytes of the disk> <packs>"
 * Whatever is interrupted is done again from its beginning at the next start: the disk has its old name until all of
 * the rest is written, and nothing is taken away before everything is in place.
 */
#ifndef NX2P_STAGE_UPDATE_H
#define NX2P_STAGE_UPDATE_H

/* app: the folder of this edition, "sdmc:/switch/NX2Phone-Dev", with the update in "update". say: a line for the user.
 * 0: there is none, or it is in place. -1: it is not finished, nothing may start from the disk. */
int nx2p_update(const char *app, void (*say)(const char *fmt, ...));

#endif
