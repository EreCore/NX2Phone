/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone test programs on the PC: lines go to stdout, the environment
 * variable NX2P_KEYS gives the buttons one after the other ("A+", "XA+"). A number
 * waits until that many seconds after the start ("45++").
 * Project maintainer: EreCore (Dean Schroeder) */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "app.h"
#include "nx2p_log.h"

static int screen_on;
static const char *keys;
static time_t since;

int nx2p_app_open(void)
{
	keys = getenv("NX2P_KEYS");
	since = time(NULL);
	return nx2p_screen_open();
}
void nx2p_app_close(void) { nx2p_screen_close(); }
int nx2p_screen_open(void)
{
	screen_on = 1;
	nx2p_log_screen(nx2p_screen_print);
	return 0;
}
void nx2p_screen_close(void)
{
	nx2p_log_screen(NULL);
	screen_on = 0;
}
void nx2p_screen_print(const char *line)
{
	if (screen_on)
		printf("%.79s\n", line);
	fflush(stdout);
}
void nx2p_screen_clear(void) { nx2p_screen_print("----------------"); }
void *nx2p_pad(void) { return NULL; }
uint32_t nx2p_keys(void)
{
	if (keys && *keys >= '0' && *keys <= '9') {
		char *end;
		if ((unsigned long)(time(NULL) - since) < strtoul(keys, &end, 10))
			return 0;
		keys = end;
	}
	char c = keys && *keys ? *keys++ : '+';
	return c == 'A' ? NX2P_KEY_A : c == 'B' ? NX2P_KEY_B : c == 'X' ? NX2P_KEY_X : c == 'Y' ? NX2P_KEY_Y : c == '-' ? NX2P_KEY_MINUS : c == 'u' ? NX2P_KEY_UP : c == 'd' ? NX2P_KEY_DOWN : NX2P_KEY_PLUS;
}
int nx2p_app_exit_wanted(void) { return getenv("NX2P_EXIT") != NULL; }
