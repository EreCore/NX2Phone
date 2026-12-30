/* SPDX-License-Identifier: GPL-2.0-or-later
 * Two threads of one program have a vfork child each at the same time. Each must sleep until its own child has left the
 * memory: until then both stand on one stack. There was one bell for the whole program, and it woke whoever had waited
 * longest. A game that starts helpers from two threads ended the game of the console with that (run 0069).
 * Project maintainer: EreCore (Dean Schroeder) */
#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define ROUNDS 12

struct one { int after_ms, child_ms, exec, early, bad; volatile int left; char stack[65536] __attribute__((aligned(16))); };
static const char *self;
static pthread_barrier_t together;

static int child(void *arg)      /* on a stack of its own, or the test would crash instead of failing */
{
	struct one *o = arg;
	usleep((useconds_t)o->child_ms * 1000);
	o->left = 1;
	if (o->exec)
		execl(self, self, "again", (char *)NULL);
	_exit(3);
}

static void *parent(void *arg)
{
	struct one *o = arg;
	for (int i = 0; i < ROUNDS; i++) {
		int st = 0;
		pthread_barrier_wait(&together);
		usleep((useconds_t)o->after_ms * 1000);
		o->left = 0;
		o->exec = i & 1;
		const int pid = clone(child, o->stack + sizeof(o->stack), CLONE_VM | CLONE_VFORK | SIGCHLD, o);
		o->early += !o->left;
		if (pid < 0 || waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st) != (o->exec ? 5 : 3))
			o->bad++;
	}
	return NULL;
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "again"))
		return 5;
	self = argv[0];
	/* the second child is ready first; the third thread's lasts longer than the parent waits without a word (100 ms) */
	static struct one o[3] = { { .after_ms = 0, .child_ms = 40 }, { .after_ms = 5, .child_ms = 10 }, { .after_ms = 10, .child_ms = 130 } };
	pthread_t t[3];
	int early = 0, bad = 0;
	pthread_barrier_init(&together, NULL, 3);
	for (int i = 0; i < 3; i++)
		pthread_create(&t[i], NULL, parent, &o[i]);
	for (int i = 0; i < 3; i++) {
		pthread_join(t[i], NULL);
		early += o[i].early;
		bad += o[i].bad;
	}
	printf("%d rounds with three children at once: %d parents went on before their own child had left, %d wrong ends\n", ROUNDS, early, bad);
	return early || bad;
}
