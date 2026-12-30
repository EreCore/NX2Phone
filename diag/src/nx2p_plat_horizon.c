/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone log on the Switch 2. Files are used through Horizon's own file
 * calls: one call writes and flushes, and nothing of newlib is needed, which
 * may not be set up yet or may be what crashed.
 * Project maintainer: EreCore (Dean Schroeder) */
#include "nx2p_plat.h"
#include "nx2p_log.h"

#include <string.h>

/* early/crt0.s: the counter at the first instruction */
__attribute__((weak, section(".data"))) uint64_t nx2p_first_tick = 0;

uint64_t plat_now_ns(void) { return armTicksToNs(armGetSystemTick()); }
uint64_t plat_first_ns(void) { return nx2p_first_tick ? armTicksToNs(nx2p_first_tick) : 0; }
void plat_sleep_ns(uint64_t ns) { svcSleepThread((s64)ns); }
uint64_t plat_thread_key(void) { return (uint64_t)(uintptr_t)armGetTls(); }

static volatile int time_ready;
void nx2p_plat_time_ready(void) { time_ready = 1; }   /* early/init.c, after timeInitialize */
int64_t plat_wall(void)
{
	u64 t = 0;
	return time_ready && R_SUCCEEDED(timeGetCurrentTime(TimeType_UserSystemClock, &t)) ? (int64_t)t : 0;
}

/* Horizon reads FS_MAX_PATH bytes from the pointer, whatever the text's length */
static FsFileSystem *card(const char *path, char out[FS_MAX_PATH])
{
	const char *c = path;
	while (*c && *c != ':')
		c++;
	c = *c ? c + 1 : path;
	memset(out, 0, FS_MAX_PATH);
	for (int i = 0; c[i] && i < FS_MAX_PATH - 1; i++)
		out[i] = c[i];
	return fsdevGetDeviceFileSystem("sdmc");
}
#define NO_CARD MAKERESULT(Module_Libnx, LibnxError_NotInitialized)

uint32_t plat_open(struct plat_file *f, const char *path)
{
	char p[FS_MAX_PATH];
	FsFileSystem *fs = card(path, p);
	if (!fs)
		return NO_CARD;
	f->open = 0;
	fsFsDeleteFile(fs, p);   /* fails if there is none, which is the usual case */
	Result rc = fsFsCreateFile(fs, p, 0, 0);
	if (R_SUCCEEDED(rc))
		rc = fsFsOpenFile(fs, p, FsOpenMode_Write | FsOpenMode_Append, &f->f);
	f->open = R_SUCCEEDED(rc);
	return rc;
}

uint32_t plat_open_end(struct plat_file *f, const char *path, uint64_t *size)
{
	char p[FS_MAX_PATH];
	FsFileSystem *fs = card(path, p);
	if (!fs)
		return NO_CARD;
	Result rc = fsFsOpenFile(fs, p, FsOpenMode_Read | FsOpenMode_Write | FsOpenMode_Append, &f->f);
	f->open = R_SUCCEEDED(rc);
	s64 n = 0;
	if (R_SUCCEEDED(rc))
		rc = fsFileGetSize(&f->f, &n);
	*size = (uint64_t)n;
	return rc;
}

uint32_t plat_write(struct plat_file *f, uint64_t off, const void *p, size_t n, int flush)
{
	return fsFileWrite(&f->f, (s64)off, p, n, flush ? FsWriteOption_Flush : FsWriteOption_None);
}

uint32_t plat_flush(struct plat_file *f) { return fsFileFlush(&f->f); }

void plat_close(struct plat_file *f)
{
	if (f->open)
		fsFileClose(&f->f);
	f->open = 0;
}

uint32_t plat_read(const char *path, uint64_t off, void *b, size_t n, size_t *got)
{
	char p[FS_MAX_PATH];
	*got = 0;
	FsFileSystem *fs = card(path, p);
	if (!fs)
		return NO_CARD;
	FsFile f;
	Result rc = fsFsOpenFile(fs, p, FsOpenMode_Read, &f);
	if (R_FAILED(rc))
		return rc;
	u64 r = 0;
	rc = fsFileRead(&f, (s64)off, b, n, FsReadOption_None, &r);
	*got = r;
	fsFileClose(&f);
	return rc;
}

uint32_t plat_mkdir(const char *path)
{
	char p[FS_MAX_PATH];
	FsFileSystem *fs = card(path, p);
	if (!fs)
		return NO_CARD;
	FsDirEntryType t;
	if (R_SUCCEEDED(fsFsGetEntryType(fs, p, &t)) && t == FsDirEntryType_Dir)
		return 0;
	return fsFsCreateDirectory(fs, p);
}

uint32_t plat_remove(const char *path)
{
	char p[FS_MAX_PATH];
	FsFileSystem *fs = card(path, p);
	return fs ? fsFsDeleteFile(fs, p) : NO_CARD;
}

