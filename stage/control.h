/* SPDX-License-Identifier: GPL-2.0-or-later
 * What the user does, for the phone system (gfx/input_phone.h).
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * The left stick moves a pointer, A clicks, L is "back", R "home", the right
 * stick scrolls; a USB mouse and a keyboard work as well. Minus with Y changes
 * to a controller for games and back. Plus, held for three seconds, ends the
 * stage. All of it on the main thread.
 */
#ifndef NX2P_CONTROL_H
#define NX2P_CONTROL_H
#include <stddef.h>
#include <stdint.h>

/* Plus held for three seconds ends the phone, whatever Android does meanwhile:
 * long enough that nobody does it by accident. Together with Minus it is
 * Android's power button. Called for every look at the controller; 1: the user
 * wants out. */
#define CONTROL_HOLD_NS 3000000000ULL
struct control_plus { uint64_t pressed; int down; };
static inline int control_leaves(struct control_plus *s, uint64_t now, int plus, int minus)
{
	const int was = s->down;
	s->down = plus && !minus;
	if (!s->down)
		return 0;
	if (!was)
		s->pressed = now;
	return now - s->pressed >= CONTROL_HOLD_NS;
}

/* Which way up the console is held, from what its sensor says of gravity (in g; x to the right, y to the
 * upper edge): 0 across, 1 left side down, 2 upside down, 3 right side down, as Android counts, -1 not known yet.
 * Flat on the table or in between, it stays as it was; a new side counts once it has lasted. */
#define CONTROL_SIDE_NS 96000000ULL
struct control_side { int side, next; uint64_t since; };
static inline int control_side(struct control_side *s, uint64_t now, float x, float y, float z)
{
	const float ax = x < 0 ? -x : x, ay = y < 0 ? -y : y, all = x * x + y * y + z * z;
	int to = -1;
	if (all > 0.5f && all < 1.7f && ax + ay > 0.5f)   /* neither shaken nor flat */
		to = ax > 1.6f * ay ? (x < 0 ? 1 : 3) : ay > 1.6f * ax ? (y < 0 ? 0 : 2) : -1;
	if (to != s->next) {
		s->next = to;
		s->since = now;
	}
	if (to >= 0 && now - s->since >= CONTROL_SIDE_NS)
		s->side = to;
	return s->side;
}

void control_line(const char *line);   /* what the phone says: when it can be told something */
/* a game is in front (ConsoleService); weak, as not every stage has a control */
int control_game(void) __attribute__((weak));
uint64_t control_home(void) __attribute__((weak));   /* when the start page came, 0: not yet */
int control_apps(char *text, size_t size) __attribute__((weak));   /* for front_apps_read, 0: not told yet */
int control_front(char *app, size_t size) __attribute__((weak));   /* FRONT_* (front.h) and the app that is in front */
void control_start_page(int wanted) __attribute__((weak));   /* 0: nobody is to hold it */
void control_stop_app(const char *app) __attribute__((weak));   /* with its services, or Android starts it again */
void control_network(int there);     /* 0: the console finds none, Android tells its user what to do */
int control_open(void);           /* makes the phone's devices; 0, else there is no control and the log says why */
int control_poll(uint64_t now);   /* passes on what has happened; 1: the user wants to end */
void control_close(void);
#ifdef NX2P_DEV
/* What the PC wants done with the phone's devices (remote.h). The main thread
 * does it, one after the other; waits for it. v: up to five numbers. 0, -1: the
 * phone does not take it, -2: the main thread does not come round. */
enum { CONTROL_TOUCH = 1, CONTROL_KEY, CONTROL_PAD, CONTROL_SIDE, CONTROL_INPUT, CONTROL_QUIT };
int control_remote(int what, const int v[5]);
#endif
/* The user left with Plus: nobody has to press it again at the end. Weak, as
 * the stages without a picture have no control. */
int control_left(void) __attribute__((weak));
#endif
