/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone probes: small measurements on the console, one function each.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * A probe
 *   - logs every step with nx2p_begin()/nx2p_end() (diag/include/nx2p_log.h);
 *   - gives its measured values with the nx2p_put_* functions: they appear as
 *     RESULT lines and in environment.json, the PC tool reads them;
 *   - gives back everything it took: the runner compares memory, threads,
 *     images and system resource before and after, and logs a difference;
 *   - calls nx2p_beat() at least once a second while it works;
 *   - never waits for the user and never opens a network connection;
 *   - does nothing that could end the game or the system. What might goes
 *     into S0X (probes/crash_*.c), never into S0.
 *
 * It returns 0 when the measurement itself worked, whatever its value is, and
 * -1 when it could not measure (then a FAIL line says why).
 */
#ifndef NX2P_PROBE_H
#define NX2P_PROBE_H

#include <stdint.h>

#include "nx2p_log.h"

#ifdef __cplusplus
extern "C" {
#endif

struct nx2p_probe {
	const char *id;                   /* "M2": the number in the plan */
	const char *phase;                /* "S0.MEM.LOW4G" */
	const char *title;                /* for the screen: German, ASCII only, at most 60 characters */
	int channel;
	int (*run)(void);
};

/* Names: lower case, "<id>.<what>", e.g. "m2.free_total". unit: "B", "ns",
 * "" ... A name is given once per run; a second value replaces the first in
 * environment.json and both stay in the log. */
void nx2p_put_u64(const char *phase, const char *name, uint64_t value, const char *unit);
void nx2p_put_hex(const char *phase, const char *name, uint64_t value);
void nx2p_put_i64(const char *phase, const char *name, int64_t value, const char *unit);
void nx2p_put_str(const char *phase, const char *name, const char *fmt, ...)
	__attribute__((format(printf, 3, 4)));
void nx2p_put_bool(const char *phase, const char *name, int value);

/* What the process uses right now. */
struct nx2p_usage {
	uint64_t mem_used, mem_total, heap_free;  /* bytes */
	uint64_t sysres_used, sysres_total;       /* KSystemResource, bytes */
	int images, threads;                      /* made through nx2host */
};
void nx2p_usage(struct nx2p_usage *u);

/* The lists, each ended by an entry without a run function. A package adds
 * its probes in its own file and never edits another one's list. */
extern const struct nx2p_probe nx2p_probes_env[];     /* WP03: M10 */
extern const struct nx2p_probe nx2p_probes_memory[];  /* WP03: M2, M3 */
extern const struct nx2p_probe nx2p_probes_thread[];  /* WP03: M4 */
extern const struct nx2p_probe nx2p_probes_card[];    /* WP03: M5 */
extern const struct nx2p_probe nx2p_probes_gpu[], nx2p_probes_gpu_share[];     /* WP04: M8; runs last, without a CPU console open */

#ifdef __cplusplus
}
#endif
#endif
