/* SPDX-License-Identifier: GPL-2.0-or-later
 * Tests of the NX2Phone log (PC and simulator).
 * Project maintainer: EreCore (Dean Schroeder)
 *   test_log <scratch folder> format|order|kill|crash|failures|early|box|stall
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "nx2p_log.h"
#include "nx2p_plat.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
	fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static char root[512];

static char *slurp(const char *dir, const char *name, size_t *len)
{
	char p[1024];
	snprintf(p, sizeof(p), "%s/%s", dir, name);
	FILE *f = fopen(p, "rb");
	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	rewind(f);
	char *b = malloc((size_t)n + 1);
	size_t got = fread(b, 1, (size_t)n, f);
	b[got] = 0;
	fclose(f);
	if (len)
		*len = got;
	return b;
}

static int count(const char *text, const char *word)
{
	int n = 0;
	for (const char *p = text; p && (p = strstr(p, word)); p += strlen(word))
		n++;
	return n;
}

/* the numbers of master.log must go up one by one; returns the last, 0 on a gap */
static unsigned gapless(const char *text)
{
	unsigned last = 0;
	for (const char *p = text; (p = strstr(p, "] #")); p += 3) {
		if (p[3] < '0' || p[3] > '9')
			continue;   /* the heading explains the format */
		unsigned n = (unsigned)strtoul(p + 3, NULL, 10);
		if (n != last + 1) {
			fprintf(stderr, "gap: %u after %u\n", n, last);
			return 0;
		}
		last = n;
	}
	return last;
}

static void open_log(void)
{
	struct nx2p_log_options o = { .root = root, .stage = "T" };
	CHECK(nx2p_log_open(&o) == 0, "open below %s", root);
}

/* ---- the formatter against the C library's ---- */
static void one(const char *fmt, ...)
{
	char a[256], b[256];
	va_list x, y;
	va_start(x, fmt);
	va_copy(y, x);
	memset(a, 'q', sizeof(a));
	int n = nx2p_vsnprintf(a, sizeof(a), fmt, x);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
	int m = vsnprintf(b, sizeof(b), fmt, y);
#pragma GCC diagnostic pop
	va_end(x);
	va_end(y);
	CHECK(n == m && !strcmp(a, b), "format \"%s\": \"%s\" (%d), C library \"%s\" (%d)", fmt, a, n, b, m);
}

static void format(void)
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat"
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
#pragma GCC diagnostic ignored "-Wformat-overflow"
	one("plain");
	one("%d %i %u", -5, 7, 9u);
	one("%5d|%-5d|%05d|%+d|% d", 42, 42, 42, 42, 42);
	one("%.3d|%8.3d|%-8.3d|%08.3d", 7, 7, 7, 7);
	one("%x %X %#x %#X %08x %#010x", 0xbeef, 0xbeef, 0xbeef, 0xbeef, 0xbeef, 0xbeef);
	one("%#x %x", 0, 0);
	one("%o %#o %#o", 8, 8, 0);
	one("%lld %llu %llx", -9223372036854775807LL - 1, 18446744073709551615ULL, 0xfedcba9876543210ULL);
	one("%ld %lu %zu %zd %jd %td", -1L, 1UL, (size_t)3, (ssize_t)-3, (intmax_t)-4, (ptrdiff_t)5);
	one("%hd %hhd %hu %hhu", (short)-3, (signed char)-3, (unsigned short)65535, (unsigned char)255);
	one("%hhx %hx", 0x1234, 0x12345678);
	one("%c%c|%3c|%-3c|", 'a', 'b', 'c', 'd');
	one("%s|%10s|%-10s|%.2s|%10.2s", "text", "text", "text", "text", "text");
	one("%*d|%-*d|%.*s", 6, 42, 6, 42, 3, "abcdef");
	one("%*d|", -6, 42);
	one("%p", (void *)0x1234);
	one("%%|%5d%%", 50);
	one("%f %.0f %.1f %.3f %.9f", 1.5, 2.5, 0.25, 3.14159, 0.123456789);
	one("%8.2f|%-8.2f|%08.2f|%+.1f", 3.14159, 3.14159, -3.14159, 2.0);
	one("%.2f %.2f %.0f %.0f", 0.125, 0.375, 0.5, 1.5);   /* exactly between two: to the even digit */
	one("%.3f %.3f", 1e15, -1e-9);
	one("%f %f", 1.0 / 0.0, -1.0 / 0.0);
	one("%.0d|", 0);
	srand(1);
	for (int i = 0; i < 20000; i++) {
		static const char flags[] = "-0+ #", conv[] = "diuxXo";
		char f[32] = "%";
		size_t n = 1;
		char c = conv[rand() % 6];
		for (int k = rand() % 3; k--;) {
			char g = flags[rand() % 5];
			if (g == '#' && c != 'x' && c != 'X' && c != 'o')
				continue;
			f[n++] = g;
		}
		if (rand() % 2)
			n += (size_t)snprintf(f + n, 8, "%d", rand() % 20 + 1);
		if (rand() % 3 == 0)
			n += (size_t)snprintf(f + n, 8, ".%d", rand() % 20);
		snprintf(f + n, 8, "ll%c", c);
		one(f, ((long long)rand() << 33 ^ (long long)rand() << 11 ^ rand()) >> (rand() % 64));
	}
