/* SPDX-License-Identifier: GPL-2.0-or-later
 * What the stages with a kernel have in common: the way in, the kernel with a
 * disk, and the way out, in the order that has proved itself on the console.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * stage.c has main(). A stage gives the structure nx2p_stage and is called in
 * this order: before, [kernel], prepare, run, results, [kernel stops], summary.
 */
#ifndef NX2P_STAGE_H
#define NX2P_STAGE_H

#include "runner.h"

struct stage {
	const char *title;
	int kernel_mib;
	const char *kernel_args;                /* added to its command line, or NULL */
	const char *const *writable;            /* folders of the disk that get memory over them, up to NULL */
	int data;                               /* 1: disk/data is the phone's /data, an ext4 that stays from run to run */
	void (*before)(struct nx2p_tally *t);   /* measurements without the kernel, or NULL */
	int (*prepare)(void);                   /* the disk is there; -1: no use going on, the reason is said */
	void (*run)(struct nx2p_tally *t);
	void (*results)(int cut_off);           /* into the log, also after being cut off */
	int (*summary)(void);                   /* the last lines on the screen; 0: all is as it should be */
	const char *state;                      /* the list of fates (s1/tests.h), beside the runs, or NULL */
	int fibers;                             /* 1: threads share a few of the console's (docs/architecture.md), 2: and it cannot do without */
	int retry_interrupted;                  /* retry the interrupted step on the next launch */
	int control;                            /* 1: controller, mouse and keyboard go to the phone system (control.h) */
	int memory;                             /* 1: programs are ended before memory runs out (memory.h) */
	int net;                                /* 1: the phone has a network (net.h) */
};
extern const struct stage nx2p_stage;

/* one line on the screen and in the log */
void stage_say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* an empty screen with name, stage and credit */
void stage_head(void);
/* Reads the list of fates and says where the run before ended, if it was cut
 * off. That step runs once more if the threads work in another way now. */
void stage_resume(void);
/* a call of the kernel, with a line in the log; 0 or its error */
long stage_step(const char *what, long r);
#define STEP(call) stage_step(#call, (long)(call))

/* "<folder of this program>/disk/<name>" */
void stage_disk_path(char *out, unsigned size, const char *name);

/* where guests write to (their 1 and 2): read end of a pipe of the kernel, does not block */
extern int stage_out;
/* the folder above that of this run */
extern char stage_root[256];

/* The GPU and the buffers behind /dev/nx2gfx. In between the screen belongs to
 * them and not to the text. */
struct nx2_buffers_config;
int stage_gpu_start(const struct nx2_buffers_config *cfg);
void stage_gpu_stop(void);
extern int stage_gpu_on;                    /* in between */
#endif
