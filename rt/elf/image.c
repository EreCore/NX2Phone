/* SPDX-License-Identifier: GPL-2.0-or-later
 * ELF image loader: reads an aarch64 ELF object through the kernel (LKL),
 * lays out its PT_LOAD segments in a staging buffer, rewrites every
 * instruction that would trap to Horizon (rewrite.c) into a branch to a
 * veneer, and maps the whole object - code, data and veneers - as one image
 * (kaiHEN RO MapJitImage, via nx2h_image_map).
 *
 * Layout of a mapping:  [pre-island][PT_LOAD span][post-island]
 * Islands hold veneers. A site uses the post-island when it is within the
 * 128 MiB reach of a B instruction, else the pre-island (images larger than
 * 128 MiB, such as libxul or libLLVM).
 */
#include <elf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lkl.h>

#include "../rt.h"
#include "image.h"
#include "plan.h"
#include "firefox.h"
#include "../sync/sync.h"
#include "nx2diag.h"
#include "../mm/va.h"
#ifdef NX2_SIM
#include "../tests/metrics.h"
#define START_TIMER(t) uint64_t t = nx2h_monotonic_ns()
#define STOP_TIMER(t, field) atomic_fetch_add_explicit(&nx2_load.field, nx2h_monotonic_ns() - (t), memory_order_relaxed)
#else
#define START_TIMER(t) ((void)0)
#define STOP_TIMER(t, field) ((void)0)
#endif

#define PAGE 4096ULL
#define UP(x, a) (((x) + (a) - 1) & ~((uint64_t)(a) - 1))
#define DOWN(x, a) ((x) & ~((uint64_t)(a) - 1))
#define VENEER 32
#define SCRATCH_MIN (4ULL << 20)   /* stage large libraries in guest memory from the first read */
#define REACH (120ULL << 20)   /* stay well inside the 128 MiB of B */

static long rd(int fd, void *buf, uint64_t n, uint64_t off)
{
	START_TIMER(start);
	long r = nx2_lkl_pread_chunked(fd, buf, n, off);
	if (r < 0)
		return r;
	uint64_t done = (uint64_t)r;
	if (done < n)
		return -NX2_EIO;
	STOP_TIMER(start, read_ns);
#ifdef NX2_SIM
	nx2_load.bytes += done;
#endif
	return (long)done;
}

struct sites { struct nx2_site *v; int n, cap; };
static int add_site(void *ctx, const struct nx2_site *s)
{
	struct sites *ss = ctx;
	if (ss->n == ss->cap) {
		int cap = ss->cap ? ss->cap * 2 : 256;
		void *nv = realloc(ss->v, (size_t)cap * sizeof(*ss->v));
		if (!nv)
			return -1;
		ss->v = nv;
		ss->cap = cap;
	}
	ss->v[ss->n++] = *s;
	return 0;
}

/* trap veneers enter the runtime like a syscall with this number in x8;
 * nx2_dispatch turns it into SIGTRAP/SIGILL for the guest process */
#define NX2_SYS_TRAP 0x4e5801

static void write_veneer(uint8_t *v, uint64_t v_addr_off, uint64_t site_off, const struct nx2_site *s)
{
	uint32_t *w = (uint32_t *)v;
	int ok;
	switch (s->kind) {
	case NX2_SITE_SVC:
		w[0] = NX2_INSN_STP_X16_X30_PRE;
		w[1] = nx2_enc_ldr_lit(16, v_addr_off + 4, v_addr_off + 24, &ok);
		w[2] = NX2_INSN_BLR_X16;
		w[3] = NX2_INSN_LDP_X16_X30_POST;
		w[4] = nx2_enc_b(v_addr_off + 16, site_off + 4, &ok);
		w[5] = NX2_INSN_NOP;
		*(uint64_t *)(v + 24) = (uint64_t)nx2_tramp;
		break;
	case NX2_SITE_MRS_EMU:
		/* ldr xRt, V+8 ; b S+4 ; .quad value   (xzr destination: just b) */
		if (s->rt == 31) {
			w[0] = nx2_enc_b(v_addr_off, site_off + 4, &ok);
		} else {
			w[0] = nx2_enc_ldr_lit(s->rt, v_addr_off, v_addr_off + 8, &ok);
			w[1] = nx2_enc_b(v_addr_off + 4, site_off + 4, &ok);
			*(uint64_t *)(v + 8) = s->value;
		}
		break;
	case NX2_SITE_TRAP:
	default:
		/* like a syscall NX2_SYS_TRAP: x8 is saved by... the runtime needs
		 * the original x8 back, so the trap number goes in the veneer's
		 * literal slot and the dispatcher recognises the veneer by it. */
		w[0] = NX2_INSN_STP_X16_X30_PRE;
		w[1] = nx2_enc_ldr_lit(16, v_addr_off + 4, v_addr_off + 24, &ok);
		w[2] = NX2_INSN_BLR_X16;
		w[3] = NX2_INSN_LDP_X16_X30_POST;
		w[4] = nx2_enc_b(v_addr_off + 16, site_off, &ok);   /* back to the trapping insn */
		w[5] = s->insn;   /* the original, for diagnostics (never executed) */
		*(uint64_t *)(v + 24) = (uint64_t)nx2_tramp;
		break;
	}
}

/* Use exactly the same code intervals for the change detector and the
 * rewriter. Executable LOADs can contain many MiB of non-code (ICU). */
static int visit_code(uint8_t *tmp, uint64_t lo, uint64_t span, const Elf64_Ehdr *eh,
		      const Elf64_Phdr *ph, const Elf64_Shdr *sh, uint64_t *hash,
		      struct sites *sites, struct nx2_rewrite_stats *stats, int *quiet, int *unsign)
{
	int sections = 0;
	if (quiet)
		*quiet = 0;
	if (unsign)
		*unsign = 0;
	for (int i = 0; sh && i < eh->e_shnum; i++) {
		uint64_t off = sh[i].sh_addr - lo, n = sh[i].sh_size;
		if (sh[i].sh_type != SHT_PROGBITS || !(sh[i].sh_flags & SHF_EXECINSTR) ||
		    !(sh[i].sh_flags & SHF_ALLOC) || off > span || n > span - off)
			continue;
		if (hash)
			*hash = nx2_fingerprint(*hash, tmp + off, n);
		else if (quiet)
			*quiet += nx2_quiet_crashes(tmp + off, n);
		else if (unsign)
			*unsign += nx2_unsign(tmp + off, n);
		else if (nx2_scan(tmp + off, n & ~3ULL, off, add_site, sites, stats) < 0)
			return -1;
		sections++;
	}
	if (!sections) {
		for (int i = 0; i < eh->e_phnum; i++) {
			if (ph[i].p_type != PT_LOAD || !(ph[i].p_flags & PF_X))
				continue;
			uint64_t off = ph[i].p_vaddr - lo, n = ph[i].p_filesz;
			if (hash)
				*hash = nx2_fingerprint(*hash, tmp + off, n);
			else if (quiet)
				*quiet += nx2_quiet_crashes(tmp + off, n);
			else if (unsign)
				*unsign += nx2_unsign(tmp + off, n);
			else if (nx2_scan(tmp + off, n & ~3ULL, off, add_site, sites, stats) < 0)
				return -1;
		}
	}
	return sections;
}

/* Most of what is done to a program's code is the same wherever it will lie. For
 * the files of the phone's disk it was done when the disk was made
 * (nx2_image_prepare), and the unused bytes of their ELF head say so. Every
 * program loads some 150 of them, and to look through their code each time was
 * a quarter of all our work while the phone starts. */
#define MARK_AT 12
static const unsigned char mark[] = { 'N', 'X', '2' };     /* and then: */
enum { READY = 1, NO_SITES /* and nothing in it needs a veneer */ };
static int prepared(const Elf64_Ehdr *eh) { return memcmp(eh->e_ident + MARK_AT, mark, sizeof(mark)) ? 0 : eh->e_ident[EI_NIDENT - 1]; }

static int plan_matches(const struct nx2_plan *plan, const uint8_t *tmp, uint64_t span)
{
	for (int i = 0; i < plan->count; i++) {
		const struct nx2_site *s = plan->sites + i;
		if (s->offset > span - 4 || memcmp(tmp + s->offset, &s->insn, 4))
			return 0;
	}
	return 1;
}

/* A fixed reservation belongs to its caller. Only a freely placed image
 * made entirely of read-only data can use the same address in two guests.
 * In particular, libicudata in the current rootfs has RX, RW and RELA. */
