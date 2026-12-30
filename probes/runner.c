/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone probes: runs them, collects their values, watches for leaks.
 * Project maintainer: EreCore (Dean Schroeder) */
#include "runner.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "app.h"
#include "nx2host.h"
#include "nx2p_plat.h"
#include "nx2p_commit.h"

#define PH(x) NX2P_STAGE "." x
#define MAX_VALUES 512

static struct value { char name[48], unit[8], text[160]; int quoted; } values[MAX_VALUES];
static int nvalues, not_kept;

static void put(const char *phase, const char *name, const char *unit, int quoted, const char *text)
{
	nx2p_log(NX2P_PREBOOT, NX2P_K, phase, "RESULT", quoted ? "%s=\"%s\"%s%s" : "%s=%s%s%s", name, text, unit[0] ? " " : "", unit);
	struct value *v = NULL;
	for (int i = 0; i < nvalues && !v; i++)
		if (!strcmp(values[i].name, name))
			v = &values[i];
	if (!v) {
		if (nvalues == MAX_VALUES) {
			not_kept++;   /* said in environment.json; the line above is in the log anyway */
			return;
		}
		v = &values[nvalues++];
	}
	nx2p_snprintf(v->name, sizeof(v->name), "%s", name);
	nx2p_snprintf(v->unit, sizeof(v->unit), "%s", unit);
	nx2p_snprintf(v->text, sizeof(v->text), "%s", text);
	v->quoted = quoted;
}

void nx2p_put_u64(const char *phase, const char *name, uint64_t value, const char *unit)
{
	char b[24];
	nx2p_snprintf(b, sizeof(b), "%llu", (unsigned long long)value);
	put(phase, name, unit ? unit : "", 0, b);
}
void nx2p_put_i64(const char *phase, const char *name, int64_t value, const char *unit)
{
	char b[24];
	nx2p_snprintf(b, sizeof(b), "%lld", (long long)value);
	put(phase, name, unit ? unit : "", 0, b);
}
void nx2p_put_hex(const char *phase, const char *name, uint64_t value)
{
	char b[24];
	nx2p_snprintf(b, sizeof(b), "%#llx", (unsigned long long)value);
	put(phase, name, "", 1, b);   /* JSON has no hexadecimal numbers */
}
void nx2p_put_bool(const char *phase, const char *name, int value) { put(phase, name, "", 0, value ? "true" : "false"); }
void nx2p_put_str(const char *phase, const char *name, const char *fmt, ...)
{
	char b[160];
	va_list ap;
	va_start(ap, fmt);
	nx2p_vsnprintf(b, sizeof(b), fmt, ap);
	va_end(ap);
	put(phase, name, "", 1, b);
}

void nx2p_usage(struct nx2p_usage *u)
{
	struct nx2h_stats s;
	memset(u, 0, sizeof(*u));
	plat_memory(&u->mem_used, &u->mem_total, &u->sysres_used, &u->sysres_total);
	nx2h_stats(&s);
	u->heap_free = s.mem_free;
	u->images = s.image_maps;
	u->threads = s.threads;
}

void nx2p_run_list(const struct nx2p_probe *list, struct nx2p_tally *t)
{
	for (; list && list->run; list++) {
		if (nx2p_app_exit_wanted()) {
			nx2p_log(list->channel, NX2P_K, list->phase, "SKIP", "%s: the game is being closed", list->id);
			t->skipped++;
			continue;
		}
		struct nx2p_usage a, b;
		struct nx2p_step s;
		nx2p_usage(&a);
		nx2p_begin(&s, list->channel, list->phase, "%s %s", list->id, list->title);
		int rc = list->run();
		int bad = nx2p_end(&s, rc == 0, (uint64_t)(int64_t)rc, "%s", list->id);
		t->run++;
		*(bad ? &t->failed : &t->ok) += 1;
		nx2p_usage(&b);
		/* threads and images must be exactly as before. The heap keeps some
		 * pages it once had, and the kernel some of its page tables. */
		int leak = a.threads != b.threads || a.images != b.images || b.sysres_used > a.sysres_used + (1u << 20) ||
			   a.heap_free > b.heap_free + (4u << 20);
		nx2p_log(list->channel, leak ? NX2P_K : NX2P_N, list->phase, leak ? "WARN" : "INFO",
			 "%s%s: threads %d -> %d, images %d -> %d, sysres %llu -> %llu KiB, free %llu -> %llu MiB", list->id,
			 leak ? " did not give everything back" : "", a.threads, b.threads, a.images, b.images,
			 (unsigned long long)(a.sysres_used >> 10), (unsigned long long)(b.sysres_used >> 10),
			 (unsigned long long)(a.heap_free >> 20), (unsigned long long)(b.heap_free >> 20));
		t->leaks += leak;
	}
}

static void json_text(FILE *f, const char *s)
{
	fputc('"', f);
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\')
			fprintf(f, "\\%c", c);
		else if (c < 0x20)
			fprintf(f, "\\u%04x", c);
		else
			fputc(c, f);
	}
	fputc('"', f);
}

int nx2p_write_results(void)
{
	char p[320];
	struct nx2p_step s;
	if (!nx2p_log_is_open())
		return -1;
	nx2p_snprintf(p, sizeof(p), "%s/environment.json", nx2p_log_dir());
	nx2p_begin(&s, NX2P_PREBOOT, PH("RESULTS"), "write environment.json (%d values)", nvalues);
	FILE *f = fopen(p, "w");
	int ok = f != NULL;
	if (f) {
		fprintf(f, "{\n \"program\": \"" NX2P_NAME "\",\n \"credit\": \"" NX2P_CREDIT "\",\n \"build\": \"" NX2P_BUILD_ID "\",\n"
			   " \"stage\": \"" NX2P_STAGE "\",\n \"run\": %u,\n \"values_not_kept\": %d,\n \"values\": {", nx2p_log_run(), not_kept);
		for (int i = 0; i < nvalues; i++) {
			fprintf(f, "%s\n  ", i ? "," : "");
			json_text(f, values[i].name);
			fprintf(f, ": {\"value\": ");
			if (values[i].quoted)
				json_text(f, values[i].text);
			else
				fputs(values[i].text, f);
			if (values[i].unit[0]) {
				fprintf(f, ", \"unit\": ");
				json_text(f, values[i].unit);
			}
			fprintf(f, "}");
		}
		fprintf(f, "\n }\n}\n");
		ok = !ferror(f) && !fflush(f) && !fsync(fileno(f));
		ok = !fclose(f) && ok;
	}
	return nx2p_end(&s, ok, ok ? 0 : (uint64_t)errno, "%d values", nvalues);
}

static void map_line(const char *text, void *arg) { fprintf(arg, "%s\n", text); }
void nx2p_write_map(const char *why)
{
	char p[320];
	struct nx2p_step s;
	if (!nx2p_log_is_open())
		return;
	nx2p_snprintf(p, sizeof(p), "%s/maps.txt", nx2p_log_dir());
	nx2p_begin(&s, NX2P_PREBOOT, PH("MAPS"), "write maps.txt (%s)", why);
	FILE *f = fopen(p, "a");
	int n = 0, ok = f != NULL;
	if (f) {
		fprintf(f, "# " NX2P_NAME " " NX2P_BUILD_ID " run %04u: %s\n# " NX2P_CREDIT "\n", nx2p_log_run(), why);
		n = plat_maps(map_line, f);
		ok = !ferror(f) && !fflush(f) && !fsync(fileno(f));
		ok = !fclose(f) && ok;
	}
	(void)nx2p_end(&s, ok, ok ? 0 : (uint64_t)errno, "%d regions", n);
}
