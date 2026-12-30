/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone test programs: screen, buttons and the system's messages.
 * Project maintainer: EreCore (Dean Schroeder)
 * Implemented for the console (app_horizon.c) and for the simulator (app_sim.c). */
#ifndef NX2P_APP_H
#define NX2P_APP_H
#include <stdint.h>

enum { NX2P_KEY_A = 1, NX2P_KEY_B = 2, NX2P_KEY_X = 4, NX2P_KEY_Y = 8, NX2P_KEY_PLUS = 16, NX2P_KEY_MINUS = 32,
       NX2P_KEY_UP = 64, NX2P_KEY_DOWN = 128 };

int nx2p_app_open(void);              /* messages, exit lock, buttons, screen */
void nx2p_app_close(void);
/* The text screen. It must be closed while a probe uses the GPU. */
int nx2p_screen_open(void);
void nx2p_screen_close(void);
void nx2p_screen_print(const char *line);   /* plain ASCII; also the log's screen function */
void nx2p_screen_clear(void);
uint32_t nx2p_keys(void);             /* newly pressed since the last call */
void *nx2p_pad(void);                 /* the console's PadState behind them; NULL in the simulator */
/* the user closes the game from the HOME menu: finish within a few seconds */
int nx2p_app_exit_wanted(void);
#endif
