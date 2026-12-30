/* SPDX-License-Identifier: GPL-2.0-or-later
 * What an address range of a process is called: the file it was mapped from
 * and the place in it, or the name the program gave its memory
 * (prctl PR_SET_VMA). /proc/<pid>/maps and smaps show it; the phone system's
 * stack unwinder finds the code of a program only that way.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Kept beside the areas (struct vma in mm.c), because names and areas do not
 * have the same borders. The caller holds the lock of the memory.
 */
#ifndef NX2P_LABELS_H
#define NX2P_LABELS_H
#include <stdint.h>

struct nx2_label {
	int refs;
	int file;                /* else a name for anonymous memory */
	uint64_t dev, ino;
	char text[];
};

struct nx2_span { uint64_t start, end, off; struct nx2_label *l; };
struct nx2_labels { struct nx2_span *v; int n, cap; };   /* by address, never overlapping */

/* [lo, hi) has no name any more */
void nx2_labels_cut(struct nx2_labels *t, uint64_t lo, uint64_t hi);
/* [lo, hi) comes from this file, from off on. path may be anything printable. */
void nx2_labels_file(struct nx2_labels *t, uint64_t lo, uint64_t hi, uint64_t off, uint64_t dev, uint64_t ino, const char *path);
void nx2_labels_clear(struct nx2_labels *t);
#endif
