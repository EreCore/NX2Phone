/* SPDX-License-Identifier: GPL-2.0-or-later
 * Unit and integration tests for the shared low-4GiB address window (WP23 step 5c).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <lkl.h>

#include "rt.h"
#include "mm/low.h"
#include "mm/va.h"
#include "sync/sync.h"
#include "nx2h_pages.h"
#include "nx2host.h"
#include "nx2kernel.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)

#define L_PROT_NONE  0
#define L_PROT_READ  1
#define L_PROT_WRITE 2
#define L_PROT_EXEC  4
#define L_MAP_PRIVATE         0x02
#define L_MAP_FIXED           0x10
#define L_MAP_ANONYMOUS       0x20
#define L_MAP_FIXED_NOREPLACE 0x100000
#define L_MADV_DONTNEED       4

static struct nx2_proc *make_proc(int pid)
{
	struct nx2_proc *p = calloc(1, sizeof(*p));
	struct nx2_mutex *lk = calloc(1, sizeof(*lk));
	if (!p || !lk) {
		free(p);
		free(lk);
		return NULL;
	}
	nx2_mutex_init(lk, 1);
	p->lock = lk;
	p->pid = pid;
	if (nx2_mm_init_proc(p)) {
		free(lk);
		free(p);
		return NULL;
	}
	return p;
}

static void destroy_proc(struct nx2_proc *p)
{
	nx2_mm_free_all(p);
	free(p->lock);
	free(p);
}

static int test_basic_art_patterns(void)
{
	struct nx2p_low_info li0, li;
	struct nx2h_stats st0, st;
	nx2p_low_info(&li0);
	nx2h_stats(&st0);
	CHECK(li0.pieces >= 1);
	CHECK(li0.reserved >= (64ULL << 20));
	CHECK(li0.largest > 0 && li0.committed == 0);
	CHECK(nx2p_low_init(UINT64_MAX) != 0);
	/* as many heaps as fit, over all pieces: one more taken is one less, and it comes back. The tight test has room for none */
	CHECK(li0.heaps >= li0.largest / NX2P_LOW_HEAP && li0.heaps <= li0.reserved / NX2P_LOW_HEAP);
	if (li0.heaps) {
		uint64_t one = nx2p_low_reserve(0, NX2P_LOW_HEAP, 4096, 100);
		nx2p_low_info(&li);
		CHECK(one && li.heaps == li0.heaps - 1);
		nx2p_low_release(one, NX2P_LOW_HEAP, 100);
		nx2p_low_info(&li);
		CHECK(li.heaps == li0.heaps && li.largest == li0.largest);
	}

	struct nx2_proc *p1 = make_proc(101);
	struct nx2_proc *p2 = make_proc(102);
	CHECK(p1 && p2);

	/* 1. ART heap request: mmap(0x2000000, 0x4000000, RW, MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE) */
	uint64_t heap_addr = 0x2000000ULL;
	uint64_t heap_len = 0x4000000ULL;
	if (!nx2p_low_has(heap_addr, heap_len)) {
		/* Tight-window test may place window at a different base. */
		long r = nx2_mm_mmap(p1, 0x10000ULL, 16ULL << 20, L_PROT_READ | L_PROT_WRITE,
				     L_MAP_PRIVATE | L_MAP_ANONYMOUS, -1, 0);
		CHECK(r > 0 && (uint64_t)r + (16ULL << 20) <= NX2P_LOW_END);
		heap_addr = (uint64_t)r;
		heap_len = 16ULL << 20;
	} else {
		long r = nx2_mm_mmap(p1, heap_addr, heap_len, L_PROT_READ | L_PROT_WRITE,
				     L_MAP_PRIVATE | L_MAP_ANONYMOUS | L_MAP_FIXED_NOREPLACE, -1, 0);
		CHECK(r == (long)heap_addr);
	}
	CHECK(nx2_mm_verify(p1, "art_heap") == 0);
	CHECK(nx2h_pages_ok(nx2_mm_id(p1), heap_addr, heap_len, 1) == heap_len);
	/* Verify zero-initialized and writable. */
	uint64_t *hp = (uint64_t *)(uintptr_t)heap_addr;
	CHECK(hp[0] == 0 && hp[heap_len / 8 - 1] == 0);
	hp[0] = 0x1122334455667788ULL;
	hp[512] = 0xdeadbeefcafebabeULL;
	hp[heap_len / 8 - 1] = 0xaabbccddeeff0011ULL;

	/* 2. MADV_DONTNEED zeroes pages cleanly. */
	CHECK(nx2_mm_madvise(p1, heap_addr, 8192, L_MADV_DONTNEED) == 0);
	CHECK(hp[0] == 0 && hp[512] == 0);
	CHECK(hp[heap_len / 8 - 1] == 0xaabbccddeeff0011ULL);

	/* 3. Two processes requesting the same low address never collide. */
	long r_eexist = nx2_mm_mmap(p2, heap_addr, 64ULL << 10, L_PROT_READ | L_PROT_WRITE,
				    L_MAP_PRIVATE | L_MAP_ANONYMOUS | L_MAP_FIXED_NOREPLACE, -1, 0);
	CHECK(r_eexist == -NX2_EEXIST);

	long r_p2 = nx2_mm_mmap(p2, heap_addr, 4ULL << 20, L_PROT_READ | L_PROT_WRITE,
				L_MAP_PRIVATE | L_MAP_ANONYMOUS, -1, 0);
	CHECK(r_p2 > 0 && (uint64_t)r_p2 + (4ULL << 20) <= NX2P_LOW_END);
	CHECK((uint64_t)r_p2 + (4ULL << 20) <= heap_addr || (uint64_t)r_p2 >= heap_addr + heap_len);
	CHECK(nx2_mm_verify(p2, "p2_fallback") == 0);
	uint64_t *p2p = (uint64_t *)(uintptr_t)r_p2;
	p2p[0] = 0x4242424242424242ULL;
	CHECK(hp[heap_len / 8 - 1] == 0xaabbccddeeff0011ULL);

	/* 4. PROT_EXEC below 4 GiB is refused with EACCES. */
	CHECK(nx2_mm_mmap(p1, 0x10000000ULL, 4096, L_PROT_READ | L_PROT_EXEC,
			  L_MAP_PRIVATE | L_MAP_ANONYMOUS, -1, 0) == -NX2_EACCES);
	CHECK(nx2_mm_mprotect(p1, heap_addr, 4096, L_PROT_READ | L_PROT_EXEC) == -NX2_EACCES);

	/* 5. PROT_NONE reservation costs zero physical RAM. */
	nx2p_low_info(&li);
	nx2h_stats(&st);
	uint64_t comm_before = li.committed;
	uint64_t mem_before = st.mem_used;

	uint64_t resv_want = 0x70e5c000ULL;
	uint64_t resv_len = nx2p_low_has(resv_want, 192ULL << 20) ? (192ULL << 20) : (32ULL << 20);
	long r_resv = nx2_mm_mmap(p1, resv_want, resv_len, L_PROT_NONE,
				  L_MAP_PRIVATE | L_MAP_ANONYMOUS, -1, 0);
	CHECK(r_resv > 0 && (uint64_t)r_resv + resv_len <= NX2P_LOW_END);
	if (nx2p_low_has(resv_want, resv_len))
		CHECK((uint64_t)r_resv == resv_want);
	nx2p_low_info(&li);
	nx2h_stats(&st);
	CHECK(li.committed == comm_before);
	CHECK(st.mem_used == mem_before);
	CHECK(nx2_mm_verify(p1, "prot_none_resv") == 0);

	/* 6. File-backed MAP_FIXED inside the PROT_NONE reservation (boot.art pattern). */
	int fd = lkl_sys_memfd_create("boot_art_sim", 0);
	CHECK(fd >= 0);
	unsigned char fdata[12288];
	for (size_t i = 0; i < sizeof(fdata); i++)
		fdata[i] = (unsigned char)((i * 131 + 17) & 0xff);
	/* Deliberately unaligned file size (10000 bytes) to verify zeroed tail. */
	CHECK(lkl_sys_pwrite64(fd, (char *)fdata, 10000, 0) == 10000);

	uint64_t art_at = (uint64_t)r_resv + (1ULL << 20);
	long r_art = nx2_mm_mmap(p1, art_at, 12288, L_PROT_READ | L_PROT_WRITE,
				 L_MAP_PRIVATE | L_MAP_FIXED, fd, 0);
	CHECK(r_art == (long)art_at);
	CHECK(!memcmp((void *)(uintptr_t)art_at, fdata, 10000));
	for (size_t i = 10000; i < 12288; i++)
		CHECK(((unsigned char *)(uintptr_t)art_at)[i] == 0);
	CHECK(nx2_mm_verify(p1, "boot_art_fixed") == 0);
	CHECK(!lkl_sys_close(fd));

	/* 7. mprotect RW -> PROT_READ preserves content; mprotect PROT_NONE reclaims RAM. */
	CHECK(nx2_mm_mprotect(p1, art_at, 4096, L_PROT_READ) == 0);
	CHECK(!memcmp((void *)(uintptr_t)art_at, fdata, 4096));
	CHECK(nx2h_pages_ok(nx2_mm_id(p1), art_at, 4096, 0) == 4096);
	CHECK(nx2h_pages_ok(nx2_mm_id(p1), art_at, 4096, 1) == 0);

	uint64_t grow_at = (uint64_t)r_resv + (4ULL << 20);
	CHECK(nx2_mm_mprotect(p1, grow_at, 1ULL << 20, L_PROT_READ | L_PROT_WRITE) == 0);
	memset((void *)(uintptr_t)grow_at, 0x5a, 1ULL << 20);
	nx2p_low_info(&li);
	CHECK(li.committed >= comm_before + (1ULL << 20));

	CHECK(nx2_mm_mprotect(p1, grow_at, 1ULL << 20, L_PROT_NONE) == 0);
	CHECK(nx2h_pages_ok(nx2_mm_id(p1), grow_at, 4096, 0) == 0);
	/* Re-committing after PROT_NONE yields zeroed pages. */
	CHECK(nx2_mm_mprotect(p1, grow_at, 4096, L_PROT_READ | L_PROT_WRITE) == 0);
	CHECK(*(uint64_t *)(uintptr_t)grow_at == 0);
	CHECK(nx2_mm_mprotect(p1, grow_at, 4096, L_PROT_NONE) == 0);

	/* 8. Partial munmap (AlignBy pattern) keeps neighbor contents AND nx2h_pages! */
	uint64_t split_len = 64ULL << 10;
	long r_sp = nx2_mm_mmap(p1, 0x10000000ULL, split_len, L_PROT_READ | L_PROT_WRITE,
				L_MAP_PRIVATE | L_MAP_ANONYMOUS, -1, 0);
	CHECK(r_sp > 0 && (uint64_t)r_sp + split_len <= NX2P_LOW_END);
	uint64_t sp = (uint64_t)r_sp;
	for (uint64_t off = 0; off < split_len; off += 4096)
		*(uint64_t *)(uintptr_t)(sp + off) = 0xfeed000000000000ULL | off;
	/* Unmap prefix [sp, sp + 16 KiB) and suffix [sp + 48 KiB, sp + 64 KiB). */
	CHECK(nx2_mm_munmap(p1, sp, 16ULL << 10) == 0);
	CHECK(nx2_mm_munmap(p1, sp + (48ULL << 10), 16ULL << 10) == 0);
	CHECK(nx2_mm_verify(p1, "partial_munmap") == 0);
	/* Surviving middle [sp + 16 KiB, sp + 48 KiB) must retain contents AND page table rights. */
	CHECK(nx2h_pages_ok(nx2_mm_id(p1), sp + (16ULL << 10), 32ULL << 10, 1) == (32ULL << 10));
	CHECK(nx2h_pages_ok(nx2_mm_id(p1), sp, 16ULL << 10, 0) == 0);
	for (uint64_t off = 16ULL << 10; off < (48ULL << 10); off += 4096)
		CHECK(*(uint64_t *)(uintptr_t)(sp + off) == (0xfeed000000000000ULL | off));
	/* Freed prefix VA is immediately reclaimable by p2! */
	CHECK(nx2_mm_mmap(p2, sp, 16ULL << 10, L_PROT_READ | L_PROT_WRITE,
			  L_MAP_PRIVATE | L_MAP_ANONYMOUS | L_MAP_FIXED_NOREPLACE, -1, 0) == (long)sp);

	/* 9. Complete release on process exit leaves zero VA or physical RAM behind. */
	destroy_proc(p1);
	destroy_proc(p2);

	nx2p_low_info(&li);
	nx2h_stats(&st);
	CHECK(li.committed == 0);
	CHECK(li.largest == li0.largest);
	CHECK(st.mem_used == st0.mem_used);
	CHECK(st.image_maps == st0.image_maps);
	return 0;
}

