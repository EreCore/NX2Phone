/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone stage 0 - the tests of S0X, each a few lines of exactly one fault.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * While they run no image is mapped through ldr:ro and no GPU session is open:
 * NX2PC once left both behind in a dead process, and the next start of kaiHEN
 * froze the console (its session 47).
 */
#include "crash_tests.h"

#include <string.h>

#include "early.h"
#include "nx2host.h"
#include "nx2p_log.h"
#ifdef NX2_SWITCH2
#include <switch.h>
#endif

#define PH(x) NX2P_STAGE "." x

const char *nx2p_fate_name(enum nx2p_fate f)
{
	static const char *const n[] = { "open", "started", "killed", "delivered", "returned", "reported", "skipped" };
	return n[f];
}

/* how often Horizon has entered our exception code (early/entry.s) */
uint64_t nx2p_exception_count(void)
{
#ifdef NX2_SWITCH2
	return __atomic_load_n(&nx2p_exceptions[0], __ATOMIC_ACQUIRE);
#else
	return 0;
#endif
}

/* Lines of class N right before the end: how many are there afterwards says
 * whether written but not flushed data survives a killed process. */
static void series(void)
{
	for (int i = 1; i <= 200; i++)
		nx2p_log(NX2P_RUNTIME, NX2P_N, PH("CRASH.SERIES"), "SERIES", "%d of 200", i);
}

/* If one of these returns, the fault did not happen: that is a finding too. */
static enum nx2p_fate no_fault(const char *what)
{
	nx2p_log(NX2P_CRASH, NX2P_K, PH("CRASH"), "WARN", "%s: no fault, the program just goes on", what);
	return NX2P_RETURNED;
}

static enum nx2p_fate null_read(void)
{
	series();
	volatile uint32_t v = *(const volatile uint32_t *)(uintptr_t)0;
	(void)v;
	return no_fault("read of address 0");
}

static const uint32_t constant[4] = { 1, 2, 3, 4 };
static enum nx2p_fate rodata_write(void)
{
	/* our own read-only segment, mapped by the loader like the code. Horizon
	 * is said to treat faults on it differently from others. */
	volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)constant;
	__asm__ volatile("" : "+r"(p));
	*p = 5;
	return no_fault("write to read-only data");
}

static enum nx2p_fate undefined(void)
{
#ifdef __aarch64__
	__asm__ volatile("udf #0");
#else
	__asm__ volatile("ud2");
#endif
	return no_fault("undefined instruction");
}

static enum nx2p_fate exec_data(void)
{
	static uint32_t code[4] __attribute__((aligned(64))) = { 0xd65f03c0, 0xd65f03c0, 0xd65f03c0, 0xd65f03c0 };   /* ret */
	void (*volatile fn)(void) = (void (*)(void))(uintptr_t)code;
	fn();
	return no_fault("jump into data");
}

/* faults on a thread of its own: main waits for it */
static void victim_null(void *arg)
{
	(void)arg;
	nx2p_thread_name("victim");
	nx2p_note("about to read address 0");
	volatile uint32_t v = *(const volatile uint32_t *)(uintptr_t)0;
	(void)v;
	nx2p_thread_done();
}
static int __attribute__((noinline)) dig(int n)
{
	volatile char b[1024];
	b[0] = (char)n;
	b[1023] = (char)(n >> 1);
	return n > (1 << 20) ? b[0] : dig(n + 1) + b[1023];
}
static void victim_stack(void *arg)
{
	(void)arg;
	nx2p_thread_name("victim");
	nx2p_note("about to overflow a stack of 64 KiB");
	(void)dig(0);
	nx2p_thread_done();
}
static enum nx2p_fate on_thread(void (*fn)(void *), const char *what)
{
	nx2h_thread_t t;
	uint64_t before = nx2p_exception_count();
	int rc = nx2h_thread_create(&t, fn, NULL, NULL, 65536, -1);
	if (rc) {
		nx2p_log(NX2P_CRASH, NX2P_K, PH("CRASH"), "FAIL", "%s: no thread (%s)", what, nx2h_strerror(rc));
		return NX2P_RETURNED;
	}
	nx2h_thread_join(t);
	/* join came back: either there was no fault, or the handler ended only that thread */
	if (nx2p_exception_count() != before)
		return NX2P_DELIVERED;
	return no_fault(what);
}
static enum nx2p_fate other_thread(void) { return on_thread(victim_null, "read of address 0 on another thread"); }
static enum nx2p_fate stack_overflow(void) { return on_thread(victim_stack, "stack overflow"); }