static int pure_data(const Elf64_Ehdr *eh, const Elf64_Phdr *ph, const Elf64_Shdr *sh,
		     const uint8_t *bytes, uint64_t lo, uint64_t span)
{
	if (eh->e_entry || (eh->e_shoff && !sh))
		return 0;
	for (int i = 0; sh && i < eh->e_shnum; i++)
		if (sh[i].sh_type == SHT_RELA || sh[i].sh_type == SHT_REL ||
		    sh[i].sh_type == 19 /* SHT_RELR */ || (sh[i].sh_flags & (SHF_EXECINSTR | SHF_WRITE)))
			return 0;
	for (int i = 0; i < eh->e_phnum; i++) {
		const Elf64_Phdr *p = ph + i;
		switch (p->p_type) {
		case PT_LOAD:
			if (p->p_flags != PF_R)
				return 0;
			break;
		case PT_NULL: case PT_NOTE: case PT_PHDR: case PT_GNU_STACK:
			break;
		case PT_DYNAMIC: {
			/* Allow only inert metadata. Unknown tags, text relocations,
			 * initializers, dependencies and all relocation tables veto sharing. */
			uint64_t off = p->p_vaddr - lo, n = p->p_filesz;
			if (off > span || n > span - off || !n || n % sizeof(Elf64_Dyn))
				return 0;
			Elf64_Dyn d;
			for (uint64_t j = 0; j < n; j += sizeof(d)) {
				memcpy(&d, bytes + off + j, sizeof(d));
				if (d.d_tag == DT_NULL)
					break;
				switch (d.d_tag) {
				case DT_HASH: case 0x6ffffef5 /* DT_GNU_HASH */:
				case DT_STRTAB: case DT_STRSZ: case DT_SYMTAB: case DT_SYMENT: case DT_SONAME:
					break;
				default:
					return 0;
				}
			}
			if (d.d_tag != DT_NULL)
				return 0;
			break;
		}
		default:
			return 0;
		}
	}
	return 1;
}

struct nx2_ro_image {
	struct nx2_file_key key;
	uint64_t base, len;
	void *stage;
	unsigned refs;
	struct nx2_ro_image *next;
};

static struct nx2_ro_image *ro_images;
static struct nx2_mutex ro_lock;

/* ---- where the veneers go ----
 * Behind the object, before it, or in a mapping of their own. A dynamic
 * linker decides where the object lies and may have put another one right
 * beside it, so there is not always room on the side we would like. */
enum side { BEHIND, BEFORE, FAR, NOWHERE };
struct place { uint64_t pre, post, far; int prefer; };

static enum side side_of(const struct nx2_site *s, uint64_t span, int prefer)
{
	int behind = span - s->offset < REACH, before = s->offset < REACH;
	if (prefer == FAR)
		return FAR;
	if (prefer == BEFORE ? before : !behind)
		return before ? BEFORE : NOWHERE;
	return behind ? BEHIND : NOWHERE;
}

/* 0, or -1 when no mapping for the veneers is in reach of every site */
static int find_place(const struct nx2_site *v, int n, uint64_t span, uint64_t align, uint64_t room_before,
		      uint64_t room_behind, struct place *at)
{
	static const int order[] = { BEHIND, BEFORE, FAR };
	for (int k = 0; k < 3; k++) {
		uint64_t count[4] = { 0 };
		for (int i = 0; i < n; i++)
			if (v[i].kind != NX2_SITE_INPLACE)
				count[side_of(&v[i], span, order[k])]++;
		if (count[NOWHERE])
			continue;
		*at = (struct place){ UP(count[BEFORE] * VENEER, align), UP(count[BEHIND] * VENEER, PAGE),
				      UP(count[FAR] * VENEER, PAGE), order[k] };
		if (at->pre <= room_before && at->post <= room_behind && (order[k] != FAR || span < REACH))
			return 0;
	}
	return -1;
}

/* A mapping of staging pages, made once more from fresh ones if the console
 * refuses the first (NX2H_EAGAIN). Keeps the first allocation meanwhile, so
 * the allocator cannot return the rejected extent. 0 or an NX2H error. */
static int map_stage(uint64_t dst, void **stage, uint64_t len, const struct nx2h_range *r, int count, const char *what)
{
	int rc = nx2h_image_map(dst, *stage, len, r, count);
	if (!rc)
		*stage = nx2h_stage_settled(*stage);
	if (rc != NX2H_EAGAIN)
		return rc;
	void *copy = nx2h_stage_alloc(len);
	if (copy) {
		memcpy(copy, *stage, len);
		rc = nx2h_image_map(dst, copy, len, r, count);
		nx2h_stage_free(rc ? copy : *stage, len);
		if (!rc) {
			*stage = nx2h_stage_settled(copy);
			NX2_LOGI(CODE, 4106, "%s: mapped from fresh staging pages", what);
		}
	}
	return rc == NX2H_EAGAIN ? NX2H_ENOMEM : rc;
}

static int errno_of(int rc)
{
	return rc == NX2H_ERESOURCE || rc == NX2H_EMAPS || rc == NX2H_ENOMEM ? -NX2_ENOMEM : -NX2_EINVAL;
}

/* Each process keeps its own nx2_image and list link. The last reference
 * returns the single underlying host mapping and its VA. */
static int map_pages(struct nx2_image *img, const struct nx2_elf_load *l, const struct nx2_file_key *share, uint64_t align)
{
	uint64_t total = img->map_len, dst;
	int rc = -NX2_ENOMEM;
	if (share) {
		nx2_mutex_lock(&ro_lock);
		for (struct nx2_ro_image *r = ro_images; r; r = r->next) {
			if (r->len != total || memcmp(&r->key, share, sizeof(*share)))
				continue;
			/* A second mmap in this guest still needs a distinct address. */
			struct nx2_image *i = l->existing;
			while (i && i->shared != r)
				i = i->next;
			if (i || memcmp((const void *)r->base, img->stage, total))
				continue;
			r->refs++;
			img->shared = r;
			img->map_base = r->base;
			void *unused = img->stage;
			img->stage = r->stage;
			img->owns_va = 1;
			nx2_mutex_unlock(&ro_lock);
			nx2h_stage_free(unused, total);
#ifdef NX2_SIM
			nx2_load.ro_hits++;
#endif
			return 0;
		}
	}
	if (l->fixed) {
		dst = l->fixed - img->pre;
	} else {
		dst = nx2_va_alloc(NX2_VA_IMAGE, total, align, img->pre);
		if (!dst)
			goto out;
		img->owns_va = 1;
	}
	NX2_OP(CODE, 4100, "MapJitImage %s at %#llx, %llu KiB, %d sites", img->path, (unsigned long long)dst,
	       (unsigned long long)(total >> 10), img->nsites);
	START_TIMER(map);
	rc = map_stage(dst, &img->stage, total, img->ranges, img->nranges, img->path);
	STOP_TIMER(map, map_ns);
	if (rc) {
		NX2_LOGE(CODE, 4101, "%s: image not mapped: %s", img->path, nx2h_strerror(rc));
		rc = errno_of(rc);
		if (img->owns_va)
			nx2_va_free(NX2_VA_IMAGE, dst, total);
		goto out;
	}
	img->map_base = dst;
	if (share) {
		struct nx2_ro_image *r = malloc(sizeof(*r));
		if (r) {
			*r = (struct nx2_ro_image){*share, dst, total, img->stage, 1, ro_images};
			img->shared = ro_images = r;
		}
	}
out:
	if (share)
		nx2_mutex_unlock(&ro_lock);
	return rc;
}

static int ro_last(struct nx2_ro_image *r)
{
	nx2_mutex_lock(&ro_lock);
	if (--r->refs) {
		nx2_mutex_unlock(&ro_lock);
		return 0;
	}
	struct nx2_ro_image **pp = &ro_images;
	while (*pp != r)
		pp = &(*pp)->next;
	*pp = r->next;
	nx2_mutex_unlock(&ro_lock);
	free(r);
	return 1;
}

/* ---- headers ---- */
static int segments(const Elf64_Ehdr *eh, const Elf64_Phdr *ph, uint64_t base, struct nx2_elf *e, uint64_t *align)
{
	*e = (struct nx2_elf){ .base = base, .lo = ~0ULL };
	uint64_t end = 0;
	for (int i = 0; i < eh->e_phnum; i++) {
		const Elf64_Phdr *p = ph + i;
		if (p->p_type != PT_LOAD)
			continue;
		if (p->p_filesz > p->p_memsz || p->p_memsz > UINT64_MAX - PAGE - p->p_vaddr ||
		    p->p_filesz > UINT64_MAX - PAGE - p->p_offset || p->p_offset > UINT64_MAX - PAGE - p->p_filesz - base ||
		    (p->p_align & (p->p_align - 1)) || e->nseg == NX2_MAX_RANGES)
			return -1;
		if (!p->p_memsz)
			continue;
		struct nx2_seg *s = &e->seg[e->nseg++];
		uint64_t head = p->p_vaddr % PAGE;
		*s = (struct nx2_seg){ p->p_vaddr - head, p->p_filesz ? UP(p->p_vaddr + p->p_filesz, PAGE) : p->p_vaddr - head,
				       UP(p->p_vaddr + p->p_memsz, PAGE), base + p->p_offset - head,
				       p->p_filesz ? head + p->p_filesz : 0,
				       (p->p_flags & PF_R ? 1 : 0) | (p->p_flags & PF_W ? 2 : 0) | (p->p_flags & PF_X ? 4 : 0) };
		if (p->p_filesz && p->p_offset % PAGE != head)
			return -1;   /* no mmap() could do this */
		if (s->start < e->lo)
			e->lo = s->start;
		if (p->p_vaddr + p->p_memsz > end)
			end = p->p_vaddr + p->p_memsz;
		if (p->p_align > *align)
			*align = p->p_align;
	}
	if (!e->nseg)
		return -1;
	e->hi = UP(end, PAGE);
	e->bytes = end - e->lo;
	return 0;
}

