/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone - puts together what a run left behind that did not end.
 * Project maintainer: EreCore (Dean Schroeder) */
#include "post_mortem.h"

#include <string.h>

#include "nx2p_log.h"
#include "nx2p_commit.h"
#include "nx2p_plat.h"

#define PH(x) NX2P_STAGE "." x
#define TAIL 65536

static struct nx2p_post_mortem P;
static struct plat_file out;
static uint64_t out_off;
static int out_bad;

/* Lines are collected and written together: one at a time took 2.7 ms on the card, and the twenty error reports that the
 * console had kept made a start fifteen seconds longer (run 0075). */
static char held[32768];
static size_t held_n;

static void write_held(void)
{
	if (!held_n || !out.open)
		return;
	uint32_t e = plat_write(&out, out_off, held, held_n, 0);
	if (e)
		out_bad = (int)e;
	else
		out_off += held_n;
	held_n = 0;
}

static void add(const char *text, void *arg)
{
	char b[1100];
	(void)arg;
	int n = nx2p_snprintf(b, sizeof(b), "%s\n", text);
	if (n >= (int)sizeof(b)) {
		n = sizeof(b) - 1;
		b[n - 1] = '\n';
	}
	if (!out.open)
		return;
	if (held_n + (size_t)n > sizeof(held))
		write_held();
	memcpy(held + held_n, b, (size_t)n);
	held_n += (size_t)n;
}

/* "[    1.234567] #000042 K main  S0.MEM  START  text": pointer to the word nr
 * (0 = the time's end) - the thread's name may be empty */
static int split(char *line, char **phase, char **verb, char **text)
{
	char *p = strstr(line, "] #");
	if (!p)
		return -1;
	p += 3;
	while (*p >= '0' && *p <= '9')
		p++;
	if (p[0] != ' ' || !p[1] || p[2] != ' ')
		return -1;
	p += 3;
	/* the thread's name fills 7 characters and a blank */
	for (int i = 0; i < 8; i++)
		if (!*p++)
			return -1;
	*phase = p;
	p = strchr(p, ' ');
	if (!p)
		return -1;
	*p++ = 0;
	while (*p == ' ')
		p++;
	*verb = p;
	p = strchr(p, ' ');
	if (p) {
		*p++ = 0;
		while (*p == ' ')
			p++;
	}
	*text = p ? p : *verb + strlen(*verb);
	return 0;
}

static void copy(char *to, size_t size, const char *from) { nx2p_snprintf(to, size, "%s", from); }

/* the end of master.log: last line, open step, own crash report, marker series */
static void read_tail(void)
{
	static char tail[TAIL + 1];
	char p[330];
	size_t got = 0;
	uint64_t size = 0;
	struct plat_file f = { 0 };
	nx2p_snprintf(p, sizeof(p), "%s/master.log", P.dir);
	uint32_t e = plat_open_end(&f, p, &size);
	plat_close(&f);
	uint64_t from = size > TAIL ? size - TAIL : 0;
	if (!e)
		e = plat_read(p, from, tail, TAIL, &got);
	if (e) {
		nx2p_log(NX2P_CRASH, NX2P_K, PH("POST.TAIL"), "FAIL", "%s: %#x", p, e);
		return;
	}
	/* a file that grew and was never closed can end in zeros */
	size_t zeros = 0;
	while (got && !tail[got - 1]) {
		got--;
		zeros++;
	}
	tail[got] = 0;
	int cut = got && tail[got - 1] != '\n';
	nx2p_log(NX2P_CRASH, NX2P_K, PH("POST.TAIL"), "INFO", "master.log of the run before: %llu bytes%s, %zu zero bytes at the end",
		 (unsigned long long)size, cut ? ", its last line is cut off" : "", zeros);
	char *l = tail;
	if (from) {   /* begins in the middle of a line */
		l = strchr(l, '\n');
		if (!l)
			return;
		l++;
	}
	char open_phase[64] = "";
	while (*l) {
		char *next = strchr(l, '\n'), keep[256], *phase, *verb, *text;
		if (next)
			*next++ = 0;
		copy(keep, sizeof(keep), l);
		if (*l && *l != '#')
			copy(P.last_line, sizeof(P.last_line), keep);
		if (!split(l, &phase, &verb, &text)) {
			if (!strcmp(verb, "START")) {
				copy(open_phase, sizeof(open_phase), phase);
				nx2p_snprintf(P.last_step, sizeof(P.last_step), "%s: %s", phase, text);
			} else if ((!strcmp(verb, "OK") || !strcmp(verb, "FAIL")) && !strcmp(phase, open_phase)) {
				P.last_step[0] = open_phase[0] = 0;
			} else if (!strcmp(verb, "CRASH")) {
				P.reported = 1;
			} else if (!strcmp(verb, "SERIES")) {
				/* "SERIES 17 of 200": see crash_tests.c */
				const char *of = strstr(text, " of ");
				int total = 0;
				for (const char *c = of ? of + 4 : ""; *c >= '0' && *c <= '9'; c++)
					total = total * 10 + (*c - '0');
				if (P.survived < 0)
					P.survived = 0;
				P.survived++;
				P.series = total;
			}
		}
		if (!next)
			break;
		l = next;
	}
}

