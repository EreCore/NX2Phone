/* SPDX-License-Identifier: GPL-2.0-or-later
 * A collector stops a thread, then restarts it by a second signal inside
 * sigsuspend. A later epoll_wait must not re-block the stop signal.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <sys/epoll.h>
#include <unistd.h>

static volatile sig_atomic_t stopped, resumed, wrong;
static void handle(int sig)
{
	if (sig == SIGUSR2) {
		resumed++;
		return;
	}
	sigset_t mask, after;
	stopped++;
	sigfillset(&mask);
	sigdelset(&mask, SIGUSR2);
	sigdelset(&mask, SIGTERM);
	if (kill(getpid(), SIGUSR2) || sigsuspend(&mask) != -1 || errno != EINTR)
		wrong = 1;
	if (sigprocmask(SIG_SETMASK, NULL, &after) || !sigismember(&after, SIGUSR2))
		wrong = 2;
}

int main(void)
{
	struct sigaction act = { .sa_handler = handle };
	sigfillset(&act.sa_mask);
	sigset_t mask;
	sigemptyset(&mask);
	int fd = epoll_create1(0);
	if (fd < 0 || sigprocmask(SIG_SETMASK, &mask, NULL) ||
	    sigaction(SIGUSR1, &act, NULL) || sigaction(SIGUSR2, &act, NULL))
		return 1;
	for (int i = 1; i <= 20; ++i) {
		struct epoll_event event;
		if (kill(getpid(), SIGUSR1) || epoll_wait(fd, &event, 1, 0) != 0 ||
		    sigprocmask(SIG_SETMASK, NULL, &mask))
			return 2;
		if (wrong || sigismember(&mask, SIGUSR1) || stopped != i || resumed != i) {
			printf("round %d: stop=%d resume=%d blocked=%d nested=%d\n",
			       i, stopped, resumed, sigismember(&mask, SIGUSR1), wrong);
			return 3;
		}
	}
	close(fd);
	puts("nested signals and epoll: 20 rounds ok");
	return 0;
}