#pragma GCC diagnostic pop
	char s[8];
	CHECK(nx2p_snprintf(s, sizeof(s), "%s", "123456789") == 9 && !strcmp(s, "1234567"), "cut to the buffer: %s", s);
	CHECK(nx2p_snprintf(NULL, 0, "%d", 1234) == 4, "length only");
}

/* ---- order and completeness with many threads ---- */
static void *writer(void *arg)
{
	int id = (int)(intptr_t)arg;
	char name[8];
	snprintf(name, sizeof(name), "w%d", id);
	nx2p_thread_name(name);
	for (int i = 0; i < 125000; i++)
		nx2p_log(i % NX2P_CHANNELS, NX2P_M, "T.ORDER", "INFO", "thread %d line %d", id, i);
	nx2p_thread_done();
	return NULL;
}

static void order(void)
{
	pthread_t t[8];
	open_log();
	for (int i = 0; i < 8; i++)
		pthread_create(&t[i], NULL, writer, (void *)(intptr_t)i);
	for (int i = 0; i < 8; i++)
		pthread_join(t[i], NULL);
	nx2p_log(NX2P_PREBOOT, NX2P_K, "T.ORDER", "INFO", "two\nlines\tand a tab \x01");
	char big[3000];
	memset(big, 'x', sizeof(big) - 1);
	big[sizeof(big) - 1] = 0;
	nx2p_log(NX2P_PREBOOT, NX2P_K, "T.ORDER", "INFO", "%s", big);
	char dir[300];
	snprintf(dir, sizeof(dir), "%s", nx2p_log_dir());
	struct nx2p_log_stats s;
	nx2p_log_stats(&s);
	nx2p_log_close("test");
	CHECK(!s.lost, "%llu lines lost", (unsigned long long)s.lost);
	char *m = slurp(dir, "master.log", NULL);
	CHECK(m && gapless(m) > 1000000, "master.log has every number");
	CHECK(count(m, " T.ORDER") == 1000003, "%d lines", count(m, " T.ORDER"));
	CHECK(strstr(m, "INFO   two\n") && strstr(m, "INFO   lines and a tab ?\n"), "one line each, control characters replaced");
	CHECK(strstr(m, "...(+"), "a cut line says so");
	CHECK(strstr(m, NX2P_CREDIT) && strstr(m, "END    test"), "head and end");
	int sum = 0;
	static const char *const names[] = { "00_preboot.log", "01_runtime_lkl.log", "02_syscalls_ipc.log", "03_gpu_hwaccel.log",
					     "04_android_init_logcat.log", "99_crash_dump.log" };
	for (int i = 0; i < 6; i++) {
		char *c = slurp(dir, names[i], NULL);
		CHECK(c && strstr(c, NX2P_CREDIT), "%s has the credit", names[i]);
		sum += c ? count(c, " T.ORDER") : 0;
		free(c);
	}
	CHECK(sum == 1000003, "the channels have the same lines: %d", sum);
	free(m);
	char p[600];
	snprintf(p, sizeof(p), "%s/active.run", root);
	CHECK(access(p, F_OK) != 0, "active.run is gone after a clean end");
}

