/* SPDX-License-Identifier: GPL-2.0-or-later
 * M2 measures the low address space and exercises writable and executable images in it.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "map_image.h"
#include "mem_common.h"
#include "mem_gaps.h"

#include <errno.h>
#ifdef NX2_SWITCH2
#include <switch.h>
#else
#include "mem_proc.h"
#endif

#define LOW MEM_LOW_PHASE

struct low_map {
	struct mem_gaps gaps;
	struct mem_plan plan;
#ifdef NX2_SWITCH2
	struct mem_interval aslr, alias, heap;
#endif
};

static void free_region(uint64_t base, uint64_t end, void *arg)
{
	struct low_map *m = arg;
	NX2P_INFO(NX2P_RUNTIME, LOW, "free %#llx-%#llx (%llu B)", MEM_U64(base), MEM_U64(end), MEM_U64(end - base));
#ifdef NX2_SWITCH2
	mem_plan_code(&m->plan, base, end, m->aslr, m->alias, m->heap);
#else
	mem_plan_gap(&m->plan, base, end);
#endif
}

#ifdef NX2_SWITCH2
static int occupied(struct low_map *m, uint64_t base, uint64_t end, unsigned type, unsigned perms)
{
	if (mem_occupied(&m->gaps, base, end, free_region, m))
		return EINVAL;
	NX2P_INFO(NX2P_RUNTIME, LOW, "occupied %#llx-%#llx type=%#x perm=%#x", MEM_U64(base),
		  MEM_U64(end < MEM_LOW_END ? end : MEM_LOW_END), type, perms);
	return 0;
}

static int region(struct mem_interval *out, InfoType base_id, InfoType size_id)
{
	u64 base, size;
	InfoType id = base_id;
	Result rc = svcGetInfo(&base, id, CUR_PROCESS_HANDLE, 0);
	if (R_SUCCEEDED(rc)) {
		id = size_id;
		rc = svcGetInfo(&size, id, CUR_PROCESS_HANDLE, 0);
	}
	if (R_FAILED(rc)) {
		nx2p_log(NX2P_RUNTIME, NX2P_K, LOW, "FAIL", "svcGetInfo(%u) rc=%#x", (unsigned)id, rc);
		return (int)rc;
	}
	if (size > UINT64_MAX - base)
		return EOVERFLOW;
	*out = (struct mem_interval){ base, base + size };
	return 0;
}

static int scan(struct low_map *m)
{
	int err = region(&m->aslr, InfoType_AslrRegionAddress, InfoType_AslrRegionSize);
	if (!err)
		err = region(&m->alias, InfoType_AliasRegionAddress, InfoType_AliasRegionSize);
	if (!err)
		err = region(&m->heap, InfoType_HeapRegionAddress, InfoType_HeapRegionSize);
	if (err)
		return err;
	for (uint64_t at = 0; at < MEM_LOW_END;) {
		if (mem_exit_wanted())
			return ECANCELED;
		MemoryInfo info;
		u32 page;
		Result rc = svcQueryMemory(&info, &page, at);
		if (R_FAILED(rc)) {
			nx2p_log(NX2P_RUNTIME, NX2P_K, LOW, "FAIL", "svcQueryMemory(%#llx) rc=%#x", MEM_U64(at), rc);
			return (int)rc;
		}
		if (info.addr > at || info.size <= at - info.addr)
			return EINVAL;
		/* The reserved tail may wrap at 2^64. Clip before adding. */
		uint64_t left = info.size - (at - info.addr);
		uint64_t end = left < MEM_LOW_END - at ? at + left : MEM_LOW_END;
		if ((info.type & MemState_Type) != MemType_Unmapped && occupied(m, at, end, info.type, info.perm))
			return EINVAL;
		at = end;
	}
	return 0;
}
#else
static int occupied(uint64_t base, uint64_t end, const char *perms, const char *name, void *arg)
{
	struct low_map *m = arg;
	if (mem_occupied(&m->gaps, base, end, free_region, m))
		return EINVAL;
	NX2P_INFO(NX2P_RUNTIME, LOW, "occupied %#llx-%#llx %s", MEM_U64(base), MEM_U64(end), perms);
	return 0;
}

static int scan(struct low_map *m)
{
	NX2P_INFO(NX2P_RUNTIME, LOW, "Linux /proc/self/maps and low mmap hints outside the simulator image window");
	return mem_proc_maps(MEM_LOW_END, occupied, m);
}
#endif

static int pattern(struct map_image *im, int read_back)
{
	volatile uint64_t *words = (volatile uint64_t *)im->address;
	for (uint64_t i = 0; i < im->size / sizeof(*words); i++) {
		if (!(i % 65536) && mem_exit_wanted())
			return ECANCELED;
		uint64_t value = (im->address + 8 * i) * UINT64_C(0x9e3779b97f4a7c15);
		if (!read_back) {
			words[i] = value;
		} else if (words[i] != value) {
			nx2p_log(NX2P_RUNTIME, NX2P_K, LOW, "FAIL", "pattern mismatch at %#llx", MEM_U64(im->address + 8 * i));
			return EIO;
		}
	}
	return 0;
}

