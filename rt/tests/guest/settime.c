/* SPDX-License-Identifier: GPL-2.0-or-later
 * A program sets the clock. The kernel took it and the runtime, which answers
 * clock_gettime, went on with the console's clock: Android had the time from
 * the internet and still lived in January, where no certificate was valid.
 * Same results on Linux (as root).
 * Project maintainer: EreCore (Dean Schroeder) */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
static int bad;
#define T(ok, ...) do { int o_ = !!(ok); bad += !o_; printf("%s ", o_ ? "ok  " : "FAIL"); printf(__VA_ARGS__); printf("\n"); } while (0)
#define DAY 86400L

static long real(void) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); return t.tv_sec; }
static long mono(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec; }
static int near(long is, long want) { return is >= want && is <= want + 5; }

/* what the kernel itself takes for the time */
static long file_time(void)
{
	struct stat st = { 0 };
	int fd = open("settime.tmp", O_CREAT | O_TRUNC | O_WRONLY, 0600);
	if (fd < 0 || write(fd, "x", 1) != 1 || fstat(fd, &st))
		return -1;
	close(fd);
	unlink("settime.tmp");
	return st.st_mtime;
}

int main(void)
{
	if (access(".", W_OK) && chdir("/tmp"))   /* stage 1 starts it in a root that is read-only */
		return 3;
	const long before = real(), m = mono();
	struct timespec to = { before + 300 * DAY, 0 };
	struct timeval tv;
	T(syscall(SYS_clock_settime, CLOCK_REALTIME, &to) == 0, "clock_settime, 300 days on");
	T(near(real(), to.tv_sec), "clock_gettime tells it");
	gettimeofday(&tv, NULL);
	T(near(tv.tv_sec, to.tv_sec), "gettimeofday tells it");
	T(near(file_time(), to.tv_sec), "a new file has it");
	T(near(mono(), m), "CLOCK_MONOTONIC goes on as before");
	tv.tv_sec = before;
	tv.tv_usec = 0;
	T(syscall(SYS_settimeofday, &tv, NULL) == 0, "settimeofday, and back");
	T(near(real(), before) && near(file_time(), before), "both tell it");
	to.tv_nsec = 2000000000L;
	T(syscall(SYS_clock_settime, CLOCK_REALTIME, &to) == -1 && near(real(), before), "nonsense changes nothing");
	printf("%s\n", bad ? "FAILED" : "all good");
	return bad ? 1 : 0;
}
