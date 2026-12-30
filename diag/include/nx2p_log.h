/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone log - local files only, nothing ever leaves the card.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * One folder per start:  <root>/run-0007-S0-1a2b3c4d/
 *   master.log                    every line of every channel, in order
 *   00_preboot.log                entry, environment, memory, card, checksums
 *   01_runtime_lkl.log            kernel, processes, threads, memory
 *   02_syscalls_ipc.log           failed system calls and ioctls, binder
 *   03_gpu_hwaccel.log            EGL, buffers, composer, presentation
 *   04_android_init_logcat.log    init, dmesg, logcat of the guest
 *   98_blackbox.bin               state of every thread, ten times a second
 *   99_crash_dump.log             crash reports, also written afterwards
 *   05_flight.bin                 every system call, see nx2flight.h
 *   maps.txt, environment.json       memory map, measured values
 * <root>/LATEST.txt names the newest run, <root>/active.run exists while one runs.
 *
 * A line:
 *   [    1.234567] #000042 K main  S0.MEM.LOW4G  RESULT m2.free_total=3221225472 B
 *   seconds since the first instruction, number (no gaps in master.log), class,
 *   thread, phase, verb, text.
 *
 * Classes: what happens before the call returns
 *   K  written and flushed to the card (about 10 ms). Every START/OK/FAIL,
 *      WARN, ERROR and RESULT line.
 *   N  written, not flushed: single events
 *   M  collected, written within 250 ms: masses of lines. If some are lost,
 *      a LOST line says how many.
 *
 * Works from the first instruction on: before nx2p_log_open() lines go into a
 * buffer in RAM (and to the screen, once there is one) and are written first
 * thing when the files are open. No function here allocates memory, needs
 * the C library's locale or thread state, or returns a silent failure:
 * errors of the log itself are counted, shown on the screen and written with
 * the next line that works.
 */
#ifndef NX2P_LOG_H
#define NX2P_LOG_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "nx2p_build.h"

