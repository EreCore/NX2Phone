/* SPDX-License-Identifier: GPL-2.0-or-later
 * The bridge without a phone behind it, for test_bridge.py: answers until QUIT.
 *   test_bridge <folder with app/bridge/key and diag/>
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <arpa/inet.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bridge.h"
#include "nx2host.h"
#include "nx2p_log.h"

static volatile int quit;
static char phone[300];         /* its files, for this test in a folder */

static int command(struct nx2p_bridge_answer *a, int argc, char **argv)
{
	if (!strcmp(argv[0], "ECHO") && argc == 2) {
		a->data = strdup(argv[1]);
		a->size = strlen(argv[1]);
	} else if (!strcmp(argv[0], "FAIL")) {
		snprintf(a->error, sizeof(a->error), "as wished");
	} else if (!strcmp(argv[0], "LINES") && argc == 2) {
		for (int i = 0; i < atoi(argv[1]); i++)
			nx2p_log(NX2P_GUEST, NX2P_M, "T.LINES", "OUT", "line %d", i);
	} else if (!strcmp(argv[0], "QUIT")) {
		quit = 1;
	} else {
		return 0;
	}
	return 1;
}
static size_t status(char *b, size_t n) { return (size_t)snprintf(b, n, "extra=1\n"); }
static int network(void) { return 0; }
static uint32_t address(void) { return inet_addr("127.0.0.1"); }
static int in_phone(void (*fn)(void *), void *arg)
{
	nx2h_thread_t t;
	return nx2h_thread_create(&t, fn, arg, NULL, 256 * 1024, -1) || nx2h_thread_join(t) ? -1 : 0;
}
static int f_open(const char *p, int w)
{
	char b[700];
	snprintf(b, sizeof(b), "%s%s", phone, p);
	return open(b, w ? O_WRONLY | O_CREAT | O_TRUNC : O_RDONLY, 0644);
}
static long f_io(int fd, void *b, size_t n, int w) { return w ? write(fd, b, n) : read(fd, b, n); }
static long long f_size(int fd) { struct stat s; return fstat(fd, &s) ? -1 : (long long)s.st_size; }
static int f_close(int fd, int sync) { (void)sync; return close(fd); }
static int f_rename(const char *a, const char *b)
{
	char x[700], y[700];
	snprintf(x, sizeof(x), "%s%s", phone, a);
	snprintf(y, sizeof(y), "%s%s", phone, b);
	return rename(x, y);
}
static const struct nx2p_bridge_ops ops = { command, status, network, address, in_phone, f_open, f_io, f_size, f_close, f_rename };

int main(int argc, char **argv)
{
	char app[300], diag[300];
	if (argc != 2)
		return 2;
	snprintf(app, sizeof(app), "%s/app", argv[1]);
	snprintf(diag, sizeof(diag), "%s/diag", argv[1]);
	snprintf(phone, sizeof(phone), "%s/phone", argv[1]);
	const struct nx2p_log_options o = { .root = diag, .stage = "TB" };
	if (nx2p_log_open(&o) || nx2h_init() || nx2p_bridge_start(&ops, app, diag)) {
		puts("off");
		nx2p_log_close("off");
		return 3;
	}
	puts("on");
	fflush(stdout);
	for (int i = 0; i < 6000 && !quit; i++)
		usleep(10000);
	nx2p_bridge_stop();
	nx2h_fini();
	nx2p_log_close("end");
	return quit ? 0 : 1;
}
