/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone stage 1: runs guest tests one after the other (tests.h).
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * A test may end the whole game. Its name is on the card before it starts, so
 * the next start knows which one it was and goes on behind it.
 */
#include "tests.h"

#include <stdlib.h>
#include <string.h>
#include <lkl.h>

#include "app.h"
#include "nx2host.h"
#include "nx2p_log.h"
#include "nx2p_plat.h"
#include "probe.h"
#include "rt.h"

#define PH(x) NX2P_STAGE "." x
#define MAX_TESTS 160
#define MAX_LINES 600          /* of one test in the log; the rest is counted */

struct s1_test s1_tests[MAX_TESTS];
int s1_count;
const char *s1_state_file = "s1.txt";
static char *const plain_env[] = { "PATH=/usr/bin", "HOME=/root", "TERM=dumb", "LANG=C.UTF-8", NULL };
char *const *s1_env = plain_env;
int s1_watched;

static const char *const fates[S1_FATES] = { "open", "started", "ok", "fail", "timeout", "crash" };
const char *s1_fate_name(enum s1_fate f) { return fates[f]; }

/* the next word, up to sep; ends it and moves on */
static char *word(char **p, char sep)
{
	char *s = *p, *e = s ? strchr(s, sep) : NULL;
	if (e)
		*e++ = 0;
	*p = e;
	return s ? s : "";
}

static unsigned number(const char *s)
{
	unsigned v = 0;
	while (*s >= '0' && *s <= '9')
		v = v * 10 + (unsigned)(*s++ - '0');
	return v;
}

/* name|status|program|arguments|seconds|gfx */
int s1_load(const char *guest_path)
{
	static char b[32768];
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_PREBOOT, PH("LIST"), "read %s", guest_path);
	long fd = lkl_sys_open(guest_path, LKL_O_RDONLY, 0), n = 0, r = 0;
	while (fd >= 0 && n < (long)sizeof(b) - 1 && (r = lkl_sys_read((unsigned)fd, b + n, sizeof(b) - 1 - (size_t)n)) > 0)
		n += r;
	if (fd >= 0)
		lkl_sys_close((unsigned)fd);
	if (fd < 0 || r < 0)
		return nx2p_end(&s, 0, (uint64_t)(fd < 0 ? fd : r), "cannot be read") ? -1 : 0;
	b[n] = 0;
	for (char *p = b, *line; p && s1_count < MAX_TESTS;) {
		line = word(&p, '\n');
		if (!*line || *line == '#')
			continue;
		struct s1_test *t = &s1_tests[s1_count];
		nx2p_snprintf(t->name, sizeof(t->name), "%s", word(&line, '|'));
		t->status = (int)number(word(&line, '|'));
		nx2p_snprintf(t->path, sizeof(t->path), "%s", word(&line, '|'));
		nx2p_snprintf(t->args, sizeof(t->args), "%s", word(&line, '|'));
		t->seconds = (int)number(word(&line, '|'));
		t->gfx = (int)number(word(&line, '|'));
		if (!t->seconds)
			t->seconds = 60;
		s1_count += t->name[0] && t->path[0] == '/';
	}
	return nx2p_end(&s, s1_count > 0, (uint64_t)s1_count, "%d tests", s1_count) ? -1 : 0;
}