const struct nx2p_post_mortem *nx2p_post_mortem(void)
{
	static int done;
	if (done)
		return &P;
	done = 1;
	P.survived = -1;
	if (!nx2p_log_unclean()[0])
		return &P;
	P.found = 1;
	copy(P.dir, sizeof(P.dir), nx2p_log_unclean());
	struct nx2p_step s;
	char p[330], b[600];
	nx2p_begin(&s, NX2P_CRASH, PH("POST"), "the run before did not end: %s", P.dir);
	read_tail();
	nx2p_snprintf(p, sizeof(p), "%s/99_crash_dump.log", P.dir);
	uint32_t e = plat_open_end(&out, p, &out_off);
	if (e)
		nx2p_log(NX2P_CRASH, NX2P_K, PH("POST"), "WARN", "%s cannot be extended (%#x), the findings are only in this run's log", p, e);
	add("", NULL);
	add("================================================================================", NULL);
	nx2p_snprintf(b, sizeof(b), NX2P_NAME " findings of the next start (run %04u, %s)", nx2p_log_run(), NX2P_BUILD_ID);
	add(b, NULL);
	add(NX2P_CREDIT, NULL);
	nx2p_snprintf(b, sizeof(b), "own report    %s", P.reported ? "yes, above" : "none: the process ended without one");
	add(b, NULL);
	nx2p_snprintf(b, sizeof(b), "open step     %s", P.last_step[0] ? P.last_step : "none, every START has its OK or FAIL");
	add(b, NULL);
	nx2p_snprintf(b, sizeof(b), "last line     %s", P.last_line[0] ? P.last_line : "none");
	add(b, NULL);
	if (P.survived >= 0) {
		nx2p_snprintf(b, sizeof(b), "class N       %d of %d lines written without a flush right before the end are there", P.survived, P.series);
		add(b, NULL);
	}
	nx2p_snprintf(p, sizeof(p), "%s/98_blackbox.bin", P.dir);
	int threads = nx2p_box_read(p, add, NULL);
	write_held();
	e = out.open ? plat_flush(&out) : e;
	nx2p_log(NX2P_CRASH, NX2P_K, PH("POST"), "INFO", "own report: %s | open step: %s", P.reported ? "yes" : "no", P.last_step[0] ? P.last_step : "-");
	nx2p_log(NX2P_CRASH, NX2P_K, PH("POST"), "INFO", "last line: %s", P.last_line);
	(void)nx2p_end(&s, !e && !out_bad, e ? e : (uint64_t)out_bad, "black box: %d threads", threads);
	return &P;
}

/* erpt.c and the crash tests add their findings to the same file */
void nx2p_post_mortem_add(const char *text, void *arg) { add(text, arg); }
void nx2p_post_mortem_close(void)
{
	if (out.open) {
		write_held();
		uint32_t e = plat_flush(&out);
		if (e)
			nx2p_log(NX2P_CRASH, NX2P_K, PH("POST"), "FAIL", "flush of the old report: %#x", e);
	}
	plat_close(&out);
}
