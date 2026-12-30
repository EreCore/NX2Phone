/* SPDX-License-Identifier: GPL-2.0-or-later
 * Programs of the phone system that draw, for the stages from 3 on.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_PICTURE_H
#define NX2P_PICTURE_H

struct nx2_buffers_config;
/* for stage_gpu_start(): the pictures are counted here */
void picture_config(struct nx2_buffers_config *cfg);
/* Runs a program that starts the others, until it ends, the plus key is
 * pressed or the time is up (it has seconds and gets 20 more). Lines of its
 * output: "LOG <priority> <tag>: <text>" and "START <text>", see
 * guest/start/nx2start.cpp. 0: it ended well and nothing is left of it. */
int picture_run(char *const argv[], unsigned seconds);
extern volatile unsigned picture_shown;     /* pictures so far */
extern int picture_died;                    /* services that crashed in the latest run */
extern int picture_rc;                      /* status of the program, -1 none */
/* The pictures of the last five seconds: how many per second (times 10), the gap
 * that one in twenty exceeds, and the longest, in us. 0: there were none. */
void picture_pace(unsigned *fps10, unsigned *p95, unsigned *longest);
/* 1: the user wants to leave */
int picture_wait_or_key(unsigned ms);
void picture_results(const char *stage);    /* "s3": s3.pictures and so on */
void picture_say(int good);                 /* the last lines on the screen */
#endif
