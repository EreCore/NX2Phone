/* SPDX-License-Identifier: GPL-2.0-or-later
 * The way in for the developer's PC, over the local network: live log, files,
 * commands and pictures of the running phone. Only in the dev version
 * (NX2P_DEV); the release does not contain a line of it.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Safety:
 *  - nothing listens unless the card has bridge/key, 32 random bytes that
 *    tools/dev/nx2phone.py makes on the PC and puts there with the program
 *  - TLS 1.2 with that key (ECDHE-PSK, ChaCha20-Poly1305): who does not have
 *    it gets no answer at all
 *  - on the card only the program's own folder (app/) and its logs (diag/)
 *  - no connection goes out; a line of name, version and port is broadcast
 *    every two seconds, so that the PC finds the console
 *  - every command is in the log, without what was sent
 *
 * Protocol inside TLS, one request after the other on a connection:
 *   "<COMMAND> <argument>...\n"      arguments percent-encoded
 *   "OK <n>\n" and n bytes, or "ERR <text>\n"
 *   PUT <path> <n> <sha256>\n is followed by n bytes.
 * Commands of its own: INFO, LOG <position> [ms to wait], LS, GET, PUT, BYE.
 * Everything else goes to the program (stage/remote.c).
 * Paths: app/..., diag/... on the card, /... in the phone.
 */
#ifndef NX2P_BRIDGE_H
#define NX2P_BRIDGE_H
#include <stddef.h>
#include <stdint.h>

#define NX2P_BRIDGE_PORT 47370
#define NX2P_BRIDGE_BEACON 47371

struct nx2p_bridge_answer {
	void *data;                     /* malloc, the bridge frees it */
	size_t size;
	char error[160];                /* not empty: it did not work */
};

struct nx2p_bridge_ops {
	/* 1: this was a command of the program, the answer is filled in; 0: unknown. On the connection's thread. */
	int (*command)(struct nx2p_bridge_answer *a, int argc, char **argv);
	/* "key=value" lines for INFO; returns the length */
	size_t (*status)(char *out, size_t size);
	/* sockets are there, 0; is called until they are */
	int (*network)(void);
	/* the console's address in the local network, network byte order; 0: offline */
	uint32_t (*address)(void);
	/* Runs fn on a thread that may talk to the phone's kernel, and waits for it. -1: there is no phone.
	 * The five below are called there: descriptor or -errno, bytes, size, 0, 0. */
	int (*in_phone)(void (*fn)(void *), void *arg);
	int (*open)(const char *path, int write);
	long (*io)(int fd, void *buf, size_t n, int write);
	long long (*size)(int fd);
	int (*close)(int fd, int sync);
	int (*rename)(const char *from, const char *to);
};

/* app: the program's folder on the card, diag: that of all logs. 0, or -1: it
 * stays off, the reason is in the log. ops has to stay. */
int nx2p_bridge_start(const struct nx2p_bridge_ops *ops, const char *app, const char *diag);
void nx2p_bridge_stop(void);
/* Ends the connections there are now, whatever they are doing */
void nx2p_bridge_hang_up(void);
/* how many computers are connected right now */
int nx2p_bridge_users(void);
#endif
