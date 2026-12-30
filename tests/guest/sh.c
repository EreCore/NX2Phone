/* SPDX-License-Identifier: GPL-2.0-or-later
 * A very small sh for the test disk: "sh -c '<commands>'", commands divided
 * by ';', with sleep, exit, true, false, echo and programs by path. The tests
 * taken over from NX2PC call it; the real one comes with the phone system.
 * Project maintainer: EreCore (Dean Schroeder) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	int last = 0;
	if (argc < 3 || strcmp(argv[1], "-c")) {
		fprintf(stderr, "sh: only -c\n");
		return 2;
	}
	for (char *save, *c = strtok_r(argv[2], ";", &save); c; c = strtok_r(NULL, ";", &save)) {
		char *a[32], *s2;
		int n = 0;
		for (char *w = strtok_r(c, " \t\n", &s2); w && n < 31; w = strtok_r(NULL, " \t\n", &s2))
			a[n++] = w;
		a[n] = NULL;
		if (!n)
			continue;
		if (!strcmp(a[0], "exit"))
			return n > 1 ? atoi(a[1]) : last;
		if (!strcmp(a[0], "sleep")) {
			double d = n > 1 ? atof(a[1]) : 0;
			struct timespec t = { (time_t)d, (long)((d - (double)(time_t)d) * 1e9) };
			last = nanosleep(&t, NULL) != 0;
		} else if (!strcmp(a[0], "true") || !strcmp(a[0], "false")) {
			last = a[0][0] == 'f';
		} else if (!strcmp(a[0], "echo")) {
			for (int i = 1; i < n; i++)
				printf("%s%s", i > 1 ? " " : "", a[i]);
			putchar('\n');
			last = fflush(stdout) != 0;
		} else {
			int st = 0;
			pid_t p = vfork();
			if (!p) {
				execv(a[0], a);
				_exit(127);
			}
			last = p < 0 || waitpid(p, &st, 0) != p ? 126 : WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
		}
	}
	return last;
}