/* ---- the process dies without any warning ---- */
static void kill_part(void)
{
	int pipefd[2];
	CHECK(pipe(pipefd) == 0, "pipe");
	pid_t c = fork();
	if (!c) {
		open_log();
		struct nx2p_step s;
		for (int i = 0;; i++) {
			nx2p_begin(&s, NX2P_RUNTIME, "T.KILL", "step %d", i);
			if (write(pipefd[1], &i, sizeof(i)) != sizeof(i))
				_exit(1);
			(void)nx2p_end(&s, 1, 0, NULL);
		}
	}
	close(pipefd[1]);
	int last = -1, v;
	while (last < 200 && read(pipefd[0], &v, sizeof(v)) == sizeof(v))
		last = v;
	kill(c, SIGKILL);
	while (read(pipefd[0], &v, sizeof(v)) == sizeof(v))
		last = v;
	waitpid(c, NULL, 0);
	open_log();   /* the next start */
	CHECK(nx2p_log_unclean()[0], "the next start notices it");
	char dir[300], want[64];
	snprintf(dir, sizeof(dir), "%s", nx2p_log_unclean());
	char *m = slurp(dir, "master.log", NULL), *r = slurp(dir, "01_runtime_lkl.log", NULL);
	snprintf(want, sizeof(want), "START  step %d\n", last);
	CHECK(m && strstr(m, want), "master.log names the step that was running: %d", last);
	CHECK(r && strstr(r, want), "so does the channel's file");
	CHECK(m && gapless(m) > 200, "no gap");
	free(m);
	free(r);
	nx2p_log_close("test");
	open_log();
	CHECK(!nx2p_log_unclean()[0] || strcmp(nx2p_log_unclean(), dir), "reported once only");
	nx2p_log_close("test");
}

/* ---- crash report, also with the log's lock held ---- */
static void __attribute__((noinline)) deep(int n)
{
	if (n)
		deep(n - 1);
	else
		nx2p_crash("test cause", NULL, "detail %d", 42);
	__asm__ volatile("" ::: "memory");
}

static void crash(void)
{
	open_log();
	nx2p_thread_name("main");
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_RUNTIME, "T.CRASH", "the step that crashes");
	deep(5);
	struct nx2p_regs r = { .pc = (uint64_t)(uintptr_t)deep, .far = 0x123, .esr = 0x92000046, .desc = 0x101 };
	for (int i = 0; i < 31; i++)
		r.x[i] = (uint64_t)i << 32 | 0xabcd;
	nx2p_crash("CPU exception", &r, "with registers");
	nx2p_log(NX2P_CRASH, NX2P_K, "T.CRASH", "INFO", "a line after the reports");
	char dir[300];
	snprintf(dir, sizeof(dir), "%s", nx2p_log_dir());
	nx2p_log_close("test");
	char *c = slurp(dir, "99_crash_dump.log", NULL), *m = slurp(dir, "master.log", NULL);
	CHECK(c && strstr(c, "cause   test cause") && strstr(c, "detail  detail 42"), "cause and detail");
	CHECK(c && strstr(c, "phase   T.CRASH | the step that crashes"), "phase");
	CHECK(c && strstr(c, "far=0x123 esr=0x92000046") && strstr(c, "x30 0000001e0000abcd"), "registers");
	CHECK(c && strstr(c, "call chain") && count(c, "  #") >= 6, "call chain, %d frames", c ? count(c, "  #") : 0);
	CHECK(c && strstr(c, "last lines of the log:") && strstr(c, "memory map:"), "lines and map");
	CHECK(c && strstr(c, "end of report 1") && strstr(c, "end of report 2"), "both reports are whole");
	CHECK(c && strstr(c, "a line after the reports"), "logging goes on");
	CHECK(m && count(m, " CRASH  ") == 2, "two summaries in master.log");
	CHECK(m && gapless(m), "no gap");
	free(c);
	free(m);
}

/* ---- lines are gathered: nobody waits for the card, and nothing gets lost ---- */
static uint64_t slowest[8];
static void *hasty(void *arg)
{
	int id = (int)(intptr_t)arg;
	for (int i = 0; i < 500; i++) {
		uint64_t t = nx2p_now_ns();
		nx2p_log(i % NX2P_CHANNELS, i % 50 ? NX2P_M : NX2P_K, "T.HASTY", "INFO", "thread %d line %d", id, i);
		t = nx2p_now_ns() - t;
		if (t > slowest[id])
			slowest[id] = t;
		usleep(4000);   /* 2000 lines a second, ten times what the running phone has */
	}
	return NULL;
}

