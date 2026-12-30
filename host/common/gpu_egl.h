/* SPDX-License-Identifier: GPL-2.0-or-later
 * The host's EGL display, and what guests get of it.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_GPU_EGL_H
#define NX2_GPU_EGL_H

/* On the thread that also closes it (the driver's platform is that thread's),
 * and not before the CPU's window is closed: a process has one GPU session. */
int nx2h_egl_open(void);
void nx2h_egl_close(void);          /* destroys what guests left behind first */
void nx2h_egl_stop(void);           /* guests make nothing new from now on */
int nx2h_egl_is_open(void);
void *nx2h_egl_display(void);
void nx2h_egl_thread_fini(void);    /* a guest's thread ends */
void nx2h_egl_program_ended(int pid);   /* all its threads are gone */
int nx2h_egl_reap(void);            /* takes one thing away that an ended program left; 0: nothing to do */
/* What all programs together have in the graphics driver, to see whether it comes back when they end */
struct nx2h_egl_counts { unsigned programs, contexts, surfaces, syncs, textures, buffers, renderbuffers, framebuffers, samplers, shaders, fences; };
void nx2h_egl_counts(struct nx2h_egl_counts *c);
void *nx2h_egl_symbol(const char *name);   /* nx2gpu_egl_*, egl*, gl*; NULL: none */

#endif
