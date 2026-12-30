/* SPDX-License-Identifier: GPL-2.0-or-later
 * What the memory management (rt/mm) needs to know of an ELF object: its
 * segments as pages, and how to load it to the place a dynamic linker chose.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Code can only be mapped as one whole image (nx2h_image_map), but a dynamic
 * linker maps an object segment by segment into a reservation. So the whole
 * image is made with the first segment, and every later mmap() of a segment
 * finds its contents in place already. See docs/architecture.md.
 */
#ifndef NX2P_ELF_IMAGE_H
#define NX2P_ELF_IMAGE_H
#include "../rt.h"

/* A PT_LOAD in pages. Addresses are the file's (p_vaddr) in struct nx2_elf
 * and the process's in struct nx2_elf_image. */
struct nx2_seg {
	uint64_t start, file_end, end;   /* [start, file_end) from the file, [file_end, end) zero pages */
	uint64_t off;                    /* of start in the file */
	uint64_t bytes;                  /* from start to the last byte of the file, not rounded */
	int prot;                        /* PROT_READ 1, PROT_WRITE 2, PROT_EXEC 4 */
};

/* What the headers say. */
struct nx2_elf {
	uint64_t base;                   /* where the object begins in the file: 0, or its place in an APK */
	uint64_t lo, hi;                 /* first page, end of the last page */
	uint64_t bytes;                  /* from lo to the last byte in memory, not rounded */
	int nseg;
	struct nx2_seg seg[NX2_MAX_RANGES];
};

/* Every struct nx2_image is one of these. */
struct nx2_elf_image {
	struct nx2_image img;            /* first */
	int nseg;
	struct nx2_seg seg[NX2_MAX_RANGES];
	uint64_t far_base, far_len;      /* veneers in a mapping of their own: no room beside the object */
	void *far_stage;
	int bionic;                      /* for the phone system's C library */
	int checked;                     /* has __cfi_check: needs its pieces of 256 KiB for itself (NX2_CFI_PIECE) */
};
static inline struct nx2_elf_image *nx2_elf_image(struct nx2_image *img) { return (struct nx2_elf_image *)img; }

/* Reads the headers of the object at base. 1: an AArch64 object that can be
 * loaded anywhere (ET_DYN), 0: anything else. */
int nx2_elf_probe(int fd, uint64_t base, struct nx2_elf *e);

struct nx2_elf_load {
	int fd;
	const char *path;
	uint64_t base;                   /* as in struct nx2_elf */
	uint64_t fixed;                  /* address of the first page, 0: anywhere */
	uint64_t room_before, room_behind;   /* fixed: address space beside the object for veneers */
	struct nx2_image *existing;      /* the process's images (its lock is held) */
	int may_share;                   /* one copy for all processes if the object is nothing but constant data */
	int build;                       /* only make the contents, for nx2_bundle_map() */
};
int nx2_image_load(const struct nx2_elf_load *l, struct nx2_image **out);
#ifdef NX2_SIM
/* Does to an ELF file in memory what nx2_image_load would do to it every time,
 * and marks it. For whoever makes the phone's disk. 1: done, 0: nothing for
 * us or done before, -1: something in it is not as known, it stays as it is. */
int nx2_image_prepare(uint8_t *file, uint64_t size, const char *path, int *places);
#endif

/* ---- several objects in one mapping ----
 * The console's loader has a table of 4096 mappings for everything, and the
 * phone system would need 7000 with one for each library of each program. An
 * image made with .build has contents but no address yet. Its rights in a
 * bundle are RX or RW: constant data counts to the code beside it. */
#define NX2_BUNDLE_RANGES 32             /* what one call to the console's loader takes */
/* At a multiple of this bionic's linker puts every library (kLibraryAlignment). */
extern uint64_t nx2_linker_align;
/* So much of the address space has one entry in the linker's table for checked
 * calls: which library is there, and where in it is the function that checks. */
#define NX2_CFI_PIECE (256ULL << 10)
/* How many ranges img adds behind one that ends with *last (0 at first). */
int nx2_bundle_ranges(const struct nx2_image *img, int *last);
/* at[i]: where the pages of img[i] (veneers first) begin in the mapping of len
 * bytes; behind it slack bytes of address space stay empty. 0: all are mapped,
 * else nothing has changed. The last nx2_image_free() gives the mapping back. */
int nx2_bundle_map(struct nx2_image **img, const uint64_t *at, int n, uint64_t len, uint64_t slack);

/* Contents for pages that are mapped already, whatever their rights are:
 * from != NULL its bytes, else zeros. */
int nx2_image_fill(struct nx2_image *img, uint64_t addr, const void *from, uint64_t len);
/* NX2H_PROT_* the console gave the page at addr; 0: not in the image */
int nx2_image_rights(const struct nx2_image *img, uint64_t addr);
#endif