static enum nx2p_fate hang(void)
{
	/* the watchdog must report after 5 s and name this step */
	uint64_t end = nx2h_monotonic_ns() + 7000000000ULL;
	while (nx2h_monotonic_ns() < end)
		__asm__ volatile("" ::: "memory");
	nx2p_beat();
	return NX2P_RETURNED;
}

#ifdef NX2_SWITCH2
Result __real_svcBreak(u32 reason, uintptr_t address, uintptr_t size);
static enum nx2p_fate break_real(void)
{
	/* past our own hook: what the kernel does with it, and Horizon's report */
	__real_svcBreak(BreakReason_Panic, 0, 0);
	return no_fault("svcBreak");
}
static enum nx2p_fate abort_library(void)
{
	diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_BadInput));   /* our hook reports and comes back to main */
	return no_fault("abort of the library");
}

static volatile u32 spin_stop, spin_count;
static void spinner(void *arg)
{
	(void)arg;
	nx2p_thread_name("spinner");
	while (!spin_stop)
		spin_count++;
	nx2p_thread_done();
}
/* M7: stop another thread and read its registers - for the report of a hang */
static enum nx2p_fate svc_pause(void)
{
	static Thread t;
	struct nx2p_step s;
	spin_stop = spin_count = 0;
	Result rc = threadCreate(&t, spinner, NULL, NULL, 0x4000, 0x2C, -2);
	if (R_FAILED(rc) || R_FAILED(rc = threadStart(&t))) {
		nx2p_log(NX2P_CRASH, NX2P_K, PH("CRASH.PAUSE"), "FAIL", "no thread: %#x", rc);
		return NX2P_RETURNED;
	}
	svcSleepThread(20000000);
	nx2p_begin(&s, NX2P_CRASH, PH("CRASH.PAUSE"), "svcSetThreadActivity(0x32, paused)");
	rc = svcSetThreadActivity(t.handle, ThreadActivity_Paused);
	int paused = nx2p_end(&s, R_SUCCEEDED(rc), rc, NULL) == 0;
	u32 a = spin_count;
	svcSleepThread(20000000);
	u32 b = spin_count;
	static ThreadContext c;
	nx2p_begin(&s, NX2P_CRASH, PH("CRASH.CONTEXT"), "svcGetThreadContext3(0x33)");
	Result crc = svcGetThreadContext3(&c, t.handle);
	(void)nx2p_end(&s, R_SUCCEEDED(crc), crc, "pc=%#llx lr=%#llx sp=%#llx, inside our thread: %s", (unsigned long long)c.pc.x,
		       (unsigned long long)c.lr, (unsigned long long)c.sp, c.pc.x >= (u64)spinner && c.pc.x < (u64)spinner + 512 ? "yes" : "no");
	nx2p_log(NX2P_CRASH, NX2P_K, PH("CRASH.PAUSE"), "RESULT", "m7.pause_ok=%s", paused && a == b ? "true" : "false");
	nx2p_log(NX2P_CRASH, NX2P_K, PH("CRASH.PAUSE"), "RESULT", "m7.context_ok=%s", R_SUCCEEDED(crc) ? "true" : "false");
	if (paused)
		svcSetThreadActivity(t.handle, ThreadActivity_Runnable);
	spin_stop = 1;
	threadWaitForExit(&t);
	threadClose(&t);
	return NX2P_RETURNED;
}
/* M6: memory outside the heap */
static enum nx2p_fate svc_physmem(void)
{
	struct nx2p_step s;
	u64 base = 0, size = 0;
	svcGetInfo(&base, InfoType_AliasRegionAddress, CUR_PROCESS_HANDLE, 0);
	svcGetInfo(&size, InfoType_AliasRegionSize, CUR_PROCESS_HANDLE, 0);
	/* the middle of the region, 2 MiB aligned, if it is free */
	u64 at = (base + size / 2 + 0x1fffff) & ~0x1fffffULL;
	MemoryInfo m = { 0 };
	u32 page;
	Result rc = svcQueryMemory(&m, &page, at);
	if (R_FAILED(rc) || (m.type & MemState_Type) != MemType_Unmapped || m.addr + m.size < at + 0x200000) {
		nx2p_log(NX2P_CRASH, NX2P_K, PH("CRASH.PHYSMEM"), "FAIL", "no free 2 MiB at %#llx (type %#x, %#x)", (unsigned long long)at, m.type, rc);
		return NX2P_RETURNED;
	}
	nx2p_begin(&s, NX2P_CRASH, PH("CRASH.PHYSMEM"), "svcMapPhysicalMemory(0x2c, %#llx, 2 MiB)", (unsigned long long)at);
	rc = svcMapPhysicalMemory((void *)at, 0x200000);
	int ok = nx2p_end(&s, R_SUCCEEDED(rc), rc, NULL) == 0;
	if (ok) {
		*(volatile u64 *)at = 0x1122334455667788ULL;
		ok = *(volatile u64 *)at == 0x1122334455667788ULL;
		nx2p_begin(&s, NX2P_CRASH, PH("CRASH.PHYSMEM"), "svcUnmapPhysicalMemory(0x2d)");
		rc = svcUnmapPhysicalMemory((void *)at, 0x200000);
		(void)nx2p_end(&s, R_SUCCEEDED(rc), rc, NULL);
	}
	nx2p_log(NX2P_CRASH, NX2P_K, PH("CRASH.PHYSMEM"), "RESULT", "m6.physmem_ok=%s", ok ? "true" : "false");
	return NX2P_RETURNED;
}
#else
#include <stdlib.h>
static enum nx2p_fate break_real(void) { abort(); }
static enum nx2p_fate abort_library(void)
{
	nx2p_crash("test", NULL, "a report from the PC");
	return NX2P_REPORTED;
}
static enum nx2p_fate not_here(void)
{
	nx2p_log(NX2P_CRASH, NX2P_K, PH("CRASH"), "SKIP", "this call exists on the console only");
	return NX2P_SKIPPED;
}
#define svc_pause not_here
#define svc_physmem not_here
#endif

/* The order is the order of asking: the first ones decide most. */
const struct nx2p_crash_test nx2p_crash_tests[] = {
	{ "null_read", "Read from address 0", 1, 1, null_read },
	{ "rodata_write", "Write to read-only data", 1, 1, rodata_write },
	{ "svc_pause", "Stop another thread and read it", 1, 0, svc_pause },
	{ "svc_physmem", "Memory outside of the heap", 1, 0, svc_physmem },
	{ "abort", "Ended by the library", 1, 0, abort_library },
	{ "hang", "Hang, 7 seconds", 1, 0, hang },
	{ "break", "Ended by the system (svcBreak)", 1, 1, break_real },
	{ "undefined", "Invalid instruction", 0, 1, undefined },
	{ "exec_data", "Jump into data", 0, 1, exec_data },
	{ "stack_overflow", "Stack overflow", 0, 1, stack_overflow },
	{ "other_thread", "Fault in a second thread", 0, 1, other_thread },
};
const int nx2p_crash_test_count = sizeof(nx2p_crash_tests) / sizeof(nx2p_crash_tests[0]);
