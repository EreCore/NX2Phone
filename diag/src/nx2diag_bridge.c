/* SPDX-License-Identifier: GPL-2.0-or-later
 * The interface that the parts from NX2PC log with (nx2diag.h), on top of
 * NX2Phone's log. Nothing is dropped on the way: debug lines are class M,
 * information N, warnings and worse K.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "nx2diag.h"
#include "nx2flight.h"
#include "nx2p_log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const comp_names[NX2C_COUNT] = {
	"boot", "diag", "res", "mem", "code", "thread", "elf", "sys", "proc", "sig",
	"kernel", "fs", "blk", "net", "time", "gfx", "wl", "kwin", "dbus", "audio",
	"input", "pkg", "bridge", "shutdown", "watchdog", "crash", "sim", "test",
};
static const char *const phases[NX2C_COUNT] = {
	"HOST.BOOT", "HOST.DIAG", "HOST.RES", "HOST.MEM", "HOST.CODE", "HOST.THREAD", "RT.ELF", "RT.SYS", "RT.PROC", "RT.SIG",
	"KERNEL", "RT.FS", "KERNEL.BLK", "KERNEL.NET", "HOST.TIME", "GFX", "GFX.WL", "GFX.KWIN", "RT.DBUS", "HOST.AUDIO",
	"HOST.INPUT", "RT.PKG", "BRIDGE", "SHUTDOWN", "WATCHDOG", "CRASH", "SIM", "TEST",
};
static const uint8_t channels[NX2C_COUNT] = {
	NX2P_PREBOOT, NX2P_PREBOOT, NX2P_PREBOOT, NX2P_RUNTIME, NX2P_RUNTIME, NX2P_RUNTIME, NX2P_RUNTIME, NX2P_SYSIPC,
	NX2P_RUNTIME, NX2P_RUNTIME, NX2P_RUNTIME, NX2P_RUNTIME, NX2P_RUNTIME, NX2P_RUNTIME, NX2P_PREBOOT, NX2P_GPU,
	NX2P_GPU, NX2P_GPU, NX2P_SYSIPC, NX2P_GPU, NX2P_GPU, NX2P_RUNTIME, NX2P_RUNTIME, NX2P_RUNTIME, NX2P_RUNTIME,
	NX2P_CRASH, NX2P_RUNTIME, NX2P_RUNTIME,
};
static const char *const verbs[] = { "DEBUG", "INFO", "WARN", "ERROR", "FATAL" };
static int opened, echo;
static uint64_t ops, below;
static int min_level = NX2D_INFO;

static int in_range(int comp) { return comp >= 0 && comp < NX2C_COUNT ? comp : NX2C_DIAG; }

int nx2diag_open(const struct nx2diag_options *opt, struct nx2diag_previous *prev)
{
	if (prev)
		memset(prev, 0, sizeof(*prev));
	echo = opt->echo_stderr;
	min_level = opt->min_level < 0 ? NX2D_DEBUG : opt->min_level ? opt->min_level : NX2D_INFO;
	int rc = 0;
	if (!nx2p_log_is_open()) {   /* NX2Phone's programs have opened it long before */
		struct nx2p_log_options o = { .root = opt->directory, .stage = opt->app };
		rc = nx2p_log_open(&o);
		opened = !rc;
	}
	if (prev && nx2p_log_unclean()[0]) {
		prev->unclean = 1;
		nx2p_snprintf(prev->session_id, sizeof(prev->session_id), "%s", strrchr(nx2p_log_unclean(), '/') ? strrchr(nx2p_log_unclean(), '/') + 1 : nx2p_log_unclean());
		nx2p_snprintf(prev->report_path, sizeof(prev->report_path), "%s/99_crash_dump.log", nx2p_log_unclean());
	}
	nx2diag_log(NX2D_INFO, NX2C_DIAG, 1000, "%s %s build=%s host=%s", opt->app ? opt->app : "?", opt->version ? opt->version : "?",
		    opt->build_id ? opt->build_id : "?", opt->host_title ? opt->host_title : "?");
	return rc;
}

void nx2diag_close(const char *reason)
{
	nx2diag_log(NX2D_INFO, NX2C_DIAG, 1002, "session end: %s", reason ? reason : "normal");
	if (opened)
		nx2p_log_close(reason);
	opened = 0;
}

const char *nx2diag_session_id(void)
{
	const char *d = nx2p_log_dir(), *s = strrchr(d, '/');
	return s ? s + 1 : d;
}

void nx2diag_log(int level, int comp, int code, const char *fmt, ...)
{
	if (level < min_level) {
		__atomic_fetch_add(&below, 1, __ATOMIC_RELAXED);
		return;
	}
	char text[1600], clean[1600];
	va_list ap;
	va_start(ap, fmt);
	int n = nx2p_snprintf(text, sizeof(text), "[%d] ", code);
	nx2p_vsnprintf(text + n, sizeof(text) - (size_t)n, fmt, ap);
	va_end(ap);
	/* line by line: the cleaning would turn the ends of lines into question marks */
	char *p = text;
	int l = level < 0 ? 0 : level > 4 ? 4 : level, c = in_range(comp);
	do {
		char *e = strchr(p, '\n');
		if (e)
			*e++ = 0;
		nx2diag_sanitize(p, clean, sizeof(clean));
		if (echo)   /* the tests of NX2PC read it: "blk 11051 ..." */
			fprintf(stderr, "%s %d %s\n", comp_names[c], code, clean + (p == text ? strcspn(clean, "]") + 2 : 0));
		nx2p_log(channels[c], l >= NX2D_WARN ? NX2P_K : l == NX2D_INFO ? NX2P_N : NX2P_M, phases[c], verbs[l], "%s", clean);
		p = e;
	} while (p && *p);
}

void nx2diag_flush(int sync)
{
	if (sync)
		nx2p_log_flush();
}

void nx2diag_op(int comp, int code, const char *fmt, ...)
{
	char text[384], clean[384];
	va_list ap;
	va_start(ap, fmt);
	nx2p_vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);
	nx2diag_sanitize(text, clean, sizeof(clean));
	nx2flight(NX2F_OP, 0, (uint64_t)code);
	__atomic_fetch_add(&ops, 1, __ATOMIC_RELAXED);
	int c = in_range(comp);
	nx2p_note("%s %d %s", comp_names[c], code, clean);
	/* what starts and ends things, touches the GPU or maps the first code is on the card before it runs */
	int critical = comp == NX2C_BOOT || comp == NX2C_SHUTDOWN || comp == NX2C_KERNEL || comp == NX2C_NET || comp == NX2C_GFX ||
		       (comp == NX2C_CODE && code >= 4200 && code <= 4210);
	nx2p_log(channels[c], critical ? NX2P_K : NX2P_M, phases[c], "OP", "[%d] %s", code, clean);
}

void nx2diag_crash(const char *reason, const char *detail)
{
	char clean[640];
	nx2diag_sanitize(detail ? detail : "", clean, sizeof(clean));
	nx2p_crash(reason ? reason : "?", NULL, "%s", clean);
}

void nx2diag_emergency(const char *fmt, ...)
{
	char text[384], clean[384];
	va_list ap;
	va_start(ap, fmt);
	nx2p_vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);
	nx2diag_sanitize(text, clean, sizeof(clean));
	nx2p_log(NX2P_RUNTIME, NX2P_K, "SHUTDOWN", "ERROR", "%s", clean);
}

size_t nx2diag_ring_snapshot(char *buf, size_t size) { return nx2p_log_ring(buf, size); }
double nx2diag_uptime(void) { return (double)nx2p_now_ns() / 1e9; }
