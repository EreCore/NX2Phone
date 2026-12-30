/* SPDX-License-Identifier: GPL-2.0-or-later
 * Keep staging pages until their image has been successfully removed.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "map_image.h"
#include "mem_common.h"
#include "mem_gaps.h"

#include <string.h>
#ifdef NX2_SWITCH2
#include <switch.h>
#else
#include <errno.h>
#include <sys/mman.h>
#endif

#ifdef NX2_SWITCH2
static int check_destination(const char *phase, uint64_t dst, uint64_t len)
{
	MemoryInfo m;
	u32 page;
	Result rc = svcQueryMemory(&m, &page, dst);
	if (R_FAILED(rc)) {
		nx2p_log(NX2P_RUNTIME, NX2P_K, phase, "FAIL", "svcQueryMemory(%#llx) rc=%#x", MEM_U64(dst), rc);
		return (int)rc;
	}
	if ((m.type & MemState_Type) != MemType_Unmapped || m.addr > dst || dst - m.addr > m.size ||
	    len > m.size - (dst - m.addr)) {
		mem_host_error(phase, "destination no longer free", NX2H_ENOSPACE);
		return NX2H_ENOSPACE;
	}
	return 0;
}
#else
/* The sim reserves only high windows for nx2h_image_map. Linux can grant
 * a low address independently. A hint can never replace a live mapping,
 * even under a QEMU that does not implement MAP_FIXED_NOREPLACE. */
static int linux_error(const char *call, int rc)
{
	nx2p_log(NX2P_RUNTIME, NX2P_K, MEM_LOW_PHASE, "FAIL", "%s errno=%d (%s)", call, rc, strerror(rc));
	return rc;
}

static int low_map(struct map_image *im, int executable)
{
	void *p = mmap((void *)im->address, im->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (p == MAP_FAILED)
		return linux_error("mmap", errno);
	int rc = 0;
	if ((uint64_t)p != im->address) {
		rc = NX2H_ENOSPACE;
		mem_host_error(MEM_LOW_PHASE, "Linux declined the address hint", rc);
	} else {
		memcpy(p, im->stage, im->size);
		if (executable && mprotect(p, NX2H_PAGE, PROT_READ | PROT_EXEC))
			rc = linux_error("mprotect(RX)", errno);
		if (!rc && mprotect(im->stage, im->size, PROT_NONE))
			rc = linux_error("mprotect(stage)", errno);
		if (!rc && executable)
			nx2h_icache_sync(im->address, NX2H_PAGE);
	}
	if (rc && munmap(p, im->size))
		return linux_error("munmap rejected low image", errno);
	return rc;
}

static int low_unmap(struct map_image *im)
{
	if (mprotect(im->stage, im->size, PROT_READ | PROT_WRITE))
		return linux_error("restore stage", errno);
	if (munmap((void *)im->address, im->size))
		return linux_error("munmap", errno);
	return 0;
}
#endif

int map_install(const char *phase, struct map_image *im, uint64_t dst, uint64_t size,
		const struct nx2h_range *ranges, int nranges, int code, uint64_t *ns)
{
	*im = (struct map_image){ .size = size, .address = dst };
	im->stage = nx2h_stage_alloc(size);
	if (!im->stage) {
		mem_host_error(phase, "nx2h_stage_alloc returned NULL", NX2H_ENOMEM);
		return NX2H_ENOMEM;
	}
	memset(im->stage, 0, size);
	if (code) {
#if defined(__aarch64__)
		static const uint32_t program[] = { 0x52800540, 0xd65f03c0 };   /* mov w0,#42; ret */
#elif defined(__x86_64__)
		static const uint8_t program[] = { 0xb8, 42, 0, 0, 0, 0xc3 };   /* mov eax,42; ret */
#else
#error "A native return-42 sequence is needed on this architecture"
#endif
		memcpy(im->stage, program, sizeof(program));
	}
	int rc;
#ifdef NX2_SWITCH2
	rc = check_destination(phase, dst, size);
	if (rc)
		goto failed;
#endif
	uint64_t start = nx2p_now_ns();
#ifndef NX2_SWITCH2
	if (dst < MEM_LOW_END)
		rc = low_map(im, code);
	else
#endif
		rc = nx2h_image_map(dst, im->stage, size, ranges, nranges);
	*ns = nx2p_now_ns() - start;
	if (!rc)
		return 0;
	if (rc < 0)
		mem_host_error(phase, "nx2h_image_map", rc);
#ifdef NX2_SWITCH2
failed:
#endif
	nx2h_stage_free(im->stage, size);
	im->stage = NULL;
	return rc;
}

int map_remove(const char *phase, struct map_image *im, uint64_t *ns)
{
	int rc;
	for (int attempt = 0; attempt < 2; attempt++) {
		uint64_t start = nx2p_now_ns();
#ifndef NX2_SWITCH2
		if (im->address < MEM_LOW_END)
			rc = low_unmap(im);
		else
#endif
			rc = nx2h_image_unmap(im->address, im->stage, im->size);
		*ns = nx2p_now_ns() - start;
		if (!rc) {
			nx2h_stage_free(im->stage, im->size);
			im->stage = NULL;
			return 0;
		}
		if (rc < 0)
			mem_host_error(phase, "nx2h_image_unmap", rc);
		nx2p_beat();
	}
	/* Returning borrowed pages to malloc could kill the process on its next allocation. */
	NX2P_ERROR(NX2P_RUNTIME, phase, "stage kept for live image at %#llx", MEM_U64(im->address));
	return rc;
}