static int test_exhaustion_and_pid_release(void)
{
	struct nx2p_low_info li0, li;
	struct nx2h_stats st0, st;
	nx2p_low_info(&li0);
	nx2h_stats(&st0);

	struct nx2_proc *p = make_proc(201);
	CHECK(p);

	/* Exhaust the low-4GiB VA window with PROT_NONE reservations (0 physical RAM). */
	uint64_t total_got = 0;
	for (uint64_t step = 256ULL << 20; step >= (1ULL << 20); step >>= 1) {
		for (;;) {
			long r = nx2_mm_mmap(p, 0x10000000ULL, step, L_PROT_NONE,
					     L_MAP_PRIVATE | L_MAP_ANONYMOUS, -1, 0);
			if (r < 0) {
				CHECK(r == -NX2_ENOMEM);
				break;
			}
			CHECK((uint64_t)r + step <= NX2P_LOW_END);
			total_got += step;
		}
	}
	CHECK(total_got > 0);
	nx2p_low_info(&li);
	nx2h_stats(&st);
	CHECK(li.committed == 0);
	CHECK(st.mem_used == st0.mem_used);
	/* Any further 1 MiB request must fail cleanly with ENOMEM (and log pid/addr/len). */
	CHECK(nx2_mm_mmap(p, 0x2000000ULL, 1ULL << 20, L_PROT_READ | L_PROT_WRITE,
			  L_MAP_PRIVATE | L_MAP_ANONYMOUS, -1, 0) == -NX2_ENOMEM);

	destroy_proc(p);
	nx2p_low_info(&li);
	CHECK(li.largest == li0.largest && li.committed == 0);

	/* Direct nx2p_low_release_pid check with committed memory. */
	uint64_t a1 = nx2p_low_reserve(0x2000000ULL, 2ULL << 20, 4096, 303);
	uint64_t a2 = nx2p_low_reserve(0x3000000ULL, 2ULL << 20, 4096, 303);
	uint64_t b1 = nx2p_low_reserve(0x4000000ULL, 2ULL << 20, 4096, 304);
	CHECK(a1 && a2 && b1);
	CHECK(nx2p_low_commit(a1, 2ULL << 20) == 0);
	CHECK(nx2p_low_commit(b1, 2ULL << 20) == 0);
	*(uint64_t *)(uintptr_t)b1 = 0x123456789abcdef0ULL;

	nx2p_low_release_pid(303);
	/* pid 304's mapping must remain completely untouched. */
	CHECK(*(uint64_t *)(uintptr_t)b1 == 0x123456789abcdef0ULL);
	nx2p_low_release_pid(304);

	nx2p_low_info(&li);
	nx2h_stats(&st);
	CHECK(li.committed == 0);
	CHECK(li.largest == li0.largest);
	CHECK(st.mem_used == st0.mem_used);
	CHECK(st.image_maps == st0.image_maps);
	return 0;
}

int main(void)
{
	CHECK(!nx2h_init());
	const struct nx2h_info *info = nx2h_info();
	nx2_va_init(info->data_lo, info->data_hi, info->image_lo, info->image_hi);
	CHECK(!nx2k_start(64ULL << 20, NULL));

	struct nx2p_low_info li;
	nx2p_low_info(&li);
	printf("low-4GiB window: pieces=%d reserved=%llu MiB largest=%llu MiB\n",
	       li.pieces, (unsigned long long)(li.reserved >> 20),
	       (unsigned long long)(li.largest >> 20));

	CHECK(!test_basic_art_patterns());
	CHECK(!test_exhaustion_and_pid_release());

	nx2_sigtramp_close();
	nx2_image_cache_clear();
	struct nx2h_stats st;
	nx2h_stats(&st);
	CHECK(!st.image_maps);
	nx2k_stop();
	printf("PASS: test_low\n");
	return 0;
}
