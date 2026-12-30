/* SPDX-License-Identifier: GPL-2.0-or-later
 * Starts the process of an app afresh: says at once to Zygote who it is, then
 * becomes the program behind it.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 *   nx2wrap /system/bin/app_process64 ... com.android.internal.os.WrapperInit <descriptor> <SDK> <class> ...
 *
 * Without an MMU a fork of Zygote would take turns with it in one memory, so
 * every process goes through Android's own way for "wrapped" ones (tools/
 * tools/disk/dexpatch.py). There Zygote waits until WrapperInit has sent the
 * number of its process, which takes the whole start of a runtime: nobody else
 * can start meanwhile, and after 20 s Zygote takes the process for one that
 * ends if it is not ready within ten. The number is known here already.
 *
 * On the disk it is /system/bin/app_process32: the framework knows this name,
 * and there are no 32-bit programs here.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	static char none[] = "0";   /* for WrapperInit: nobody waits for the number */
	if (argc < 2) {
		fprintf(stderr, "nx2wrap <program> [arguments]\n");
		return 2;
	}
	for (int i = 2; i + 1 < argc; i++) {
		if (strcmp(argv[i], "com.android.internal.os.WrapperInit"))
			continue;
		const int fd = atoi(argv[i + 1]);
		const uint32_t pid = __builtin_bswap32((uint32_t)getpid());   /* DataInputStream.readInt() */
		if (fd > 0) {
			if (write(fd, &pid, sizeof(pid)) == (ssize_t)sizeof(pid)) {
				close(fd);
				argv[i + 1] = none;
			} else {
				syslog(LOG_WARNING, "nx2wrap: the number does not get to Zygote (%s), WrapperInit tries again", strerror(errno));
			}
		}
		break;
	}
	execv(argv[1], argv + 1);
	syslog(LOG_ERR, "nx2wrap: %s: %s", argv[1], strerror(errno));
	return 127;
}
