/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone - libounce's start-up, step by step on record.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * __libnx_init and __appInit are weak in libounce. These do the same calls;
 * the one difference is the order in __appInit: the card comes first, so that
 * everything after it is on record there. Until then the lines wait in RAM.
 * If the program ends before the card is mounted there can be no file: then
 * no new run folder appears, and that is the finding.
 */
#include <switch.h>

#include "early.h"
#include "nx2p_log.h"
#include "nx2p_commit.h"

#define PH(x) NX2P_STAGE "." x

/* libounce's internal start-up functions (runtime/init.c, newlib.c, ...) */
void __appInit(void);
void newlibSetup(void);
void virtmemSetup(void);
void __libnx_initheap(void);
void __libnx_init_thread(void);
void argvSetup(void);
void __libnx_init_time(void);
void __libnx_init_cwd(void);
bool __libnx_hosversion_is_set(void);
void __libc_init_array(void);
extern void _mallocInitialize(void) __attribute__((weak));
extern void __nx_win_init(void) __attribute__((weak));
extern void userAppInit(void) __attribute__((weak));
extern u32 __nx_applet_type;
extern char *fake_heap_start, *fake_heap_end;
void nx2p_plat_time_ready(void);

int nx2p_card_ok;

/* a call without a result: OK means that it came back */
#define STEP(phase, call) do { \
	struct nx2p_step s_; \
	nx2p_begin(&s_, NX2P_PREBOOT, PH(phase), #call); \
	call; \
	(void)nx2p_end(&s_, 1, 0, NULL); \
} while (0)

/* a call with a Result; the value of the whole is that Result */
#define STEP_RC(phase, call) ({ \
	struct nx2p_step s_; \
	nx2p_begin(&s_, NX2P_PREBOOT, PH(phase), #call); \
	Result rc_ = call; \
	(void)nx2p_end(&s_, R_SUCCEEDED(rc_), rc_, "module=%u description=%u", R_MODULE(rc_), R_DESCRIPTION(rc_)); \
	rc_; \
})

static u64 info(u32 id)
{
	u64 v = 0;
	svcGetInfo(&v, id, CUR_PROCESS_HANDLE, 0);
	return v;
}

void __libnx_init(void *ctx, Handle main_thread, void *saved_lr)
{
	nx2p_thread_name("main");
	nx2p_log(NX2P_PREBOOT, NX2P_K, PH("EARLY.ENTRY"), "INFO", "%s %s | " NX2P_CREDIT, NX2P_NAME, NX2P_BUILD_ID);
	nx2p_log(NX2P_PREBOOT, NX2P_K, PH("EARLY.ENTRY"), "INFO",
		 "x0=%#llx x1=%#llx lr=%#llx sp=%#llx fp=%#llx x18=%#llx base=%#llx tls=%#llx tpidr=%#llx",
		 (unsigned long long)nx2p_entry.x0, (unsigned long long)nx2p_entry.x1, (unsigned long long)nx2p_entry.x30,
		 (unsigned long long)nx2p_entry.sp, (unsigned long long)nx2p_entry.x29, (unsigned long long)nx2p_entry.x18,
		 (unsigned long long)nx2p_entry.base, (unsigned long long)nx2p_entry.tpidrro, (unsigned long long)nx2p_entry.tpidr);
	nx2p_log(NX2P_PREBOOT, NX2P_K, PH("EARLY.ENTRY"), "INFO", "cntfrq_el0=%llu Hz, source of %s",
		 (unsigned long long)nx2p_entry.cntfrq, NX2P_BUILD_TIME);
	nx2p_log(NX2P_PREBOOT, NX2P_K, PH("EARLY.ENTRY"), "INFO",
		 "program=%016llx memory=%llu/%llu MiB sysres=%llu/%llu KiB cores=%#llx priorities=%#llx",
		 (unsigned long long)info(InfoType_ProgramId), (unsigned long long)(info(InfoType_UsedMemorySize) >> 20),
		 (unsigned long long)(info(InfoType_TotalMemorySize) >> 20), (unsigned long long)(info(InfoType_SystemResourceSizeUsed) >> 10),
		 (unsigned long long)(info(InfoType_SystemResourceSizeTotal) >> 10), (unsigned long long)info(InfoType_CoreMask),
		 (unsigned long long)info(InfoType_PriorityMask));
	STEP("EARLY.ENV", envSetup(ctx, main_thread, (LoaderReturnFn)saved_lr));
	nx2p_log(NX2P_PREBOOT, NX2P_K, PH("EARLY.ENV"), "INFO", "loader=%.*s heap_override=%d addr=%p size=%#llx nso=%d argv=%d next_load=%d",
		 envGetLoaderInfo() ? (int)envGetLoaderInfoSize() : 1, envGetLoaderInfo() ? envGetLoaderInfo() : "-", envHasHeapOverride(),
		 envHasHeapOverride() ? envGetHeapOverrideAddr() : NULL,
		 (unsigned long long)(envHasHeapOverride() ? envGetHeapOverrideSize() : 0), envIsNso(), envHasArgv(), envHasNextLoad());
	STEP("EARLY.NEWLIB", newlibSetup());
	STEP("EARLY.VIRTMEM", virtmemSetup());
	STEP("EARLY.HEAP", __libnx_initheap());
	nx2p_log(NX2P_PREBOOT, NX2P_K, PH("EARLY.HEAP"), "INFO", "heap %p-%p (%llu MiB)", (void *)fake_heap_start, (void *)fake_heap_end,
		 (unsigned long long)((fake_heap_end - fake_heap_start) >> 20));
	STEP("EARLY.THREAD", __libnx_init_thread());
	STEP("EARLY.ARGV", argvSetup());
	if (_mallocInitialize)
		STEP("EARLY.MALLOC", _mallocInitialize());
	__appInit();
	STEP("EARLY.CTORS", __libc_init_array());
}