static void gathered(void)
{
	static char ring[4 << 20], got[4 << 20];
	pthread_t t[8];
	open_log();
	nx2p_log_gather(1);
	nx2p_log_tee(ring, sizeof(ring));
	nx2p_log_inject_delay(100);     /* a card that is slow all the time */
	for (int i = 0; i < 8; i++)
		pthread_create(&t[i], NULL, hasty, (void *)(intptr_t)i);
	for (int i = 0; i < 8; i++)
		pthread_join(t[i], NULL);
	uint64_t most = 0, from, end;
	for (int i = 0; i < 8; i++)
		most = slowest[i] > most ? slowest[i] : most;
	CHECK(most < 50000000, "nobody waits for a write of 100 ms: %llu us at most", (unsigned long long)most / 1000);
	size_t n = nx2p_log_tee_read(0, got, sizeof(got) - 1, &from, &end);
	got[n] = 0;
	CHECK(!from && n == end && count(got, " T.HASTY") == 4000, "a reader that follows sees every line: %d", count(got, " T.HASTY"));
	CHECK(nx2p_log_tee_read(end, got, sizeof(got), &from, &end) == 0 && from == end, "and nothing twice");
	nx2p_log_tee(NULL, 0);
	nx2p_log_inject_delay(0);
	nx2p_log_inject_failures(2);    /* what cannot be written stays for the next time */
	usleep(400000);
	nx2p_log(NX2P_RUNTIME, NX2P_K, "T.GATHER", "INFO", "a warning is on the card soon");
	usleep(900000);
	char dir[300];
	snprintf(dir, sizeof(dir), "%s", nx2p_log_dir());
	char *m = slurp(dir, "master.log", NULL);
	CHECK(m && strstr(m, "a warning is on the card soon"), "class K does not wait for the end");
	free(m);
	nx2p_log_quiet(1);
	nx2p_log(NX2P_RUNTIME, NX2P_N, "T.QUIET", "INFO", "nobody needs this");
	nx2p_log(NX2P_RUNTIME, NX2P_K, "T.QUIET", "WARN", "but this");
	nx2p_crash("test cause", NULL, "after gathering");
	m = slurp(dir, "master.log", NULL);
	CHECK(m && strstr(m, "after gathering"), "a crash is on the card at once");
	free(m);
	struct nx2p_log_stats s;
	nx2p_log_stats(&s);
	nx2p_log_close("test");
	m = slurp(dir, "master.log", NULL);
	CHECK(!s.lost && m && gapless(m) > 4000 && count(m, " T.HASTY") == 4000, "every line, in order: %d, %llu lost", m ? count(m, " T.HASTY") : -1,
	      (unsigned long long)s.lost);
	CHECK(m && !strstr(m, "nobody needs this") && strstr(m, "but this"), "quiet: only what matters");
	free(m);
}

/* ---- the card fails for a while ---- */
static void failures_part(void)
{
	open_log();
	nx2p_log(NX2P_RUNTIME, NX2P_K, "T.FAIL", "INFO", "before");
	nx2p_log_inject_failures(6);
	for (int i = 0; i < 3; i++)
		nx2p_log(NX2P_RUNTIME, NX2P_K, "T.FAIL", "INFO", "while it fails %d", i);
	nx2p_log(NX2P_RUNTIME, NX2P_K, "T.FAIL", "INFO", "after");
	struct nx2p_log_stats s;
	nx2p_log_stats(&s);
	CHECK(s.write_errors == 6 && s.last_error == 0xdead, "errors are counted: %llu", (unsigned long long)s.write_errors);
	CHECK(!s.lost, "nothing is lost as long as it fits in the buffer");
	/* now so much that the buffer overflows */
	nx2p_log_inject_failures(1 << 30);
	for (int i = 0; i < 12000; i++)
		nx2p_log(NX2P_RUNTIME, NX2P_M, "T.FAIL", "INFO", "overflow %d", i);
	nx2p_log_inject_failures(0);
	nx2p_log(NX2P_RUNTIME, NX2P_K, "T.FAIL", "INFO", "works again");
	char dir[300];
	snprintf(dir, sizeof(dir), "%s", nx2p_log_dir());
	nx2p_log_stats(&s);
	nx2p_log_close("test");
	char *m = slurp(dir, "master.log", NULL);
	CHECK(m && strstr(m, "while it fails 2") && strstr(m, "INFO   after"), "lines kept over the failure");
	CHECK(s.lost > 0 && m && strstr(m, "lines could not be written"), "a loss is on record: %llu", (unsigned long long)s.lost);
	CHECK(m && strstr(m, "write_errors="), "and in the end line");
	free(m);
}