int s1_state_load(const char *root)
{
	static char b[16384];
	char p[300];
	size_t n = 0;
	int crashed = -1, open = 0;
	nx2p_snprintf(p, sizeof(p), "%s/%s", root, s1_state_file);
	uint32_t e = plat_read(p, 0, b, sizeof(b) - 1, &n);
	b[n] = 0;
	nx2p_log(NX2P_PREBOOT, NX2P_K, PH("STATE"), "INFO", "%s: %zu bytes (%#x)", p, n, e);
	for (char *q = b, *line; q && *q;) {
		line = word(&q, '\n');
		const char *name = word(&line, ' '), *fate = word(&line, ' ');
		unsigned run = number(word(&line, ' ')), ms = number(word(&line, ' '));
		for (int i = 0; i < s1_count; i++)
			for (int f = 0; f < S1_FATES && !strcmp(s1_tests[i].name, name); f++)
				if (!strcmp(fates[f], fate)) {
					s1_tests[i].fate = (enum s1_fate)f;
					s1_tests[i].run = run;
					s1_tests[i].ms = ms;
					if (f == S1_STARTED) {
						s1_tests[i].fate = S1_CRASH;
						crashed = i;
					}
				}
	}
	for (int i = 0; i < s1_count; i++)
		open += s1_tests[i].fate == S1_OPEN;
	if (!open && crashed < 0) {   /* the round before is complete: a new one */
		for (int i = 0; i < s1_count; i++)
			s1_tests[i].fate = S1_OPEN;
		open = s1_count;
	}
	nx2p_log(NX2P_PREBOOT, NX2P_K, PH("STATE"), "INFO", "%d of %d tests are open%s%s", open, s1_count,
		 crashed >= 0 ? ", the run before ended in " : "", crashed >= 0 ? s1_tests[crashed].name : "");
	return crashed;
}

int s1_state_save(const char *root)
{
	static char b[16384];
	char p[300];
	size_t n = 0;
	struct plat_file f = { 0 };
	for (int i = 0; i < s1_count; i++)
		n += (size_t)nx2p_snprintf(b + n, sizeof(b) - n, "%s %s %u %u\n", s1_tests[i].name, fates[s1_tests[i].fate], s1_tests[i].run, s1_tests[i].ms);
	nx2p_snprintf(p, sizeof(p), "%s/%s", root, s1_state_file);
	uint32_t e = plat_open(&f, p);
	if (!e)
		e = plat_write(&f, 0, b, n, 1);
	plat_close(&f);
	if (e)
		nx2p_log(NX2P_PREBOOT, NX2P_K, PH("STATE"), "FAIL", "%s: %#x", p, e);
	return e ? -1 : 0;
}

/* ---- what a guest writes ---- */
struct output { char line[400]; size_t n; int lines, dropped; };

/* "VALUE <name> <number> [unit]": a measurement of the guest */
static void value(const char *phase, char *l)
{
	char *p = l + 5;
	const char *name = word(&p, ' '), *v = word(&p, ' '), *unit = p ? p : "";
	if (*name && *v)
		nx2p_put_i64(phase, name, strtoll(v, NULL, 10), unit);
}

static void end_line(struct output *o, const char *phase)
{
	o->line[o->n] = 0;
	if (o->n && !strncmp(o->line, "VALUE ", 6))
		value(phase, o->line);
	else if (o->n && o->lines++ < MAX_LINES)
		nx2p_log(NX2P_SYSIPC, NX2P_N, phase, "OUT", "%s", o->line);
	else if (o->n)
		o->dropped++;
	o->n = 0;
}

/* everything that is there; 1 if something was */
static int drain(struct output *o, int fd, const char *phase)
{
	char b[2048];
	int some = 0;
	for (long n; (n = lkl_sys_read((unsigned)fd, b, sizeof(b))) > 0; some = 1)
		for (long i = 0; i < n; i++) {
			if (b[i] == '\n' || o->n == sizeof(o->line) - 1)
				end_line(o, phase);
			if (b[i] != '\n')
				o->line[o->n++] = b[i];
		}
	return some;
}

static int split(char *args, char *argv[], int max)
{
	int n = 1;
	for (char *p = args; p && n < max - 1;) {
		char *w = word(&p, ' ');
		if (*w)
			argv[n++] = w;
	}
	argv[n] = NULL;
	return n;
}