static int writable(const uint64_t *dest, unsigned count, uint64_t size, uint64_t *peak)
{
	struct nx2p_step step;
	nx2p_begin(&step, NX2P_RUNTIME, LOW, "map, verify and release %u x %llu MiB RW", count, MEM_U64(size / MEM_MIB));
	struct map_image images[MEM_CHUNKS];
	struct nx2h_range range = { 0, size, NX2H_PROT_R | NX2H_PROT_W };
	unsigned n = 0;
	int rc = 0;
	uint64_t ns, total_ns = 0;
	while (n < count) {
		if (mem_exit_wanted()) {
			rc = ECANCELED;
			break;
		}
		if (!dest[n]) {
			rc = NX2H_ENOSPACE;
			mem_host_error(LOW, "no suitable low hole", rc);
			break;
		}
		rc = map_install(LOW, &images[n], dest[n], size, &range, 1, 0, &ns);
		if (rc)
			break;
		total_ns += ns;
		n++;
		rc = pattern(&images[n - 1], 0);
		if (rc)
			break;
	}
	/* Keep every image alive until the last write, so aliases cannot pass. */
	for (unsigned i = 0; rc != ECANCELED && i < n; i++) {
		int err = pattern(&images[i], 1);
		if (err) {
			rc = err;
			break;
		}
	}
	unsigned mapped = n;
	if (mapped * size > *peak)
		*peak = mapped * size;
	while (n) {
		nx2p_beat();
		int err = map_remove(LOW, &images[--n], &ns);
		if (err)
			rc = err;
	}
	if (size == MEM_CHUNK && mapped)
		nx2p_put_u64(LOW, "m2.map_ns_32m", total_ns / mapped, "ns");
	return nx2p_end(&step, !rc, (uint64_t)(int64_t)rc, "%u of %u images mapped", mapped, count) ? rc : 0;
}

static int execute(uint64_t dst)
{
	struct nx2p_step s;
	struct map_image im;
	uint64_t ns;
	const struct nx2h_range ranges[] = {
		{ 0, NX2H_PAGE, NX2H_PROT_R | NX2H_PROT_X },
		{ NX2H_PAGE, NX2H_PAGE, NX2H_PROT_R | NX2H_PROT_W },
	};
	nx2p_begin(&s, NX2P_RUNTIME, LOW, "map and call return-42 code at %#llx", MEM_U64(dst));
	int rc = dst ? map_install(LOW, &im, dst, 2 * NX2H_PAGE, ranges, MEM_LEN(ranges), 1, &ns) : NX2H_ENOSPACE;
	if (rc)
		return nx2p_end(&s, 0, (uint64_t)(int64_t)rc, "cannot map code") ? rc : 0;
	int value = ((int (*)(void))(uintptr_t)dst)();
	rc = map_remove(LOW, &im, &ns);
	if (!rc && value != 42)
		rc = EBADMSG;
	return nx2p_end(&s, !rc, (uint64_t)(int64_t)rc, "returned %d, expected 42", value) ? rc : 0;
}

int mem_low_run(void)
{
	struct nx2p_step step;
	struct low_map m = { 0 };
	nx2p_begin(&step, NX2P_RUNTIME, LOW, "scan [0, 4 GiB)");
	int rc = scan(&m);
	if (!rc)
		mem_finish(&m.gaps, free_region, &m);
	if (nx2p_end(&step, !rc, rc, "address map"))
		return -1;
	nx2p_put_hex(LOW, "m2.first_address", m.gaps.first);
	nx2p_put_u64(LOW, "m2.free_total", m.gaps.total, "B");
	nx2p_put_u64(LOW, "m2.free_largest", m.gaps.largest, "B");
	nx2p_put_hex(LOW, "m2.free_largest_base", m.gaps.largest_base);
	nx2p_put_u64(LOW, "m2.free_ranges", m.gaps.count, "");
	if (!m.gaps.total) {
		mem_skip(NX2P_RUNTIME, LOW, "no free addresses below 4 GiB, no low image tests");
		return 0;
	}
	uint64_t bytes = 0;
	rc = writable(&m.plan.small, 1, 2 * MEM_MIB, &bytes);
	if (!rc)
		rc = writable(m.plan.chunk, MEM_CHUNKS, MEM_CHUNK, &bytes);
	else
		mem_skip(NX2P_RUNTIME, LOW, "32 MiB chunks require the 2 MiB test to succeed");
	nx2p_put_bool(LOW, "m2.map_ok", !rc);
	nx2p_put_u64(LOW, "m2.map_bytes", bytes, "B");
	if (!mem_exit_wanted()) {
		int exec = execute(m.plan.code);
		nx2p_put_bool(LOW, "m2.exec_ok", !exec);
		if (!rc)
			rc = exec;
	} else {
		mem_skip(NX2P_RUNTIME, LOW, "exit requested before the code test");
		if (!rc)
			rc = ECANCELED;
	}
	if (rc)
		nx2p_put_i64(LOW, "m2.map_error", rc, "");
	return rc ? -1 : 0;
}
