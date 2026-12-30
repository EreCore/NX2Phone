/* SPDX-License-Identifier: GPL-2.0-or-later
 * What the developer's PC can do with the running phone (bridge/bridge.h):
 * look at it, touch it, run commands in it, start it again. Only in the dev
 * version; for the release every call here is nothing.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 *   SH <seconds> <command>        in the phone as root; its output, then "[status n]"
 *   SHOT [divisor]                "RGBA <w> <h>\n" and the picture on the screen
 *   TOUCH <x0> <y0> <x1> <y1> <ms>  a finger from there to there, in a picture of 1280x720
 *   KEY <linux code>              PAD <bits> <ms> (HidNpadButton)
 *   SIDE <0..3|-1>                as if the console were held that way; -1: as it is
 *   INPUT <0..2>                  controller, touch, both
 *   MEM                           who has the memory
 *   PROCS                         "<pid> <name>" of every program, as the runtime counts them
 *   MAPS <pid>                    what one of them has mapped
 *   TOP [ms]                      who has the cores
 *   DUMP                          every thread of the phone goes to the log
 *   QUIT, RESTART                 ends in order; RESTART: and starts the program again
 */
#ifndef NX2P_REMOTE_H
#define NX2P_REMOTE_H
#ifdef NX2P_DEV
void remote_start(const char *self);    /* self: the file of the program (argv[0]) */
void remote_phone(int up);              /* the kernel runs with /data, or is about to stop */
void remote_stop(void);
const char *remote_again(void);         /* the program to start after this one, or NULL */
#else
static inline void remote_start(const char *self) { (void)self; }
static inline void remote_phone(int up) { (void)up; }
static inline void remote_stop(void) {}
static inline const char *remote_again(void) { return (const char *)0; }
#endif
#endif
