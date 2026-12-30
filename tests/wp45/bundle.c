/* SPDX-License-Identifier: GPL-2.0-or-later
 * A hole in a borrowed reservation must leave the entire bundle's address range owned.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <elf.h>
#include <stdio.h>
#include <sys/mman.h>
#include <lkl.h>
#include "rt.h"
#include "mm/va.h"
#include "sync/sync.h"
#include "nx2kernel.h"

#define EXPECT(call, want) do { \
	long rc_ = (long)(call); \
	if (rc_ != (want)) { \
		fprintf(stderr, "FAIL %s returned %ld, expected %ld\n", #call, rc_, (long)(want)); \
		return 1; \
	} \
} while (0)

static int put(const char *path, const void *buf, size_t n)
{
	int fd = lkl_sys_open(path, LKL_O_CREAT | LKL_O_WRONLY, 0600);
	if (fd < 0)
		return fd;
	long r = lkl_sys_write(fd, buf, n);
	EXPECT(lkl_sys_close(fd), 0);
	EXPECT(r, (long)n);
	return 0;
}

static uint64_t used(void)
{
	uint64_t bytes;
	int fragments;
	nx2_va_stats(NX2_VA_IMAGE, &bytes, &fragments);
	return bytes;
}

int main(void)
{
	/* A one-page writable PT_LOAD in each file rules out the shared read-only cache. */
	enum { PAGE_BYTES = 4096, REQUEST = 2 * 256 * 1024 - PAGE_BYTES };
	static const struct {
		Elf64_Ehdr eh;
		Elf64_Phdr ph;
	} file = {
		.eh = { .e_ident = { 0x7f, 'E', 'L', 'F', ELFCLASS64, ELFDATA2LSB, EV_CURRENT },
			.e_type = ET_DYN, .e_machine = EM_AARCH64, .e_version = EV_CURRENT,
			.e_ehsize = sizeof(Elf64_Ehdr), .e_phoff = sizeof(Elf64_Ehdr),
			.e_phentsize = sizeof(Elf64_Phdr), .e_phnum = 1 },
		.ph = { .p_type = PT_LOAD, .p_flags = PF_R | PF_W, .p_filesz = sizeof(file),
			.p_memsz = PAGE_BYTES, .p_align = PAGE_BYTES }
	};
	static const char list[] = "L /a.so\nL /b.so\nP /linker_asan64 0 1\n";
	EXPECT(nx2h_init(), 0);
	const struct nx2h_info *info = nx2h_info();
	nx2_va_init(info->data_lo, info->data_hi, info->image_lo, info->image_hi);
	EXPECT(nx2k_start(64ULL << 20, NULL), 0);
	EXPECT(lkl_sys_mkdir("/proc", 0755), 0);
	EXPECT(lkl_sys_mount("proc", "/proc", "proc", 0, NULL), 0);
	EXPECT(lkl_sys_mkdir("/vendor", 0755), 0);
	EXPECT(lkl_sys_mkdir("/vendor/etc", 0755), 0);
	EXPECT(put("/vendor/etc/nx2_libraries.txt", list, sizeof(list) - 1), 0);
	EXPECT(put("/a.so", &file, sizeof(file)), 0);
	EXPECT(put("/b.so", &file, sizeof(file)), 0);
	EXPECT(put("/linker_asan64", &file, sizeof(file)), 0);

	struct nx2_mutex lock = { 0 };
	struct nx2_proc p = { .lock = &lock, .pid = 111 };
	struct nx2_image *img;
	struct nx2h_stats before, prepared, after;
	EXPECT(nx2_mm_init_proc(&p), 0);
	int fd = lkl_sys_open("/linker_asan64", LKL_O_RDONLY, 0);
	if (fd < 0) {
		fprintf(stderr, "FAIL open=%d\n", fd);
		return 1;
	}
	EXPECT(nx2_image_load_fd(fd, "/linker_asan64", NULL, &img), 0);
	EXPECT(nx2_mm_add_image(&p, img), 0);
	p.images = img;
	nx2h_stats(&before);
	nx2_mm_prepare_libraries(&p, fd);
	EXPECT(lkl_sys_close(fd), 0);
	nx2h_stats(&prepared);
	EXPECT(prepared.image_maps - before.image_maps, 1);
	uint64_t reserved = used();
	long a = nx2_mm_mmap(&p, 0, REQUEST, 0, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (a <= 0 || used() != reserved) {
		fprintf(stderr, "FAIL no borrowed reservation, mmap=%ld\n", a);
		return 1;
	}

	EXPECT(nx2_mm_munmap(&p, a + PAGE_BYTES, PAGE_BYTES), 0);
	EXPECT(nx2_mm_munmap(&p, a + 2 * PAGE_BYTES, REQUEST - 2 * PAGE_BYTES), 0);
	uint64_t kept = used();
	nx2h_stats(&after);
	EXPECT(after.image_maps, prepared.image_maps);
	nx2_mm_free_all(&p);
	uint64_t left = used();
	EXPECT(nx2_guest_drain(5000), 0);
	nx2_image_cache_clear();
	nx2k_stop();
	EXPECT(nx2h_fini(), 0);
	int failed = kept != reserved || left != 0;
	fprintf(stderr, "%s VA before=%llu after_split=%llu after_exit=%llu\n", failed ? "FAIL" : "OK",
		(unsigned long long)reserved, (unsigned long long)kept, (unsigned long long)left);
	return failed;
}