static int header_fits(const Elf64_Ehdr *eh)
{
	return !memcmp(eh->e_ident, ELFMAG, SELFMAG) && eh->e_ident[EI_CLASS] == ELFCLASS64 &&
	       eh->e_machine == EM_AARCH64 && (eh->e_type == ET_DYN || eh->e_type == ET_EXEC) &&
	       eh->e_phentsize == sizeof(Elf64_Phdr) && eh->e_phnum && eh->e_phnum <= 64;
}

int nx2_elf_probe(int fd, uint64_t base, struct nx2_elf *e)
{
	Elf64_Ehdr eh;
	Elf64_Phdr ph[64];
	uint64_t align = PAGE;
	if (lkl_sys_pread64(fd, (char *)&eh, sizeof(eh), (long)base) != sizeof(eh) || !header_fits(&eh) || eh.e_type != ET_DYN)
		return 0;
	long n = eh.e_phnum * (long)sizeof(ph[0]);
	return lkl_sys_pread64(fd, (char *)ph, (size_t)n, (long)(base + eh.e_phoff)) == n && !segments(&eh, ph, base, e, &align);
}

/* A note of the phone system's compiler says which version a program is for;
 * its dynamic linker has none. */
static int is_bionic(const Elf64_Ehdr *eh, const Elf64_Phdr *ph, const uint8_t *bytes, uint64_t lo, uint64_t span,
		     const char *path, const char *interp)
{
	const char *names[] = { path, interp };
	for (int i = 0; i < 2; i++) {
		const char *b = strrchr(names[i], '/');
		b = b ? b + 1 : names[i];
		if (!strcmp(b, "linker64") || !strcmp(b, "linker_asan64") || !strcmp(b, "linker_hwasan64"))
			return 1;
	}
	for (int i = 0; i < eh->e_phnum; i++) {
		uint64_t off = ph[i].p_vaddr - lo, n = ph[i].p_filesz;
		if (ph[i].p_type != PT_NOTE || off > span || n > span - off || off % 4)
			continue;
		for (uint64_t at = 0; at + 12 <= n;) {
			uint32_t h[3];
			memcpy(h, bytes + off + at, sizeof(h));
			uint64_t name = at + 12, next = name + UP((uint64_t)h[0], 4) + UP((uint64_t)h[1], 4);
			if (next > n)
				break;
			if (h[2] == 1 && h[0] == 8 && !memcmp(bytes + off + name, "Android", 8))
				return 1;
			at = next;
		}
	}
	return 0;
}

/* What the object calls itself (DT_SONAME), "" if it does not. */
static const char *own_name(const Elf64_Ehdr *eh, const Elf64_Phdr *ph, const uint8_t *bytes, uint64_t lo, uint64_t span)
{
	for (int i = 0; i < eh->e_phnum; i++) {
		const uint64_t off = ph[i].p_vaddr - lo, n = ph[i].p_filesz;
		uint64_t strings = span, name = span;
		if (ph[i].p_type != PT_DYNAMIC || off > span || n > span - off)
			continue;
		for (uint64_t at = 0; at + sizeof(Elf64_Dyn) <= n; at += sizeof(Elf64_Dyn)) {
			Elf64_Dyn d;
			memcpy(&d, bytes + off + at, sizeof(d));
			if (d.d_tag == DT_NULL)
				break;
			if (d.d_tag == DT_STRTAB)
				strings = d.d_un.d_ptr - lo;
			else if (d.d_tag == DT_SONAME)
				name = d.d_un.d_val;
		}
		if (strings < span && name < span - strings && memchr(bytes + strings + name, 0, span - strings - name))
			return (const char *)bytes + strings + name;
	}
	return "";
}

/* Does a library have the function that checks indirect calls into it? Then the
 * linker's table must not have a second library in any of its pieces: each entry
 * names one, and calls into the other would count as an attack (SIGTRAP). The
 * case is foreseen (CFIShadowWriter::Add, "fall back to unchecked"), but never
 * noticed there: ShadowWrite does not copy what is in the entry already. */
static int has_cfi_check(const Elf64_Ehdr *eh, const Elf64_Phdr *ph, const uint8_t *bytes, uint64_t lo, uint64_t span)
{
	static const char name[] = "\0__cfi_check";      /* with the 0 before and behind it */
	for (int i = 0; i < eh->e_phnum; i++) {
		const uint64_t off = ph[i].p_vaddr - lo, n = ph[i].p_filesz;
		uint64_t strings = span, size = 0;
		if (ph[i].p_type != PT_DYNAMIC || off > span || n > span - off)
			continue;
		for (uint64_t at = 0; at + sizeof(Elf64_Dyn) <= n; at += sizeof(Elf64_Dyn)) {
			Elf64_Dyn d;
			memcpy(&d, bytes + off + at, sizeof(d));
			if (d.d_tag == DT_NULL)
				break;
			if (d.d_tag == DT_STRTAB)
				strings = d.d_un.d_ptr - lo;
			else if (d.d_tag == DT_STRSZ)
				size = d.d_un.d_val;
		}
		return strings < span && size <= span - strings && memmem(bytes + strings, size, name, sizeof(name)) != NULL;
	}
	return 0;
}

/* Scudo, the allocator in bionic's C library, sets the top byte of the address
 * of every header (addHeaderTag) and uses it like that, whether or not the
 * system agreed to tags: Linux lets the processor ignore this byte always.
 * Horizon does not, and the first malloc() ended the game. The tag means
 * nothing without memory tagging, so "orr xd, xn, #(1|2) << 56" becomes
 * "mov xd, xn". Only in that library: elsewhere (libgui) such a bit is data. */
static int untag_allocator(uint8_t *bytes, uint64_t lo, const Elf64_Ehdr *eh, const Elf64_Phdr *ph)
{
	int n = 0;
	for (int i = 0; i < eh->e_phnum; i++) {
		if (ph[i].p_type != PT_LOAD || !(ph[i].p_flags & PF_X))
			continue;
		for (uint64_t at = ph[i].p_vaddr - lo, end = at + (ph[i].p_filesz & ~3ULL); at < end; at += 4) {
			uint32_t w;
			memcpy(&w, bytes + at, 4);
			const uint32_t op = w & 0xfffffc00u, rd = w & 31, rn = w >> 5 & 31;
			if ((op != 0xb2470000u && op != 0xb2480000u) || rd == 31)
				continue;
			w = 0xaa0003e0u | rn << 16 | rd;
			memcpy(bytes + at, &w, 4);
			n++;
		}
	}
	return n;
}

/* Ours has an allocator with small regions, which needs nothing of what follows (os/patches/scudo). It has tags. */
static int our_libc(const uint8_t *bytes, uint64_t span) { return memmem(bytes, span, "NX2_STACKS", 10) != NULL; }

/* The same allocator reserves addresses for 33 sizes of blocks, 256 MiB each:
 * 8.25 GiB in every program. A phone gives each program 512 GiB of its own;
 * here all share what the console has left, and the 24th program found no room.
 * 64 MiB each are enough: when one is full, the allocator takes the next size
 * and then memory of its own (Allocator::allocate). In the code that is
 *   init()                          reserve 33 << 28 at once, twice (with and
 *                                   without a name), then cut it up in steps
 *   populateFreeListAndPopBlocks()  is there room for more: compare with 1 << 28
 * Only if all of it looks as known: 1 changed, 0 not found, -1 half of it. */