int s1_run(struct s1_test *t, int fd, const char *root)
{
	char phase[64], args[96], *argv[16] = { t->path };
	struct output o = { .n = 0 };
	struct nx2h_stats a, b;
	struct nx2p_step s;
	int over = 0, wst = 0, left = 0, peak = 0;
	nx2p_snprintf(phase, sizeof(phase), "%s.T.%.32s", NX2P_STAGE, t->name);
	nx2p_snprintf(args, sizeof(args), "%s", t->args);
	split(args, argv, 16);
	t->fate = S1_STARTED;
	t->run = nx2p_log_run();
	t->ms = (unsigned)s1_watched;
	(void)s1_state_save(root);
	nx2h_stats(&a);
	nx2p_begin(&s, NX2P_SYSIPC, phase, "%s %s", t->path, t->args);
#ifndef NX2_SWITCH2
	if (getenv("NX2P_S1_DIE") && !strcmp(getenv("NX2P_S1_DIE"), t->name))
		_Exit(9);   /* as if the game had been ended here */
#endif
	uint64_t since = nx2h_monotonic_ns();
	long pid = nx2_spawn(t->path, argv, (char **)s1_env), w = pid < 0 ? pid : 0;
	while (!w) {
		int some = drain(&o, fd, phase);
		nx2p_beat();
		nx2_reap_orphans();
		w = nx2_wait_child(pid, &wst, 1 /* WNOHANG */);
		nx2_reap_threads();
		if (nx2h_fatal_requested())
			return -1;
		nx2h_stats(&b);
		peak = b.threads > peak ? b.threads : peak;
		uint64_t ms = (nx2h_monotonic_ns() - since) / 1000000;
		if (!over && !w && (ms > (uint64_t)t->seconds * 1000 || nx2p_app_exit_wanted())) {
			over = 1;
			nx2p_log(NX2P_SYSIPC, NX2P_K, phase, "WARN", "%s after %llu ms, %d processes are ended",
				 nx2p_app_exit_wanted() ? "the game is being closed" : "over the time limit", (unsigned long long)ms, nx2_guests(0));
			nx2_dump_threads("time limit");
			nx2_guests(9);
		}
		if (over && !w && ms > (uint64_t)t->seconds * 1000 + 10000)
			break;
		if (!some && !w)
			nx2h_sleep_ns(5000000);
	}
	t->ms = (unsigned)((nx2h_monotonic_ns() - since) / 1000000);
	/* a test cleans up behind itself; what it leaves is ended here and said */
	for (int i = 0; i < 150 && (nx2_guests(i % 25 == 24 ? 9 : 0) || i < 2); i++) {
		if (i == 24)
			left = nx2_guests(0);
		(void)drain(&o, fd, phase);
		nx2_reap_orphans();
		nx2_reap_threads();
		nx2h_sleep_ns(20000000);
	}
	(void)drain(&o, fd, phase);
	end_line(&o, phase);
	int stuck = nx2_guests(0);
	nx2h_stats(&b);
	t->got = w == pid ? (wst & 0x7f) ? 128 + (wst & 0x7f) : (wst >> 8) & 0xff : -1;
	t->fate = over ? S1_TIMEOUT : t->got == t->status && !stuck ? S1_OK : S1_FAIL;
	if (o.dropped)
		nx2p_log(NX2P_SYSIPC, NX2P_N, phase, "OUT", "... and %d more lines", o.dropped);
	(void)nx2p_end(&s, t->fate == S1_OK, (uint64_t)(int64_t)(pid < 0 ? pid : t->got), "%s in %u ms, expected %d%s", fates[t->fate], t->ms,
		       t->status, left ? ", processes were left behind" : "");
	nx2p_log(NX2P_SYSIPC, NX2P_N, phase, "INFO", "memory %llu -> %llu MiB, images %d -> %d, threads %d -> %d (at most %d), sysres %llu -> %llu KiB",
		 (unsigned long long)(a.mem_used >> 20), (unsigned long long)(b.mem_used >> 20), a.image_maps, b.image_maps, a.threads, b.threads, peak,
		 (unsigned long long)(a.sysres_used >> 10), (unsigned long long)(b.sysres_used >> 10));
	char key[48];
	nx2p_snprintf(key, sizeof(key), "s1.%.40s", t->name);
	nx2p_put_str(PH("RESULTS"), key, "%s", fates[t->fate]);
	nx2p_snprintf(key, sizeof(key), "host_threads.%.32s", t->name);
	nx2p_put_i64(PH("RESULTS"), key, peak, "");
	(void)s1_state_save(root);
	if (stuck)
		nx2p_log(NX2P_SYSIPC, NX2P_K, phase, "ERROR", "%d processes do not end", stuck);
	return stuck || nx2p_app_exit_wanted() ? -1 : 0;
}
