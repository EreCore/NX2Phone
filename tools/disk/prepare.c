/* SPDX-License-Identifier: GPL-2.0-or-later
 * Does once, when the phone's disk is made, what the loader would otherwise do
 * to the code of a program every time it starts (rt/elf/image.c,
 * nx2_image_prepare). For disk.py; runs in QEMU, it is the loader's own code.
 * Project maintainer: EreCore (Dean Schroeder)
 *   nx2prepare < list     lines: <source> TAB <target> TAB <its place on the disk>
 * Writes the targets, and a line "<result> <places> <target>" for each of them:
 * 1 done, 0 nothing to do, -1 not as known. Those have no target.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "elf/image.h"

int main(void)
{
	static char line[8192];
	while (fgets(line, sizeof(line), stdin)) {
		char *to = strchr(line, '\t'), *path = to ? strchr(to + 1, '\t') : NULL;
		if (!path)
			return 2;
		*to++ = 0;
		*path++ = 0;
		path[strcspn(path, "\n")] = 0;
		FILE *f = fopen(line, "rb");
		long size = -1;
		if (f && !fseek(f, 0, SEEK_END))
			size = ftell(f);
		unsigned char *b = size > 0 ? malloc((size_t)size) : NULL;
		if (!b || fseek(f, 0, SEEK_SET) || fread(b, (size_t)size, 1, f) != 1) {
			fprintf(stderr, "%s: cannot be read\n", line);
			return 1;
		}
		fclose(f);
		int places = 0, rc = nx2_image_prepare(b, (uint64_t)size, path, &places);
		if (rc > 0) {
			f = fopen(to, "wb");
			if (!f || fwrite(b, (size_t)size, 1, f) != 1 || fclose(f)) {
				fprintf(stderr, "%s: cannot be written\n", to);
				return 1;
			}
		}
		printf("%d %d %s\n", rc, places, to);
		free(b);
	}
	return ferror(stdin) ? 1 : 0;
}