static int shrink_allocator(uint8_t *bytes, uint64_t lo, const Elf64_Ehdr *eh, const Elf64_Phdr *ph)
{
	enum { ALL_LO = 0xd2a20002, ALL_HI = 0xf2c00042, ONE = 0x52a20000, NEAR = 0x900 };   /* mov x2, #1 << 28; movk x2, #2, lsl #32; mov wd, #1 << 28 */
	uint64_t at[8];
	int all = 0, step = 0, limit = 0, n = 0;
	for (int i = 0; i < eh->e_phnum; i++) {
		if (ph[i].p_type != PT_LOAD || !(ph[i].p_flags & PF_X) || ph[i].p_filesz < NEAR)
			continue;
		const uint32_t *w = (const uint32_t *)(bytes + ph[i].p_vaddr - lo);
		const uint64_t words = ph[i].p_filesz / 4;
		for (uint64_t k = 0; k + 8 < words && n < 8; k++) {
			uint64_t hi = 0;
			for (uint64_t j = k + 1; w[k] == ALL_LO && j < k + 8 && !hi; j++)
				hi = w[j] == ALL_HI ? j : 0;
			if (hi) {   /* the second time is 0x700 later in the same function */
				all++;
				at[n++] = (uint64_t)((const uint8_t *)&w[k] - bytes);
			} else if ((w[k] & ~31u) == ONE && all == 1 && ((const uint8_t *)&w[k] - bytes) - at[0] < NEAR) {
				step++;
				at[n++] = (uint64_t)((const uint8_t *)&w[k] - bytes);
			} else if ((w[k] & ~31u) == ONE && all == 2 && !limit && (w[k + 1] & 0xffe0fc1fu) == 0xeb00001fu &&
				   (w[k + 1] >> 16 & 31) == (w[k] & 31) && (w[k + 2] & 0xff00001fu) == 0x54000008u) {   /* cmp xn, xd; b.hi */
				limit++;
				at[n++] = (uint64_t)((const uint8_t *)&w[k] - bytes);
			}
		}
	}
	if (!n)
		return 0;
	if (all != 2 || step != 3 || limit != 1)
		return -1;
	for (int i = 0; i < n; i++) {
		uint32_t *w = (uint32_t *)(bytes + at[i]);
		if (*w == ALL_LO) {
			*w = 0xd2b08002;             /* mov x2, #33 << 26 */
			for (w++; *w != ALL_HI;)
				w++;
			*w = NX2_INSN_NOP;
		} else {
			*w = 0x52a08000 | (*w & 31);   /* mov wd, #1 << 26 */
		}
	}
	return 1;
}

/* The linker keeps 2 GiB of addresses more for a table of where each piece of
 * the address space has its check of indirect calls: 2 bytes for 256 KiB, for
 * 48 bits of address (libc/private/CFIShadow.h, kShadowSize). Ours end after 39
 * bits (host/sim/sim.c, window). "mov w1, #0x7fffffff" before "mov w3, #0x4022"
 * (private, anonymous, no reserve) is the size of that mmap. */
static int shrink_shadow(uint8_t *bytes, uint64_t lo, const Elf64_Ehdr *eh, const Elf64_Phdr *ph)
{
	const struct nx2h_info *h = nx2h_info();
	uint64_t end = h->image_hi;
	for (int i = 0; i < NX2H_HUGE_MAX; i++)
		end |= h->huge_hi[i];
	end >>= 39;
	const uint32_t size = end ? 0x52a80001 : 0x52a00801;   /* mov w1, #1 << 30: 47 bits; #1 << 22: 39 bits */
	int n = 0;
	for (int i = 0; i < eh->e_phnum; i++) {
		if (ph[i].p_type != PT_LOAD || !(ph[i].p_flags & PF_X))
			continue;
		uint32_t *w = (uint32_t *)(bytes + ph[i].p_vaddr - lo);
		for (uint64_t k = 0; k + 8 < ph[i].p_filesz / 4; k++)
			for (uint64_t j = k + 1; w[k] == 0x12b00001 && j < k + 8; j++)
				if (w[j] == 0x52880443) {
					w[k] = size;
					n++;
				}
	}
	return n;
}

/* The linker puts every library at a multiple of 256 KiB, because its table for
 * checked calls has one entry for that much (kLibraryAlignment). On a phone the
 * rest of each quarter of a MiB costs only addresses. Here the libraries of a
 * program lie in one block of memory, and what is between them is memory that
 * nobody uses: 40 MiB in every Java program, more than half a GiB in all, which
 * the first large game did not get (run 0045). 16 KiB are enough for the code.
 * With that the linker takes whatever place the runtime gives a library, and
 * nx2_mm_prepare_libraries() keeps 256 KiB for those that are in the table.
 * In the whole linker exactly two commands load this number: "mov wd, #0x40000",
 * for libraries with and without large pages. How many were found; only two are
 * changed. */
uint64_t nx2_linker_align = 256ULL << 10;

static int tighten_libraries(uint8_t *bytes, uint64_t lo, const Elf64_Ehdr *eh, const Elf64_Phdr *ph)
{
	uint32_t *at[2] = { NULL, NULL };
	int n = 0;
	for (int i = 0; i < eh->e_phnum; i++) {
		if (ph[i].p_type != PT_LOAD || !(ph[i].p_flags & PF_X))
			continue;
		uint32_t *w = (uint32_t *)(bytes + ph[i].p_vaddr - lo);
		for (uint64_t k = 0; k < ph[i].p_filesz / 4; k++)
			if ((w[k] & ~31u) == 0x52a00080u && n++ < 2)
				at[n - 1] = &w[k];
	}
	if (n != 2 || at[1] - at[0] > 0x400)   /* both in ElfReader::ReserveAddressSpace */
		return n == 2 ? -1 : n;
	for (int i = 0; i < 2; i++)
		*at[i] = 0x52880000u | (*at[i] & 31);   /* mov wd, #0x4000 */
	__atomic_store_n(&nx2_linker_align, 16ULL << 10, __ATOMIC_RELEASE);
	return 2;
}

static int host_prot(int prot)
{
	return (prot & 1 ? NX2H_PROT_R : 0) | (prot & 2 ? NX2H_PROT_W : 0) | (prot & 4 ? NX2H_PROT_X : 0);
}

/* islands RX, segments by their flags, the rest R */
static int make_ranges(struct nx2_image *img, const struct nx2_elf *e, uint64_t pre, uint64_t post)
{
	int nr = 0;
	if (pre)
		img->ranges[nr++] = (struct nx2h_range){ 0, pre, NX2H_PROT_R | NX2H_PROT_X };
	for (int i = 0; i < e->nseg; i++) {
		uint64_t a = pre + e->seg[i].start - e->lo, end = pre + e->seg[i].end - e->lo;
		int prot = host_prot(e->seg[i].prot);
		struct nx2h_range *last = nr ? &img->ranges[nr - 1] : NULL;
		if (last && last->offset + last->size > a) {
			/* shares a page with the previous segment */
			if (last->prot != prot) {
				NX2_LOGE(ELF, 6014, "%s: segments with different rights share a page", img->path);
				return -NX2_ENOEXEC;
			}
			if (end > last->offset + last->size)
				last->size = end - last->offset;
			continue;
		}
		if (nr >= NX2_MAX_RANGES - !!post)
			return -NX2_ENOEXEC;
		img->ranges[nr++] = (struct nx2h_range){ a, end - a, prot };
	}
	if (post)
		img->ranges[nr++] = (struct nx2h_range){ pre + e->hi - e->lo, post, NX2H_PROT_R | NX2H_PROT_X };
	img->nranges = nr;
	return 0;
}

/* The exact builds of Firefox and LibreWolf need a changed word or two
 * (firefox.c). Returns what the fingerprint of the changed code is. */
static uint64_t known_programs(const char *path, uint8_t *tmp, uint64_t span, uint64_t hash,
			       const Elf64_Shdr *sh, int shnum)
{
	if (!strcmp(path, "/usr/lib/firefox/libxul.so") && nx2_nursery_rewrite(tmp, span, hash)) {
		/* A cached plan made via another path for the same inode might
		 * otherwise omit the two new syscall veneers. */
		hash = nx2_fingerprint(hash, "nursery", 7);
		NX2_LOGI(ELF, 6021, "libxul: nursery reserve and commit enabled");
	}
	if (!strcmp(path, "/usr/lib/firefox/firefox") && nx2_firefox_abort_rewrite(tmp, span, hash)) {
		hash = nx2_fingerprint(hash, "mozabort", 8);
		NX2_LOGI(ELF, 6022, "Firefox: recursive abort isolated");
	}
	if (!strcmp(path, "/usr/lib/librewolf/libxul.so") && nx2_librewolf_nursery_rewrite(tmp, span)) {
		hash = nx2_fingerprint(hash, "nursery", 7);
		NX2_LOGI(ELF, 6021, "libxul: nursery reserve and commit enabled (LibreWolf)");
	}
	if ((!strcmp(path, "/usr/lib/librewolf/librewolf") || !strcmp(path, "/usr/lib/librewolf/librewolf-bin")) &&
	    nx2_librewolf_abort_rewrite(tmp, span)) {
		hash = nx2_fingerprint(hash, "mozabort", 8);
		NX2_LOGI(ELF, 6022, "LibreWolf: recursive abort isolated");
	}
	const size_t plen = strlen(path);
	if (plen >= 10 && !strcmp(path + plen - 10, "/libxul.so") && strncmp(path, "/usr/lib/", 9)) {
		if (nx2_gecko_nursery_rewrite(tmp, span)) {
			hash = nx2_fingerprint(hash, "nursery", 7);
			NX2_LOGI(ELF, 6021, "libxul: nursery reserve and commit enabled (found by its code)");
		} else {
			NX2_LOGW(ELF, 6023, "libxul: the nursery looks different, each JavaScript runtime takes 128 MiB");
		}
	}
	if (plen >= 14 && !strcmp(path + plen - 14, "/libmozglue.so")) {
		if (nx2_mozglue_abort_rewrite(tmp, span, sh, shnum)) {
			hash = nx2_fingerprint(hash, "mozabort", 8);
			NX2_LOGI(ELF, 6022, "libmozglue: recursive abort isolated");
		}
		if (nx2_mozglue_putenv_rewrite(tmp, span, sh, shnum)) {
			hash = nx2_fingerprint(hash, "mozenv", 6);
			NX2_LOGI(ELF, 6029, "libmozglue: MOZ_DEFAULT_PREFS hook enabled");
		}
	}
	return hash;
}