/* ---- lines from before the files are open ---- */
static void early(void)
{
	for (int i = 0; i < 50; i++)
		nx2p_log(NX2P_PREBOOT, NX2P_K, "T.EARLY", "INFO", "early %d", i);
	for (int i = 0; i < 2000; i++)
		nx2p_log(NX2P_RUNTIME, NX2P_K, "T.EARLY", "INFO", "too many %d", i);
	open_log();
	char dir[300];
	snprintf(dir, sizeof(dir), "%s", nx2p_log_dir());
	nx2p_log_close("test");
	char *m = slurp(dir, "master.log", NULL), *p = slurp(dir, "00_preboot.log", NULL);
	CHECK(m && strstr(m, "#000001 K") && strstr(m, "early 0\n") && strstr(m, "early 49\n"), "early lines come first");
	CHECK(p && count(p, "early ") >= 50, "in their channel too");
	CHECK(m && strstr(m, "early_lost=") && !strstr(m, "early_lost=0 "), "what did not fit is counted");
	free(m);
	free(p);
}

/* ---- black box ---- */
static void box(void)
{
	open_log();
	nx2p_thread_name("main");
	nx2p_note("doing %s", "something");
	nx2p_note_call(64, 1, 2, 3, 0x1234);
	usleep(350000);
	char dir[300];
	snprintf(dir, sizeof(dir), "%s", nx2p_log_dir());
	size_t n = 0;
	char *b = slurp(dir, "98_blackbox.bin", &n);   /* while the run is alive, as after a crash */
	CHECK(b && n == 131072, "size %zu", n);
	int whole = 0;
	for (int a = 0; b && a < 2; a++) {
		uint32_t version, head, slot, slots;
		uint64_t sum, h = 0xcbf29ce484222325ULL;
		const unsigned char *p = (const unsigned char *)b + a * 65536;
		if (memcmp(p, "NX2PBOX1", 8))
			continue;
		memcpy(&version, p + 8, 4);
		memcpy(&head, p + 12, 4);
		memcpy(&slot, p + 16, 4);
		memcpy(&slots, p + 20, 4);
		memcpy(&sum, p + 40, 8);
		for (uint32_t i = 0; i < slots * slot; i++)
			h = (h ^ p[head + i]) * 0x100000001b3ULL;
		if (h == sum && version == 1 && memmem(p + head, slots * slot, "doing something", 15))
			whole++;
	}
	CHECK(whole >= 1, "at least one whole area with the note: %d", whole);
	free(b);
	nx2p_log_close("test");
}

/* ---- watchdog ---- */
static void stall(void)
{
	open_log();
	nx2p_thread_name("main");
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_RUNTIME, "T.STALL", "a step that hangs");
	nx2p_watch(1);
	sleep(6);
	(void)nx2p_end(&s, 1, 0, NULL);
	usleep(200000);
	char dir[300];
	snprintf(dir, sizeof(dir), "%s", nx2p_log_dir());
	nx2p_log_close("test");
	char *m = slurp(dir, "master.log", NULL);
	CHECK(m && count(m, "no progress for") == 1, "one warning");
	CHECK(m && strstr(m, "main: T.STALL | a step that hangs"), "it names the step");
	CHECK(m && strstr(m, "it goes on"), "and its end");
	free(m);
}

int main(int argc, char **argv)
{
	if (argc < 3)
		return 2;
	snprintf(root, sizeof(root), "%s", argv[1]);
	char cmd[1100];
	snprintf(cmd, sizeof(cmd), "rm -rf '%s' && mkdir -p '%s'", root, root);
	if (system(cmd))
		return 2;
	static const struct { const char *name; void (*fn)(void); } parts[] = {
		{ "format", format }, { "order", order }, { "gather", gathered }, { "kill", kill_part }, { "crash", crash }, { "failures", failures_part },
		{ "early", early }, { "box", box }, { "stall", stall },
	};
	int found = 0;
	for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++)
		if (!strcmp(parts[i].name, argv[2])) {
			parts[i].fn();
			found = 1;
		}
	printf("%s: %d checks, %d failures\n", failures || !found ? "ERROR" : "OK", checks, failures);
	return failures != 0 || !found;
}
