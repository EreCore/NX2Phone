/* SPDX-License-Identifier: GPL-2.0-or-later
 * A large write to a file that is no file arrives in one piece, also from a
 * program with several threads. The kernel says how much it was given: a
 * policy for SELinux that is no policy is refused as a whole.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <unistd.h>

static void *idle(void *a)
{
	pause();
	return a;
}

int main(void)
{
	pthread_t t;
	const size_t n = 700000;
	char *b = calloc(1, n);
	pthread_create(&t, NULL, idle, NULL);
	/* /proc/self/comm takes a write of any length and keeps the beginning: all of it counts */
	int fd = open("/proc/self/comm", O_WRONLY);
	memset(b, 'a', n);
	ssize_t r = write(fd, b, n);
	printf("comm: %zd of %zu\n", r, n);
	int bad = r != (ssize_t)n;
	/* an ordinary file may be written in parts, the result is the same */
	fd = open("/tmp/whole", O_RDWR | O_CREAT | O_TRUNC, 0600);
	r = write(fd, b, n);
	printf("file: %zd of %zu, length %ld\n", r, n, (long)lseek(fd, 0, SEEK_END));
	bad += r != (ssize_t)n || lseek(fd, 0, SEEK_END) != (off_t)n;
	/* the policy file itself: one refusal, not a second try with the rest */
	mount("selinuxfs", "/sys/fs/selinux", "selinuxfs", 0, NULL);
	fd = open("/sys/fs/selinux/load", O_WRONLY);
	errno = 0;
	r = fd < 0 ? -1 : write(fd, b, n);
	printf("load: %zd (%s)\n", r, strerror(errno));
	bad += fd >= 0 && (r >= 0 || errno != EINVAL);
	return bad ? 1 : 0;
}