int nx2_image_load_fd(int fd, const char *path, const struct nx2_image_request *req, struct nx2_image **out)
{
	struct nx2_elf_load l = { .fd = fd, .path = path };
	if (req) {
		l.fixed = req->fixed;
		l.existing = req->existing;
		l.may_share = 1;
	}
	if (l.fixed) {
		/* The hidden address space beside the reservation is for the veneers. */
		struct nx2_elf e;
		if (!nx2_elf_probe(fd, 0, &e))
			return -NX2_ENOEXEC;
		uint64_t span = e.hi - e.lo;
		if (req->fixed < req->va_lo || req->fixed > req->end || span > req->end - req->fixed ||
		    req->fixed > req->va_hi || span > req->va_hi - req->fixed)
			return -NX2_ENOMEM;
		l.room_before = req->fixed - req->va_lo;
		l.room_behind = req->va_hi - req->fixed - span;
	}
	return nx2_image_load(&l, out);
}

int nx2_image_load(const struct nx2_elf_load *l, struct nx2_image **out)
{
	const int fd = l->fd;
	const char *path = l->path;
	Elf64_Ehdr eh;
	Elf64_Phdr *ph = NULL;
	Elf64_Shdr *sh = NULL;
	struct sites ss = { 0 };
	struct nx2_plan plan = {0};
	struct nx2_file_key key, after;
	struct nx2_elf e;
	struct place at = { 0 };
	int cacheable = nx2_file_key(fd, &key);
	struct nx2_elf_image *x = calloc(1, sizeof(*x));
	int rc = -NX2_ENOEXEC;
	if (!x)
		return -NX2_ENOMEM;
	struct nx2_image *img = &x->img;
	snprintf(img->path, sizeof(img->path), "%s", path);
	key.base = after.base = l->base;

	if (rd(fd, &eh, sizeof(eh), l->base) != sizeof(eh) || !header_fits(&eh))
		goto fail;
	const int ready = prepared(&eh);
	img->type = eh.e_type;
	ph = malloc(eh.e_phnum * sizeof(*ph));
	if (!ph || rd(fd, ph, eh.e_phnum * sizeof(*ph), l->base + eh.e_phoff) < 0)
		goto fail;
	uint64_t align = PAGE;
	if (segments(&eh, ph, l->base, &e, &align))
		goto fail;
	for (int i = 0; i < e.nseg; i++)
		if ((e.seg[i].prot & 6) == 6) {
			NX2_LOGE(ELF, 6010, "%s: writable and executable segment, Horizon cannot map it", path);
			goto fail;
		}
	for (int i = 0; i < eh.e_phnum; i++)
		if (ph[i].p_type == PT_INTERP && ph[i].p_filesz < sizeof(img->interp)) {
			if (rd(fd, img->interp, ph[i].p_filesz, l->base + ph[i].p_offset) < 0)
				goto fail;
			img->interp[ph[i].p_filesz] = 0;
		}
	if (eh.e_type == ET_EXEC) {
		NX2_LOGE(ELF, 6011, "%s: not position independent (ET_EXEC at %#llx): not supported", path,
			 (unsigned long long)e.lo);
		goto fail;
	}
	if (align > (2ULL << 20))
		align = 2ULL << 20;
	const uint64_t lo_p = e.lo, span = e.hi - e.lo;
	if (span > nx2h_info()->image_hi - nx2h_info()->image_lo)
		goto fail;
	const uint64_t room_before = l->fixed ? l->room_before : UINT64_MAX, room_behind = l->fixed ? l->room_behind : UINT64_MAX;
	const uint64_t pre_align = l->fixed ? PAGE : align;
	/* A cached layout predicts the final staging size. Read directly into
	 * private staging on this path. Check fresh contents before using ANY
	 * cached patch. A stale prediction only costs a temporary buffer. */
	uint64_t layout = nx2_fingerprint(0, &eh, sizeof(eh));
	layout = nx2_fingerprint(layout, ph, eh.e_phnum * sizeof(*ph));
	int candidate = cacheable && nx2_plan_lookup(&key, layout, &plan) &&
			!find_place(plan.sites, plan.count, span, pre_align, room_before, room_behind, &at);
	/* A cold load usually has either no veneers or one page behind the
	 * executable. Read straight into that layout and check the actual size
	 * after scanning. Run 0045 had one 80 MiB extent, never two at once. */
	uint64_t predicted = span, predicted_pre = 0;
	if (candidate) {
		predicted = at.pre + span + at.post;
		predicted_pre = at.pre;
	} else if (span >= SCRATCH_MIN && span < REACH && room_behind >= PAGE) {
		for (int i = 0; i < e.nseg; i++)
			if (e.seg[i].prot & NX2H_PROT_X) {
				predicted += PAGE;
				break;
			}
	}
	uint8_t *scratch = candidate || span >= SCRATCH_MIN ? nx2h_stage_alloc(predicted) : NULL;
	if (!scratch && predicted != span && span >= SCRATCH_MIN) {
		predicted_pre = 0;
		scratch = nx2h_stage_alloc(predicted = span);
	}
	uint8_t *tmp = scratch ? scratch + predicted_pre : calloc(1, span);
	if (!tmp && span < SCRATCH_MIN) {
		predicted_pre = 0;
		tmp = scratch = nx2h_stage_alloc(predicted = span);
	}
	const int dirty = scratch != NULL;
	if (!tmp) {
		free(plan.sites);
		rc = -NX2_ENOMEM;
		goto fail;
	}
	struct lkl_stat st_file;
	const uint64_t file_size = lkl_sys_fstat(fd, &st_file) ? 0 : (uint64_t)st_file.st_size;
	uint64_t filled = 0;
	for (int i = 0; i < e.nseg; i++) {
		const struct nx2_seg *s = &e.seg[i];
		uint64_t offset = s->start - lo_p, n = s->bytes;
		if (!n)
			continue;
		/* What is mapped is whole pages: before and behind the contents of
		 * a segment lie the neighbouring bytes of the file. Behind data a
		 * loader puts zeros there anyway. */
		if (!(s->prot & 2) && file_size > s->off)
			n = file_size - s->off < s->file_end - s->start ? file_size - s->off : s->file_end - s->start;
		if (dirty && offset > filled)
			memset(tmp + filled, 0, offset - filled);
		if (offset + n > filled)
			filled = offset + n;
		if (n < s->bytes || rd(fd, tmp + offset, n, s->off) < 0) {
			free(plan.sites);
			rc = -NX2_EIO;
			goto fail_tmp;
		}
	}
	if (dirty)
		memset(tmp + filled, 0, span - filled);
	if (eh.e_shoff && eh.e_shentsize == sizeof(Elf64_Shdr) && eh.e_shnum && eh.e_shnum < 4096) {
		sh = malloc(eh.e_shnum * sizeof(*sh));
		if (sh && rd(fd, sh, eh.e_shnum * sizeof(*sh), l->base + eh.e_shoff) < 0) {
			free(sh);
			sh = NULL;
		}
		if (!sh)
			cacheable = 0;
	}
	/* A racing writer must not populate the cache with a mixed version. */
	cacheable = cacheable && nx2_file_key(fd, &after) && !memcmp(&key, &after, offsetof(struct nx2_file_key, base));
	START_TIMER(scan);
	uint64_t hash = layout;
	if (cacheable) {
		img->file_dev = key.dev;
		img->file_ino = key.ino;
		if (sh)
			hash = nx2_fingerprint(hash, sh, eh.e_shnum * sizeof(*sh));
		if (!ready)   /* the disk of the others cannot be written to: inode and times are enough */
			visit_code(tmp, lo_p, span, &eh, ph, sh, &hash, NULL, NULL, NULL, NULL);
		if (!lo_p && !ready)
			hash = known_programs(path, tmp, span, hash, sh, eh.e_shnum);
	}
	int hit = candidate && cacheable && plan.fingerprint == hash && plan_matches(&plan, tmp, span);
	if (hit) {
		ss.v = plan.sites;
		ss.n = plan.count;
	} else {
		free(plan.sites);
		plan = (struct nx2_plan){ .fingerprint = hash };
		nx2_selfhash_find(tmp, &e, path, &plan.hash);
		int n = ready == NO_SITES ? 1 : visit_code(tmp, lo_p, span, &eh, ph, sh, NULL, &ss, &plan.stats, NULL, NULL);
		if (n < 0) {
			rc = -NX2_ENOMEM;
			goto fail_tmp;
		}
		if (!n)
			NX2_LOGW(ELF, 6012, "%s: no code sections, scanning executable segments", path);
		if (find_place(ss.v, ss.n, span, pre_align, room_before, room_behind, &at)) {
			NX2_LOGE(ELF, 6013, "%s: site out of reach of both veneer islands", path);
			goto fail_tmp;
		}
		plan.count = ss.n;
		plan.sites = ss.v;
	}
	STOP_TIMER(scan, scan_ns);
#ifdef NX2_SIM
	if (hit) nx2_load.plan_hits++;
	else nx2_load.plan_misses++;
#endif
	if (!ready && (!hit || plan.quiet)) {
		visit_code(tmp, lo_p, span, &eh, ph, sh, NULL, NULL, NULL, &plan.quiet, NULL);
		if (!hit && plan.quiet)
			NX2_LOGI(ELF, 6020, "%s: %d places write to address 0 before abort(): only the program will end there",
				 path, plan.quiet);
	}
	struct nx2_rewrite_stats st = plan.stats;
	START_TIMER(stage);
	uint64_t pre = at.pre, post = at.post, total = pre + span + post;
	if (scratch && predicted == total) {
		if (predicted_pre != pre)
			memmove(scratch + pre, tmp, span);
		img->stage = scratch;
	} else {
		img->stage = nx2h_stage_alloc(total);
		uint8_t *moved = !img->stage && scratch ? malloc(span) : NULL;
		if (moved) {   /* the guest has room for one of them only */
			memcpy(moved, tmp, span);
			nx2h_stage_free(scratch, predicted);
			scratch = NULL;
			tmp = moved;
			img->stage = nx2h_stage_alloc(total);
		}
		if (!img->stage) {
			rc = -NX2_ENOMEM;
			NX2_LOGE(MEM, 3010, "%s: no memory for a %llu KiB image", path, (unsigned long long)(total >> 10));
			goto fail_tmp;
		}
		memcpy((uint8_t *)img->stage + pre, tmp, span);
		if (scratch)
			nx2h_stage_free(scratch, predicted);
		else
			free(tmp);
	}
	uint8_t *S = img->stage;
	memset(S, 0, pre);
	memset(S + pre + span, 0, post);
	img->pre = pre;
	img->map_len = total;

	/* Offsets below count from the start of the staging pages. The veneers
	 * of a far island have offsets of its own mapping, moved by its distance. */
	int64_t far_delta = 0;
	if (at.far) {
		x->far_stage = nx2h_stage_alloc(at.far);
		x->far_base = x->far_stage ? nx2_va_near(NX2_VA_IMAGE, l->fixed + span, at.far) : 0;
		x->far_len = at.far;
		far_delta = (int64_t)(x->far_base - (l->fixed - pre));
		if (!x->far_base || far_delta < -(int64_t)REACH || far_delta > (int64_t)REACH) {
			NX2_LOGE(ELF, 6013, "%s: no address space for %llu KiB of veneers within reach", path,
				 (unsigned long long)(at.far >> 10));
			rc = -NX2_ENOMEM;
			goto fail_stage;
		}
		memset(x->far_stage, 0, at.far);
	}
	uint64_t used[NOWHERE + 1] = { 0 };
	for (int i = 0; i < ss.n; i++) {
		uint64_t site = pre + ss.v[i].offset, v;
		if (ss.v[i].kind == NX2_SITE_INPLACE) {
			if (hit) {
				struct nx2_site site_info;
				uint32_t word = ss.v[i].insn;
				if (nx2_classify(&word, &site_info) != NX2_SITE_INPLACE)
					goto fail_stage;
				memcpy(S + site, &word, 4);
			}
			continue;
		}
		enum side side = side_of(&ss.v[i], span, at.prefer);
		uint64_t n = used[side]++ * VENEER;
		v = side == BEHIND ? pre + span + n : side == BEFORE ? n : n + (uint64_t)far_delta;
		write_veneer(side == FAR ? (uint8_t *)x->far_stage + n : S + v, v, site, &ss.v[i]);
		int ok;
		uint32_t b = nx2_enc_b(site, v, &ok);
		if (!ok)
			goto fail_stage;
		memcpy(S + site, &b, 4);
	}
	img->nsites = (int)(used[BEHIND] + used[BEFORE] + used[FAR]);
	int unsigned_places = 0;
	if (!ready)
		visit_code(S + pre, lo_p, span, &eh, ph, sh, NULL, NULL, NULL, NULL, &unsigned_places);
	if (plan.hash.at) {   /* after every change: BoringSSL compares its code with a checksum and aborts */
		int branches = 0;   /* they depend on where the veneers are */
		for (int i = 0; i < ss.n; i++)
			branches |= ss.v[i].kind != NX2_SITE_INPLACE && ss.v[i].offset >= plan.hash.text && ss.v[i].offset < plan.hash.text_end;
		nx2_selfhash_renew(S + pre, &plan.hash, !branches);
	}
	STOP_TIMER(stage, stage_ns);

	if ((rc = make_ranges(img, &e, pre, post)))
		goto fail_stage;
	if (!hit && cacheable)
		nx2_plan_store(&key, layout, &plan);
	rc = -NX2_ENOEXEC;

	if (x->far_len) {
		const struct nx2h_range rx = { 0, x->far_len, NX2H_PROT_R | NX2H_PROT_X };
		NX2_OP(CODE, 4107, "veneers of %s at %#llx, %llu KiB", path, (unsigned long long)x->far_base,
		       (unsigned long long)(x->far_len >> 10));
		int mapped = map_stage(x->far_base, &x->far_stage, x->far_len, &rx, 1, path);
		if (mapped) {
			NX2_LOGE(CODE, 4101, "%s: veneers not mapped: %s", path, nx2h_strerror(mapped));
			rc = errno_of(mapped);
			goto fail_stage;
		}
	}
	const struct nx2_file_key *share = NULL;
	if (l->may_share && !l->fixed && cacheable && !ss.n && pure_data(&eh, ph, sh, S, lo_p, span))
		share = &key;
	x->bionic = is_bionic(&eh, ph, S + pre, lo_p, span, path, img->interp);
	x->checked = l->build && has_cfi_check(&eh, ph, S + pre, lo_p, span);
	const char *base = strrchr(path, '/');
	/* By its own name, too: where /proc is that of other processes, or none, the path is only "fd 3". The
	 * tags stayed in then, and the first malloc() of a shell ended the console (runs 0039 and 0040). */
	if (!ready && x->bionic && (!strcmp(base ? base + 1 : path, "libc.so") || !strcmp(own_name(&eh, ph, S + pre, lo_p, span), "libc.so"))) {
		int tags = untag_allocator(S + pre, lo_p, &eh, ph);
		if (tags)
			NX2_LOGI(ELF, 6021, "%s: %d places no longer tag the allocator's addresses", path, tags);
		else
			NX2_LOGW(ELF, 6022, "%s: no place found where the allocator tags addresses, it may end the program on the console", path);
		int small = our_libc(S + pre, span) ? 1 : shrink_allocator(S + pre, lo_p, &eh, ph);
		if (small <= 0) {
			/* A warning flushes both logs synchronously. Run 0045 had 138
			 * copies from the same two system files in 74 seconds. Keep
			 * the first of each kind, then report counts asynchronously. */
			static unsigned repeats[2][2];
			int bootstrap = !strcmp(path, "/system/lib64/bootstrap/libc.so");
			unsigned count = 1;
			if (bootstrap || !strcmp(path, "/apex/com.android.runtime/lib64/bionic/libc.so"))
				count = __atomic_add_fetch(&repeats[bootstrap][small < 0], 1, __ATOMIC_RELAXED);
			if (count == 1)
				NX2_LOGW(ELF, 6026, "%s: the allocator reserves its addresses in %s way, only about 23 programs fit at the same time",
					 path, small ? "a partly unknown" : "an unknown");
			else if (!(count % 64))
				NX2_LOGI(ELF, 6026, "%s: allocator layout %s (%u occurrences)", path, small ? "partly unknown" : "unknown", count);
		}
	}
	if (x->bionic && !strcmp(base ? base + 1 : path, "linker64") && shrink_shadow(S + pre, lo_p, &eh, ph) != 1)
		NX2_LOGW(ELF, 6027, "%s: its table for checked calls is not where it was, every program takes 2 GiB of addresses for it", path);
	if (x->bionic && !strcmp(base ? base + 1 : path, "linker64")) {
		const int found = tighten_libraries(S + pre, lo_p, &eh, ph);
		if (found != 2)
			NX2_LOGW(ELF, 6028, "%s: how it places libraries is not as known (%d), every Java program takes 40 MiB more", path, found);
	}
	rc = !l->build ? map_pages(img, l, share, align) : share || x->far_len ? -NX2_ENOEXEC : 0;   /* those stay on their own */
	if (rc) {
		if (x->far_len && nx2h_image_unmap(x->far_base, x->far_stage, x->far_len)) {
			NX2_LOGE(CODE, 4105, "retaining the veneers of %s", path);
			x->far_base = x->far_len = 0;
			x->far_stage = NULL;
		}
		goto fail_stage;
	}
#ifdef NX2_SIM
	nx2_load.images++;
#endif
	img->bias = img->map_base + pre - lo_p;
	img->lo = ~0ULL;
	x->nseg = e.nseg;
	for (int i = 0; i < e.nseg; i++) {
		x->seg[i] = e.seg[i];
		x->seg[i].start += img->bias;
		x->seg[i].file_end += img->bias;
		x->seg[i].end += img->bias;
	}
	img->entry = img->bias + eh.e_entry;
	img->phnum = eh.e_phnum;
	img->phdr = 0;
	for (int i = 0; i < eh.e_phnum; i++) {
		if (ph[i].p_type == PT_LOAD) {
			if (img->bias + ph[i].p_vaddr < img->lo)
				img->lo = img->bias + ph[i].p_vaddr;
			if (img->bias + ph[i].p_vaddr + ph[i].p_memsz > img->hi)
				img->hi = img->bias + ph[i].p_vaddr + ph[i].p_memsz;
		}
		if (ph[i].p_type == PT_PHDR)
			img->phdr = img->bias + ph[i].p_vaddr;
		if (ph[i].p_type == PT_GNU_RELRO) {
			img->relro_lo = img->bias + DOWN(ph[i].p_vaddr, PAGE);
			img->relro_hi = img->bias + DOWN(ph[i].p_vaddr + ph[i].p_memsz, PAGE);
		}
	}
	if (!img->phdr) {   /* phdrs inside the first segment */
		for (int i = 0; i < eh.e_phnum; i++)
			if (ph[i].p_type == PT_LOAD && ph[i].p_offset <= eh.e_phoff &&
			    eh.e_phoff < ph[i].p_offset + ph[i].p_filesz)
				img->phdr = img->bias + ph[i].p_vaddr + (eh.e_phoff - ph[i].p_offset);
	}
	img->refs = 1;
	/* The translated code of the framework, the system server and SystemUI, 300 MiB together: each is loaded once */
	if (span >= 48ULL << 20 && !strncmp(path, "/system", 7))
		nx2_cache_forget(fd, l->base, file_size - l->base);
	if (!l->build)
		NX2_LOGI(ELF, 6001, "loaded %s base=%#llx span=%lluK sites: svc=%u trap=%u mrs=%u inplace=%u unsigned=%d%s",
		 path, (unsigned long long)img->lo, (unsigned long long)((img->hi - img->lo) >> 10), st.svc,
		 st.brk + st.hvc_smc + st.msr_trap + st.sysreg_unknown, st.mrs_emu, st.inplace,
		 unsigned_places, x->far_len ? ", veneers elsewhere" : "");
	free(ph);
	free(sh);
	free(ss.v);
	*out = img;
	return 0;

fail_stage:
	nx2h_stage_free(img->stage, total);
	if (x->far_stage)
		nx2h_stage_free(x->far_stage, x->far_len);
	if (x->far_base)
		nx2_va_free(NX2_VA_IMAGE, x->far_base, x->far_len);
	goto fail;
fail_tmp:
	if (scratch)
		nx2h_stage_free(scratch, predicted);
	else
		free(tmp);
fail:
	if (rc == -NX2_ENOEXEC)
		NX2_LOGW(ELF, 6002, "%s: not a loadable aarch64 ELF object", path);
	free(ph);
	free(sh);
	free(ss.v);
	free(x);
	return rc;
}