/* libounce ends the program here with svcBreak. So does this, after the line
 * is on the card: what follows needs the service. */
static void NX_NORETURN give_up(const char *what, u32 error)
{
	NX2P_ERROR(NX2P_PREBOOT, PH("EARLY"), "%s is needed, the program ends here", what);
	nx2p_log_flush();
	diagAbortWithResult(MAKERESULT(Module_Libnx, error));
}

void __appInit(void)
{
	if (R_FAILED(STEP_RC("INIT.SM", smInitialize())))
		give_up("sm", LibnxError_InitFail_SM);
	if (!__libnx_hosversion_is_set() && R_SUCCEEDED(STEP_RC("INIT.SETSYS", setsysInitialize()))) {
		SetSysFirmwareVersion fw;
		if (R_SUCCEEDED(STEP_RC("INIT.FIRMWARE", setsysGetFirmwareVersion(&fw))))
			hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro));
		setsysExit();
	}
	if (R_FAILED(STEP_RC("INIT.FS", fsInitialize())))
		give_up("fs", LibnxError_InitFail_FS);
	nx2p_card_ok = R_SUCCEEDED(STEP_RC("INIT.CARD", fsdevMountSdmc()));
	static const struct nx2p_log_options o = { .stage = NX2P_STAGE };
	if (nx2p_card_ok && nx2p_log_open(&o))
		nx2p_card_ok = 0;
	/* from here on every line is on the card before the next step runs */
	if (R_FAILED(STEP_RC("INIT.APPLET", appletInitialize())))
		give_up("applet", LibnxError_InitFail_AM);
	if (__nx_applet_type != (u32)AppletType_None && R_FAILED(STEP_RC("INIT.HID", hidInitialize())))
		give_up("hid", LibnxError_InitFail_HID);
	if (R_FAILED(STEP_RC("INIT.TIME", timeInitialize())))
		give_up("time", LibnxError_InitFail_Time);
	STEP("INIT.CLOCK", __libnx_init_time());
	nx2p_plat_time_ready();
	STEP("INIT.CWD", __libnx_init_cwd());
	if (__nx_win_init)
		STEP("INIT.WINDOW", __nx_win_init());
	if (userAppInit)
		STEP("INIT.USER", userAppInit());
}
