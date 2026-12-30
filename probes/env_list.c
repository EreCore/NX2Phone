/* SPDX-License-Identifier: GPL-2.0-or-later
 * M10 records process and CPU properties and verifies the installed package.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "env_manifest.h"
#include "mem_common.h"
#include "thread_budget.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#ifdef NX2_SWITCH2
#include <kaihen.h>
#include <switch2/memory/heap.h>
#else
#include "mem_proc.h"
#include <unistd.h>
#endif

#define ENV NX2P_STAGE ".ENV"

#ifdef NX2_SWITCH2
extern int __system_argc;
extern char **__system_argv;
extern bool __libnx_hosversion_is_set(void);

static int kaihen_version(void)
{
	struct nx2p_step step;
	Service ro, hen;
	HenStatus status;
	nx2p_begin(&step, NX2P_PREBOOT, ENV, "query kaiHEN protocol version through the loader's RO session");
	const char *call = "kaihenGetRoSession";
	Result rc = kaihenGetRoSession(&ro);
	if (R_SUCCEEDED(rc)) {
		call = "kaihenOpenHomebrewSession";
		rc = kaihenOpenHomebrewSession(&ro, &hen);
	}
	if (R_SUCCEEDED(rc)) {
		call = "henGetStatus";
		rc = henGetStatus(&hen, &status);
		serviceClose(&hen);   /* ro belongs to the loader */
		if (R_SUCCEEDED(rc)) {
			nx2p_put_u64(ENV, "env.kaihen_version", status.protocol_version, "");
			call = "kaiHEN initialization";
			rc = status.initialization_result;
		}
	}
	return nx2p_end(&step, R_SUCCEEDED(rc), rc, "%s", call);
}

static int platform_info(void)
{
	static const struct {
		const char *name;
		InfoType id;
		int hex;
	} fields[] = {
		{ "env.program_id", InfoType_ProgramId, 1 },
		{ "env.mem_total", InfoType_TotalMemorySize, 0 },
		{ "env.mem_used", InfoType_UsedMemorySize, 0 },
		{ "env.sysres_total", InfoType_SystemResourceSizeTotal, 0 },
		{ "env.sysres_used", InfoType_SystemResourceSizeUsed, 0 },
		{ "env.region.aslr.base", InfoType_AslrRegionAddress, 1 },
		{ "env.region.aslr.size", InfoType_AslrRegionSize, 0 },
		{ "env.region.alias.base", InfoType_AliasRegionAddress, 1 },
		{ "env.region.alias.size", InfoType_AliasRegionSize, 0 },
		{ "env.region.heap.base", InfoType_HeapRegionAddress, 1 },
		{ "env.region.heap.size", InfoType_HeapRegionSize, 0 },
		{ "env.region.stack.base", InfoType_StackRegionAddress, 1 },
		{ "env.region.stack.size", InfoType_StackRegionSize, 0 },
		{ "env.region.shadow_stack.base", InfoType_ShadowStackRegionAddress, 1 },
		{ "env.region.shadow_stack.size", InfoType_ShadowStackRegionSize, 0 },
		{ "env.address_space", InfoType_AddressSpaceSize, 0 },
		{ "env.core_mask", InfoType_CoreMask, 1 },
		{ "env.priorities", InfoType_PriorityMask, 1 },
	};
	int bad = 0;
	for (size_t i = 0; i < MEM_LEN(fields); i++) {
		if (mem_exit_wanted())
			return -1;
		u64 v;
		Result rc = svcGetInfo(&v, fields[i].id, CUR_PROCESS_HANDLE, 0);
		if (R_FAILED(rc)) {
			int optional = fields[i].id >= InfoType_AddressSpaceSize && hosversionBefore(23, 0, 0);
			nx2p_log(NX2P_PREBOOT, NX2P_K, ENV, optional ? "SKIP" : "FAIL",
				 "%s svcGetInfo(%u) rc=%#x", fields[i].name, (unsigned)fields[i].id, rc);
			bad |= !optional;
			continue;
		}
		if (fields[i].hex)
			nx2p_put_hex(ENV, fields[i].name, v);
		else
			nx2p_put_u64(ENV, fields[i].name, v, "B");
		if (fields[i].id == InfoType_CoreMask)
			nx2p_put_u64(ENV, "env.cores", __builtin_popcountll(v), "");
	}
	u64 permitted;
	Result rc = svcGetInfo(&permitted, InfoType_IsSvcPermitted, CUR_PROCESS_HANDLE, 0x36);
	if (R_FAILED(rc)) {
		/* Some kernels accept only a handle-less query about the caller. */
		NX2P_WARN(NX2P_PREBOOT, ENV, "svcGetInfo(26, self, 0x36) rc=%#x, trying no handle", rc);
		rc = svcGetInfo(&permitted, InfoType_IsSvcPermitted, INVALID_HANDLE, 0x36);
	}
	if (R_SUCCEEDED(rc))
		nx2p_put_bool(ENV, "env.svc36_permitted", permitted != 0);
	else {
		nx2p_log(NX2P_PREBOOT, NX2P_K, ENV, "FAIL", "svcGetInfo(26, 0, 0x36) rc=%#x", rc);
		bad = 1;
	}
	nx2p_put_u64(ENV, "env.heap_total", heapGetTotalSize(), "B");
	nx2p_put_u64(ENV, "env.heap_free", heapGetFreeSize(), "B");
	if (__libnx_hosversion_is_set()) {
		u32 v = hosversionGet();
		nx2p_put_str(ENV, "env.horizon_version", "%u.%u.%u", HOSVER_MAJOR(v), HOSVER_MINOR(v), HOSVER_MICRO(v));
	} else {
		mem_skip(NX2P_PREBOOT, ENV, "env.horizon_version unavailable at startup");
	}
	const char *loader = envGetLoaderInfo();
	if (loader && envGetLoaderInfoSize()) {
		size_t len = envGetLoaderInfoSize();
		if (len > 159)
			NX2P_WARN(NX2P_PREBOOT, ENV, "loader field limited to 159 bytes, supplied=%zu", len);
		nx2p_put_str(ENV, "env.loader", "%.*s", (int)(len > 159 ? 159 : len), loader);
	} else {
		mem_skip(NX2P_PREBOOT, ENV, "env.loader missing from loader configuration");
	}
	nx2p_put_i64(ENV, "env.applet_type", appletGetAppletType(), "");
	AppletOperationMode mode = appletGetOperationMode();
	if (mode == AppletOperationMode_Console || mode == AppletOperationMode_Handheld)
		nx2p_put_str(ENV, "env.operation_mode", "%s", mode == AppletOperationMode_Console ? "docked" : "handheld");
	else {
		nx2p_log(NX2P_PREBOOT, NX2P_K, ENV, "FAIL", "unknown operation mode %u", (unsigned)mode);
		bad = 1;
	}
	if (mem_exit_wanted())
		return -1;
	return kaihen_version() || bad ? -1 : 0;
}
#else
struct proc_regions {
	int stack, heap;
};