#ifdef NX2_SIM
int nx2_image_prepare(uint8_t *file, uint64_t size, const char *path, int *places)
{
	Elf64_Ehdr *eh = (Elf64_Ehdr *)(void *)file;
	const Elf64_Phdr *ph = (const Elf64_Phdr *)(const void *)(file + sizeof(*eh));
	const Elf64_Shdr *sh = NULL;
	struct nx2_elf e = { 0 };
	struct nx2_selfhash hash;
	uint64_t align = PAGE;
	*places = 0;
	if (size < sizeof(*eh) || !header_fits(eh) || prepared(eh))
		return 0;
	if (eh->e_phoff > size || eh->e_phnum * sizeof(*ph) > size - eh->e_phoff)
		return -1;
	ph = (const Elf64_Phdr *)(const void *)(file + eh->e_phoff);
	if (eh->e_shoff && eh->e_shentsize == sizeof(*sh) && eh->e_shoff <= size && eh->e_shnum * sizeof(*sh) <= size - eh->e_shoff)
		sh = (const Elf64_Shdr *)(const void *)(file + eh->e_shoff);
	for (int i = 0; i < eh->e_phnum; i++)
		if (ph[i].p_type == PT_LOAD && (ph[i].p_offset > size || ph[i].p_filesz > size - ph[i].p_offset))
			return -1;
	if (segments(eh, ph, 0, &e, &align))
		return -1;
	const uint64_t span = e.hi - e.lo;
	uint8_t *mem = calloc(1, span);
	if (!mem)
		return -1;
	for (int i = 0; i < eh->e_phnum; i++)
		if (ph[i].p_type == PT_LOAD)
			memcpy(mem + ph[i].p_vaddr - e.lo, file + ph[i].p_offset, ph[i].p_filesz);
	nx2_selfhash_find(mem, &e, path, &hash);
	int quiet = 0, unsign = 0;
	struct sites none = { 0 };
	struct nx2_rewrite_stats st = { 0 };
	visit_code(mem, e.lo, span, eh, ph, sh, NULL, NULL, NULL, &quiet, NULL);
	visit_code(mem, e.lo, span, eh, ph, sh, NULL, NULL, NULL, NULL, &unsign);
	(void)visit_code(mem, e.lo, span, eh, ph, sh, NULL, &none, &st, NULL, NULL);   /* changes what it can in place */
	int sites = 0;
	for (int i = 0; i < none.n; i++)
		sites += none.v[i].kind != NX2_SITE_INPLACE;
	free(none.v);
	*places = quiet + unsign + (int)st.inplace;
	if (is_bionic(eh, ph, mem, e.lo, span, path, "") && !strcmp(own_name(eh, ph, mem, e.lo, span), "libc.so")) {
		const int tags = untag_allocator(mem, e.lo, eh, ph), small = our_libc(mem, span) ? 1 : shrink_allocator(mem, e.lo, eh, ph);
		if (!tags || small <= 0) {
			free(mem);
			return -1;      /* unknown: the loader says so with every start */
		}
		*places += tags + small;
	}
	if (hash.at)
		nx2_selfhash_renew(mem, &hash, 0);
	for (int i = 0; i < eh->e_phnum; i++)
		if (ph[i].p_type == PT_LOAD && !(ph[i].p_flags & PF_W))
			memcpy(file + ph[i].p_offset, mem + ph[i].p_vaddr - e.lo, ph[i].p_filesz);
	memcpy(eh->e_ident + MARK_AT, mark, sizeof(mark));
	eh->e_ident[EI_NIDENT - 1] = sites ? READY : NO_SITES;
	free(mem);
	return 1;
}
#endif

