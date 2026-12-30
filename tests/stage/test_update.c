/* SPDX-License-Identifier: GPL-2.0-or-later
 * Puts the update in <folder>/update in place, as the start of the Dev edition does (stage/update.c).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <stdarg.h>
#include <stdio.h>

#include "../../stage/update.h"

static void say(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	putchar('\n');
	fflush(stdout);
}

int main(int argc, char **argv) { return argc == 2 && !nx2p_update(argv[1], say) ? 0 : 1; }
