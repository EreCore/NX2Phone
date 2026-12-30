/* SPDX-License-Identifier: GPL-2.0-or-later
 * The start animation of the phone system, played by this program: with a
 * thread of its own that waits for nobody, while the phone starts behind a
 * curtain (gfx/buffers.h). It once was a program of the phone's. That one
 * fought with the start for the cores, 41 to 55 pictures a second, and the
 * phone loaded its start page only when the animation was over, six seconds
 * after it was ready to.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_ANIMATION_H
#define NX2P_ANIMATION_H

/* Closes the curtain and reads disk/start.ani. -1: there is none, and the
 * phone's pictures are shown as they come. All of these on one thread. */
int animation_open(void);
/* A line of the phone's log: some of them say how far the start is. */
void animation_line(const char *line);
/* 1: it is on the screen, nobody else has to draw */
int animation_plays(void);
/* Now and then. If the phone has drawn for long and nothing has come of its
 * start page, it ends the animation: then the phone's pictures say why. */
void animation_poll(void);
void animation_close(void);     /* whatever it is doing; waits until it is gone */
#endif