struct nx2_bundle {
	int refs;
	uint64_t base, len, va_len;
	void *stage;
};

static void bundle_put(struct nx2_bundle *b)
{
	if (--b->refs > 0)
		return;
	if (nx2h_image_unmap(b->base, b->stage, b->len)) {
		NX2_LOGE(CODE, 4105, "retaining %llu KiB of libraries that are still mapped", (unsigned long long)(b->len >> 10));
	} else {
		nx2h_stage_free(b->stage, b->len);
		nx2_va_free(NX2_VA_IMAGE, b->base, b->va_len);
	}
	free(b);
}

static int bundle_prot(int prot) { return prot & NX2H_PROT_W ? NX2H_PROT_R | NX2H_PROT_W : NX2H_PROT_R | NX2H_PROT_X; }

int nx2_bundle_ranges(const struct nx2_image *img, int *last)
{
	int n = 0;
	for (int i = 0; i < img->nranges; i++) {
		const int p = bundle_prot(img->ranges[i].prot);
		n += p != *last;
		*last = p;
	}
	return n;
}

int nx2_bundle_map(struct nx2_image **img, const uint64_t *at, int n, uint64_t len, uint64_t slack)
{
	struct nx2h_range r[NX2_BUNDLE_RANGES];
	struct nx2_bundle *b = calloc(1, sizeof(*b));
	void *stage = b ? nx2h_stage_alloc(len) : NULL;
	const uint64_t base = stage ? nx2_va_alloc(NX2_VA_IMAGE, len + slack, 2ULL << 20, 0) : 0;
	int nr = 0, rc = NX2H_ENOMEM;
	if (!base)
		goto fail;
	uint64_t done = 0;
	for (int i = 0; i < n; i++) {
		memset((uint8_t *)stage + done, 0, at[i] - done);
		memcpy((uint8_t *)stage + at[i], img[i]->stage, img[i]->map_len);
		done = at[i] + img[i]->map_len;
		/* what lies between two ranges counts to the first */
		for (int k = 0; k < img[i]->nranges; k++) {
			const int p = bundle_prot(img[i]->ranges[k].prot);
			if (nr && r[nr - 1].prot == p)
				continue;
			if (nr == NX2_BUNDLE_RANGES) {
				rc = NX2H_EINVAL;
				goto fail;
			}
			const uint64_t from = nr ? at[i] + img[i]->ranges[k].offset : 0;
			if (nr)
				r[nr - 1].size = from - r[nr - 1].offset;
			r[nr++] = (struct nx2h_range){ from, len - from, p };
		}
	}
	memset((uint8_t *)stage + done, 0, len - done);
	NX2_OP(CODE, 4100, "MapJitImage %d libraries at %#llx, %llu KiB, %d ranges", n, (unsigned long long)base,
	       (unsigned long long)(len >> 10), nr);
	rc = map_stage(base, &stage, len, r, nr, "libraries");
	if (rc)
		goto fail;
	*b = (struct nx2_bundle){ n, base, len, len + slack, stage };
	for (int i = 0; i < n; i++) {
		struct nx2_image *m = img[i];
		struct nx2_elf_image *x = nx2_elf_image(m);
		const uint64_t by = base + at[i];
		nx2h_stage_free(m->stage, m->map_len);
		m->stage = (uint8_t *)stage + at[i];
		m->bundle = b;
		m->map_base = by;
		m->bias += by;
		m->lo += by;
		m->hi += by;
		m->entry += by;
		m->phdr += m->phdr ? by : 0;
		m->relro_lo += m->relro_lo ? by : 0;
		m->relro_hi += m->relro_hi ? by : 0;
		for (int k = 0; k < x->nseg; k++) {
			x->seg[k].start += by;
			x->seg[k].file_end += by;
			x->seg[k].end += by;
		}
	}
	return 0;
fail:
	if (base)
		nx2_va_free(NX2_VA_IMAGE, base, len + slack);
	if (stage)
		nx2h_stage_free(stage, len);
	free(b);
	NX2_LOGW(CODE, 4109, "%d libraries not mapped together: %s", n, nx2h_strerror(rc));
	return errno_of(rc);
}