uint32_t plat_list(const char *path, int (*fn)(const char *name, void *arg), void *arg)
{
	char p[FS_MAX_PATH];
	FsFileSystem *fs = card(path, p);
	if (!fs)
		return NO_CARD;
	FsDir d;
	Result rc = fsFsOpenDirectory(fs, p, FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles | FsDirOpenMode_NoFileSize, &d);
	if (R_FAILED(rc))
		return rc;
	static FsDirectoryEntry e[8];   /* one caller at a time: the log opens under its lock */
	s64 n = 0;
	int stop = 0;
	while (!stop && R_SUCCEEDED(rc = fsDirRead(&d, &n, sizeof(e) / sizeof(e[0]), e)) && n > 0)
		for (s64 i = 0; i < n && !stop; i++)
			stop = fn(e[i].name, arg);
	fsDirClose(&d);
	return rc;
}

static Thread helper[2];
static int helper_on[2];

uint32_t plat_thread_start(int which, void (*fn)(void *), void *arg)
{
	/* just above the default 0x2C, so that a busy program cannot keep them out */
	Result rc = threadCreate(&helper[which], fn, arg, NULL, 0x8000, which ? 0x2A : 0x2B, -2);
	if (R_SUCCEEDED(rc) && R_FAILED(rc = threadStart(&helper[which])))
		threadClose(&helper[which]);
	helper_on[which] = R_SUCCEEDED(rc);
	return rc;
}

void plat_thread_wait(int which)
{
	if (!helper_on[which])
		return;
	threadWaitForExit(&helper[which]);
	threadClose(&helper[which]);
	helper_on[which] = 0;
}

static u64 info(u32 id)
{
	u64 v = 0;
	svcGetInfo(&v, id, CUR_PROCESS_HANDLE, 0);
	return v;
}

void plat_memory(uint64_t *used, uint64_t *total, uint64_t *sysres_used, uint64_t *sysres_total)
{
	*used = info(InfoType_UsedMemorySize);
	*total = info(InfoType_TotalMemorySize);
	*sysres_used = info(InfoType_SystemResourceSizeUsed);
	*sysres_total = info(InfoType_SystemResourceSizeTotal);
}

int plat_readable(uint64_t addr, size_t len)
{
	uint64_t end = addr + len;
	if (!addr || end < addr)
		return 0;
	while (addr < end) {
		MemoryInfo m = { 0 };
		u32 page;
		if (R_FAILED(svcQueryMemory(&m, &page, addr)) || !(m.perm & Perm_R) || m.addr + m.size <= addr)
			return 0;
		/* lent to somebody else: the page is there, but not for us */
		if (m.attr & (MemAttr_IsBorrowed | MemAttr_IsUncached))
			return 0;
		addr = m.addr + m.size;
	}
	return 1;
}

static const char *kind(u32 type)
{
	static const char *const names[] = {
		"free", "io", "normal", "code", "code-data", "heap", "shared", "mapped7", "module", "module-data",
		"ipc0", "mapped", "tls", "transfer-iso", "transfer", "process", "reserved", "ipc1", "ipc3", "kstack",
		"jit-ro", "jit-rw", "coverage", "insecure", "18", "19", "shadow-stack",
	};
	type &= MemState_Type;
	return type < sizeof(names) / sizeof(names[0]) ? names[type] : "?";
}

extern char __start__[], __bss_end__[];
void plat_describe(uint64_t addr, char *out, size_t size)
{
	uint64_t lo = (uint64_t)(uintptr_t)__start__, hi = (uint64_t)(uintptr_t)__bss_end__;
	if (addr >= lo && addr < hi) {
		nx2p_snprintf(out, size, NX2P_NAME "+%#llx", (unsigned long long)(addr - lo));
		return;
	}
	MemoryInfo m = { 0 };
	u32 page;
	if (R_FAILED(svcQueryMemory(&m, &page, addr)))
		nx2p_snprintf(out, size, "outside the address space");
	else
		nx2p_snprintf(out, size, "%s%c%c%c %#llx+%#llx", kind(m.type), m.perm & Perm_R ? 'r' : '-',
			      m.perm & Perm_W ? 'w' : '-', m.perm & Perm_X ? 'x' : '-', (unsigned long long)m.addr,
			      (unsigned long long)(addr - m.addr));
}

int plat_maps(void (*line)(const char *text, void *arg), void *arg)
{
	int n = 0;
	for (u64 a = 0;;) {
		MemoryInfo m = { 0 };
		u32 page;
		char b[160];
		if (R_FAILED(svcQueryMemory(&m, &page, a)) || (m.type & MemState_Type) == MemType_Reserved || !m.size)
			break;
		nx2p_snprintf(b, sizeof(b), "%012llx-%012llx %c%c%c %-12s type=%#x attr=%#x ipc=%u dev=%u %llu KiB",
			      (unsigned long long)m.addr, (unsigned long long)(m.addr + m.size), m.perm & Perm_R ? 'r' : '-',
			      m.perm & Perm_W ? 'w' : '-', m.perm & Perm_X ? 'x' : '-', kind(m.type), m.type, m.attr,
			      m.ipc_refcount, m.device_refcount, (unsigned long long)(m.size >> 10));
		line(b, arg);
		n++;
		if (m.addr + m.size <= a)
			break;
		a = m.addr + m.size;
	}
	return n;
}