static int linux_region(uint64_t begin, uint64_t end, const char *perms, const char *name, void *arg)
{
	struct proc_regions *seen = arg;
	if (!strcmp(name, "[heap]") && !seen->heap) {
		nx2p_put_hex(ENV, "env.region.heap.base", begin);
		nx2p_put_u64(ENV, "env.region.heap.size", end - begin, "B");
		seen->heap = 1;
	} else if (!strcmp(name, "[stack]") && !seen->stack) {
		nx2p_put_hex(ENV, "env.region.stack.base", begin);
		nx2p_put_u64(ENV, "env.region.stack.size", end - begin, "B");
		seen->stack = 1;
	}
	return 0;
}

static int platform_info(void)
{
	const struct nx2h_info *info = nx2h_info();
	struct nx2h_stats st;
	nx2h_stats(&st);
	NX2P_INFO(NX2P_PREBOOT, ENV, "source: nx2host profile %s, live budget and resource counters", info->profile);
	if (!info->mem_total || st.mem_free > info->mem_total) {
		nx2p_log(NX2P_PREBOOT, NX2P_K, ENV, "FAIL", "simulator resource counters unavailable");
		return -1;
	}
	nx2p_put_str(ENV, "env.program_id", "%s", info->host_title);
	nx2p_put_u64(ENV, "env.mem_total", info->mem_total, "B");
	nx2p_put_u64(ENV, "env.mem_used", info->mem_total - st.mem_free, "B");
	nx2p_put_u64(ENV, "env.sysres_total", info->sysres_total, "B");
	nx2p_put_u64(ENV, "env.sysres_used", st.sysres_used, "B");
	nx2p_put_u64(ENV, "env.heap_total", info->mem_avail_at_start, "B");
	nx2p_put_u64(ENV, "env.heap_free", st.mem_free, "B");
	nx2p_put_u64(ENV, "env.cores", info->cores, "");
	nx2p_put_hex(ENV, "env.region.alias.base", info->data_lo);
	nx2p_put_u64(ENV, "env.region.alias.size", info->data_hi - info->data_lo, "B");
	mem_skip(NX2P_PREBOOT, ENV, "Linux has no Horizon version, applet, operation mode, hbloader or kaiHEN session");
	mem_skip(NX2P_PREBOOT, ENV, "no Horizon ASLR, shadow stack, address space or priority and SVC masks");
	struct proc_regions seen = { 0 };
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_PREBOOT, ENV, "Linux heap and main stack from /proc/self/maps");
	int rc = mem_proc_maps(UINT64_MAX, linux_region, &seen);
	if (!rc && !seen.heap)
		mem_skip(NX2P_PREBOOT, ENV, "no [heap] entry in /proc/self/maps");
	if (!rc && !seen.stack)
		mem_skip(NX2P_PREBOOT, ENV, "no [stack] entry in /proc/self/maps");
	return nx2p_end(&s, !rc, rc, "/proc/self/maps");
}
#endif