void nx2_image_free(struct nx2_image *img)
{
	if (!img || --img->refs > 0)
		return;
	if (img->shared && !ro_last(img->shared)) {
		free(img);
		return;
	}
	struct nx2_elf_image *x = nx2_elf_image(img);
	if (img->bundle || !img->map_base) {
		if (img->bundle)
			bundle_put(img->bundle);
		else    /* made, never mapped */
			nx2h_stage_free(img->stage, img->map_len);
		free(img);
		return;
	}
	if (nx2h_image_unmap(img->map_base, img->stage, img->map_len)) {
		NX2_LOGE(CODE, 4105, "retaining still-mapped image %s", img->path);
		free(img);
		return;
	}
	nx2h_stage_free(img->stage, img->map_len);
	if (img->owns_va)
		nx2_va_free(NX2_VA_IMAGE, img->map_base, img->map_len);
	if (x->far_len) {
		if (nx2h_image_unmap(x->far_base, x->far_stage, x->far_len)) {
			NX2_LOGE(CODE, 4105, "retaining the veneers of %s", img->path);
		} else {
			nx2h_stage_free(x->far_stage, x->far_len);
			nx2_va_free(NX2_VA_IMAGE, x->far_base, x->far_len);
		}
	}
	free(img);
}

int nx2_image_rights(const struct nx2_image *img, uint64_t addr)
{
	uint64_t off = addr - img->map_base;
	if (addr < img->map_base || off >= img->map_len)
		return 0;
	for (int i = 0; i < img->nranges; i++)
		if (off >= img->ranges[i].offset && off - img->ranges[i].offset < img->ranges[i].size)
			return img->ranges[i].prot;
	return NX2H_PROT_R;   /* what no range covers */
}

int nx2_image_fill(struct nx2_image *img, uint64_t addr, const void *from, uint64_t len)
{
	static const uint8_t zero[PAGE];
	while (len) {
		uint64_t n = PAGE - addr % PAGE < len ? PAGE - addr % PAGE : len;
		const void *src = from ? from : zero;
		if (nx2_image_rights(img, addr) & NX2H_PROT_W) {
			memcpy((void *)addr, src, n);
		} else if (memcmp((const void *)addr, src, n)) {
			int rc = nx2h_image_write(addr, src, n);
			if (rc) {
				NX2_LOGE(CODE, 4108, "%s: %#llx not written: %s", img->path, (unsigned long long)addr, nx2h_strerror(rc));
				return -NX2_ENOMEM;
			}
		}
		addr += n;
		len -= n;
		if (from)
			from = (const uint8_t *)from + n;
	}
	return 0;
}

/* RELRO: ld.so makes [relro_lo, relro_hi) read-only after relocating. RO
 * sets rights only when mapping, so the image is mapped again with the new
 * rights. This is done once, while the object's constructors have not run
 * yet (ld.so protects RELRO before calling them), so no thread executes the
 * object's code during the short window. Any other change of rights inside
 * an image is refused. */
int nx2_image_protect(struct nx2_image *img, uint64_t addr, uint64_t len, int prot)
{
	if (img->shared)
		return prot == NX2H_PROT_R ? 0 : -NX2_EACCES;
	uint64_t off_lo = addr - img->map_base, off_hi = off_lo + len;
	if (img->relro_lo && addr == img->relro_lo && addr + len == img->relro_hi && prot == NX2H_PROT_R) {
		if (img->relro_done)
			return 0;
		/* Fast RELRO (0.6.1): unmapping and re-mapping every .so just to
		 * drop W from RELRO pages copies ~1.7 GiB during Plasma start
		 * (~2.8 s QEMU, ~5 s Switch 2). Guest is not a security boundary
		 * (docs/architecture.md) and RELRO pages remain non-executable RW. Set
		 * NX2_STRICT_RELRO=1 to force full RO remapping. */
		const char *strict = getenv("NX2_STRICT_RELRO");
		if (!strict || strict[0] != '1') {
			img->relro_done = 1;
			return 0;
		}
		struct nx2h_range nr[NX2_MAX_RANGES + 2];
		int n = 0;
		for (int i = 0; i < img->nranges && n < NX2_MAX_RANGES + 1; i++) {
			struct nx2h_range r = img->ranges[i];
			uint64_t rs = r.offset, re = r.offset + r.size;
			if (re <= off_lo || rs >= off_hi) {
				nr[n++] = r;
				continue;
			}
			if (rs < off_lo)
				nr[n++] = (struct nx2h_range){ rs, off_lo - rs, r.prot };
			nr[n++] = (struct nx2h_range){ rs > off_lo ? rs : off_lo,
						       (re < off_hi ? re : off_hi) - (rs > off_lo ? rs : off_lo),
						       NX2H_PROT_R };
			if (re > off_hi)
				nr[n++] = (struct nx2h_range){ off_hi, re - off_hi, r.prot };
		}
		if (n > NX2_MAX_RANGES)
			return -NX2_ENOMEM;
		NX2_OP(CODE, 4102, "remap %s for RELRO", img->path);
		START_TIMER(remap);
		int rc = nx2h_image_unmap(img->map_base, img->stage, img->map_len);
		if (!rc)
			rc = nx2h_image_map(img->map_base, img->stage, img->map_len, nr, n);
		STOP_TIMER(remap, relro_ns);
		if (rc) {
			NX2_LOGF(CODE, 4103, "%s: RELRO remap failed: %s", img->path, nx2h_strerror(rc));
			return -NX2_ENOMEM;
		}
		memcpy(img->ranges, nr, (size_t)n * sizeof(nr[0]));
		img->nranges = n;
		img->relro_done = 1;
		return 0;
	}
	/* Same rights as mapped: nothing to do. PROT_NONE on gaps between
	 * segments: those pages stay readable (RO maps uncovered pages R);
	 * reported, no effect on a correct program. */
	for (int i = 0; i < img->nranges; i++) {
		struct nx2h_range r = img->ranges[i];
		if (off_lo >= r.offset && off_hi <= r.offset + r.size && r.prot == prot)
			return 0;
	}
	if (prot == NX2H_PROT_NONE) {
		NX2_LOGD(CODE, 4104, "%s: PROT_NONE inside image kept readable (+%#llx, %llu)", img->path,
			 (unsigned long long)off_lo, (unsigned long long)len);
		return 0;
	}
	NX2_LOGW(CODE, 4105, "%s: rights change inside image refused (+%#llx len %llu prot %d)", img->path,
		 (unsigned long long)off_lo, (unsigned long long)len, prot);
	return -NX2_EACCES;
}

/* execve's check: 1 = aarch64 ELF object, 2 = script (#!), else -ENOEXEC */
int nx2_image_check_fd(int fd, const char *path)
{
	unsigned char h[20];
	long n = lkl_sys_pread64(fd, (char *)h, sizeof(h), 0);
	if (n >= 2 && h[0] == '#' && h[1] == '!')
		return 2;
	if (n == (long)sizeof(h) && !memcmp(h, ELFMAG, SELFMAG) && h[4] == ELFCLASS64 && h[18] == EM_AARCH64) {
		if (h[16] != ET_EXEC)
			return 1;
		/* The shell can still say so. After the point of no return the
		 * program would just be gone. */
		NX2_LOGW(ELF, 6011, "%s: only runs at a fixed address, which the console does not have (GCC's own programs are like that)", path);
	}
	return -NX2_ENOEXEC;
}
