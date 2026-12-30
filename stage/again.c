/* SPDX-License-Identifier: GPL-2.0-or-later
 * Programs that are back at once whenever they are ended (again.h).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "again.h"

#include <string.h>

enum { SLOTS = sizeof(((struct again *)0)->one) / sizeof(((struct again *)0)->one[0]) };
#define AT_ONCE 5000000000ULL

static int slot_of(const struct again *a, const char *name)
{
	for (int i = 0; i < SLOTS; i++)
		if (a->one[i].ended && !strncmp(a->one[i].name, name, sizeof(a->one[i].name) - 1))
			return i;
	return -1;
}

static int came_back(const struct again *a, int i, uint64_t since)
{
	return since >= a->one[i].ended && since - a->one[i].ended < AT_ONCE;
}

void again_ended(struct again *a, const char *name, uint64_t since, uint64_t now)
{
	int i = slot_of(a, name);
	if (i >= 0) {
		a->one[i].back = came_back(a, i, since) ? a->one[i].back + 1 : 0;
	} else {
		i = 0;                          /* a free place, or the one that has not been asked for the longest */
		for (int k = 1; k < SLOTS; k++)
			if (a->one[k].ended < a->one[i].ended)
				i = k;
		size_t l = strlen(name);
		l = l < sizeof(a->one[i].name) - 1 ? l : sizeof(a->one[i].name) - 1;
		memcpy(a->one[i].name, name, l);
		a->one[i].name[l] = 0;
		a->one[i].back = 0;
	}
	a->one[i].ended = now;
}

int again_held(const struct again *a, const char *name, uint64_t since)
{
	const int i = slot_of(a, name);
	return i >= 0 && a->one[i].back >= 1 && came_back(a, i, since);
}