#ifdef __cplusplus
extern "C" {
#endif

/* a result must not be ignored: the build has -Werror=unused-result */
#define NX2P_CHECK __attribute__((warn_unused_result))

enum nx2p_channel { NX2P_PREBOOT = 0, NX2P_RUNTIME, NX2P_SYSIPC, NX2P_GPU, NX2P_GUEST, NX2P_CRASH, NX2P_CHANNELS };
enum nx2p_class { NX2P_K = 0, NX2P_N, NX2P_M };

/* on: nobody waits for the card any more. Lines of all classes go into memory,
 * and the log's own thread writes them, those of class K within 0.2 s. Every line
 * that is written by itself costs the program that causes it 8 ms on the
 * console, sometimes 600, and all others who log at that moment too. Reports of
 * crashes are still on the card before anything else happens. */
void nx2p_log_gather(int on);
/* on: only lines of class K are written, the others are not even put together.
 * For the release, once the phone runs. */
void nx2p_log_quiet(int on);

struct nx2p_log_options {
	const char *root;                 /* folder of all runs; NULL: NX2P_DIAG_ROOT */
	const char *stage;                /* "S0", "S0X": part of the folder's name */
	uint64_t run_cap;                 /* most bytes of text one run may write; 0: 256 MiB */
	void (*screen)(const char *line); /* gets every K line without its number; may be NULL */
};

/* Opens the files and writes what was collected so far. 0, or -1 when no
 * file could be opened: logging goes on in RAM and on the screen. */
int nx2p_log_open(const struct nx2p_log_options *o);
void nx2p_log_screen(void (*screen)(const char *line));
/* Clean end: end line in every file, active.run removed. */
void nx2p_log_close(const char *why);
int nx2p_log_is_open(void);
/* ".../run-0007-S0-1a2b3c4d", "" before open */
const char *nx2p_log_dir(void);
unsigned nx2p_log_run(void);
/* Folder of the run before this one if it did not end with nx2p_log_close(),
 * else "". Old runs are never deleted by the program. */
const char *nx2p_log_unclean(void);

/* verb: "INFO", "WARN", ... ; phase: "S0.MEM.LOW4G" (upper case, dots) */
void nx2p_log(int channel, int cls, const char *phase, const char *verb, const char *fmt, ...)
	__attribute__((format(printf, 5, 6)));
void nx2p_vlog(int channel, int cls, const char *phase, const char *verb, const char *fmt, va_list ap)
	__attribute__((format(printf, 5, 0)));
void nx2p_log_flush(void);            /* everything collected, down to the card */

#define NX2P_INFO(ch, phase, ...)  nx2p_log(ch, NX2P_N, phase, "INFO", __VA_ARGS__)
#define NX2P_WARN(ch, phase, ...)  nx2p_log(ch, NX2P_K, phase, "WARN", __VA_ARGS__)
#define NX2P_ERROR(ch, phase, ...) nx2p_log(ch, NX2P_K, phase, "ERROR", __VA_ARGS__)

/* ---- steps: START with the parameters, then OK or FAIL with the result ----
 *   struct nx2p_step s;
 *   nx2p_begin(&s, NX2P_PREBOOT, "S0.EARLY.FS", "fsInitialize()");
 *   Result rc = fsInitialize();
 *   if (nx2p_end(&s, R_SUCCEEDED(rc), rc, NULL)) ...failed...
 * The START line is on the card before the step runs, so a run that ends
 * inside it names it. nx2p_end returns 0 for ok, -1 for failed. */
struct nx2p_step {
	uint64_t t0;
	const char *phase, *outer;
	int channel;
};
void nx2p_begin(struct nx2p_step *s, int channel, const char *phase, const char *fmt, ...)
	__attribute__((format(printf, 4, 5)));
int nx2p_end(struct nx2p_step *s, int ok, uint64_t ret, const char *fmt, ...)
	__attribute__((format(printf, 4, 5)));

/* ---- black box: what every thread did last ----
 * Costs some stores in RAM; a helper thread writes all of it to the card ten
 * times a second. nx2p_note() also is what the next START/OK line updates. */
void nx2p_thread_name(const char *name);   /* of the calling thread, at most 7 characters are shown */
void nx2p_thread_done(void);               /* before the thread ends */
void nx2p_note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void nx2p_note_call(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t pc);
/* The watched thread says that it is alive. Without that for 5 s the helper
 * thread logs a WARN with the state of all threads. 0: do not watch. */
void nx2p_beat(void);
void nx2p_watch(int on);
/* Called on the log's own thread each time the watchdog says that nothing moves,
 * after 5 s and then once a minute, with the seconds since the last beat. */
void nx2p_on_stall(void (*f)(unsigned seconds));

/* Reads the black box of another run (after it ended without warning): the
 * newest whole snapshot, one line for the head and one per thread. Returns the
 * number of threads, or -1 when no area is whole (then a line says why). */
int nx2p_box_read(const char *path, void (*line)(const char *text, void *arg), void *arg);

/* ---- crash reports ---- */
struct nx2p_regs {
	uint64_t x[31], sp, pc, pstate, far, esr;
	uint32_t desc;                    /* Horizon's exception number, 0 if there is none */
};
/* The full report goes to 99_crash_dump.log, a summary to master.log, both
 * down to the card before it returns. r may be NULL (then the caller's own
 * registers are taken). Usable from an exception handler and with the log's
 * lock held by the thread that crashed. */
void nx2p_crash(const char *cause, const struct nx2p_regs *r, const char *fmt, ...)
	__attribute__((format(printf, 3, 4)));

/* ---- time and text without the C library ---- */
uint64_t nx2p_now_ns(void);               /* since the first instruction */
int nx2p_snprintf(char *out, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int nx2p_vsnprintf(char *out, size_t size, const char *fmt, va_list ap) __attribute__((format(printf, 3, 0)));

struct nx2p_log_stats {
	uint64_t lines, lost, bytes, flushes, write_errors;
	uint32_t last_error;              /* Horizon's result or errno of the last failed write */
	uint32_t early_lines, early_lost; /* before the files were open */
	uint64_t slowest_flush_ns;
};
void nx2p_log_stats(struct nx2p_log_stats *s);
/* the last lines (at most 256, cut to 639 characters), oldest first; returns the length */
size_t nx2p_log_ring(char *out, size_t size);
/* tests: the next n writes fail; every write takes ms longer */
void nx2p_log_inject_failures(int n);
void nx2p_log_inject_delay(int ms);

/* ---- the same lines for a reader that follows along (dev version, bridge/) ----
 * Horizon lets nobody open a file a second time while it is written. From
 * nx2p_log_tee(buf, size) on every line of master.log also goes into this ring,
 * which belongs to the caller; after nx2p_log_tee(NULL, 0) it is not touched
 * any more. Positions count all bytes since then, so a reader sees what it
 * missed. tee_read copies what lies at off or later, whole lines as far as they
 * fit; *from is where that begins (later than off if the ring has moved on),
 * *end where the log ends now. Without a ring it returns 0 and *end is 0. */
void nx2p_log_tee(char *buf, size_t size);
size_t nx2p_log_tee_read(uint64_t off, char *out, size_t size, uint64_t *from, uint64_t *end);

#ifdef __cplusplus
}
#endif
#endif