static int clock_utc(void)
{
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_PREBOOT, ENV, "read UTC wall clock");
#ifdef NX2_SWITCH2
	u64 raw;
	Result rc = timeGetCurrentTime(TimeType_UserSystemClock, &raw);
	if (R_FAILED(rc))
		return nx2p_end(&s, 0, rc, "timeGetCurrentTime");
	time_t now = (time_t)raw;
#else
	time_t now = time(NULL);
	if (now == (time_t)-1)
		return nx2p_end(&s, 0, errno, "time");
#endif
	struct tm tm;
	if (!gmtime_r(&now, &tm))
		return nx2p_end(&s, 0, errno, "gmtime_r");
	nx2p_put_str(ENV, "env.clock", "%04d-%02d-%02dT%02d:%02d:%02dZ", tm.tm_year + 1900, tm.tm_mon + 1,
		     tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
	return nx2p_end(&s, 1, 0, NULL);
}

static int cpu_info(void)
{
#ifdef __aarch64__
	struct nx2p_step s;
	uint64_t v;
	nx2p_begin(&s, NX2P_PREBOOT, ENV ".CTR", "mrs CTR_EL0");
	__asm__ volatile("mrs %0, ctr_el0" : "=r"(v) :: "memory");
	if (nx2p_end(&s, 1, v, NULL))
		return -1;
	nx2p_put_hex(ENV, "env.ctr_el0", v);
	if (mem_exit_wanted())
		return -1;
	nx2p_begin(&s, NX2P_PREBOOT, ENV ".DCZID", "mrs DCZID_EL0");
	__asm__ volatile("mrs %0, dczid_el0" : "=r"(v) :: "memory");
	if (nx2p_end(&s, 1, v, NULL))
		return -1;
	nx2p_put_hex(ENV, "env.dczid_el0", v);
	__asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
	nx2p_put_u64(ENV, "env.cntfrq", v, "Hz");
#else
	mem_skip(NX2P_PREBOOT, ENV, "CTR_EL0, DCZID_EL0 and CNTFRQ_EL0 need AArch64");
#endif
	return 0;
}

static void file_result(unsigned line, const char *name, const char *status, int error)
{
	if (status) {
		char key[sizeof("env.file.") + 1024];
		int n = nx2p_snprintf(key, sizeof(key), "env.file.%s", name);
		if (n >= 48)
			NX2P_WARN(NX2P_PREBOOT, ENV, "runner truncates JSON keys beyond 47 bytes: %s", key);
		nx2p_put_str(ENV, key, "%s", status);
	}
	if (error)
		nx2p_log(NX2P_PREBOOT, NX2P_K, ENV, "FAIL", "manifest line %u, %s: %s rc=%d", line, name,
			 status ? status : "invalid record or I/O error", error);
}

static int files(void)
{
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_PREBOOT, ENV ".FILES", "check manifest.sha256 beside the executable");
#ifdef NX2_SWITCH2
	const char *path = __system_argc > 0 && __system_argv ? __system_argv[0] : NULL;
	if (!path || !*path)
		return nx2p_end(&s, 0, EINVAL, "argv[0] unavailable");
#else
	char path[4096];
	ssize_t n = readlink("/proc/self/exe", path, sizeof(path));
	if (n < 0 || (size_t)n == sizeof(path))
		return nx2p_end(&s, 0, n < 0 ? errno : ENAMETOOLONG, "readlink /proc/self/exe");
	path[n] = 0;
#endif
	int rc = env_check_manifest(path, mem_exit_wanted, file_result);
	return nx2p_end(&s, !rc, rc, "manifest.sha256 beside %s: %s", path, rc ? strerror(rc) : "verified");
}

static int environment(void)
{
	int bad = platform_info();
	if (mem_exit_wanted())
		return -1;
	uint64_t left;
	int rc = thread_free_count(&left);
	if (rc) {
		nx2p_log(NX2P_PREBOOT, NX2P_K, ENV, "FAIL", "free thread query rc=%d", rc);
		bad = 1;
	} else {
		nx2p_put_u64(ENV, "env.free_threads", left, "");
	}
	bad |= clock_utc();
	if (!mem_exit_wanted())
		bad |= cpu_info();
	if (!mem_exit_wanted())
		bad |= files();
	return bad || mem_exit_wanted() ? -1 : 0;
}

const struct nx2p_probe nx2p_probes_env[] = {
	{ "M10", ENV, "Environment and checksums", NX2P_PREBOOT, environment },
	{ 0 },
};
