/* SPDX-License-Identifier: GPL-2.0-or-later
 * QEMU plugin verifying ARM64 AOT execution in OAT files and checking against
 * PAC/BTI instructions, implicit fault loads, and tagged-pointer accesses.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <glib.h>
#include <inttypes.h>
#include <qemu-plugin.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

/* Linux AArch64 syscall numbers used to track guest OAT file mappings. */
#define SYS_DUP 23
#define SYS_DUP3 24
#define SYS_FCNTL 25
#define SYS_OPENAT 56
#define SYS_CLOSE 57
#define SYS_RT_SIGRETURN 139
#define SYS_MUNMAP 215
#define SYS_MMAP 222

#define FCNTL_DUPFD 0
#define FCNTL_DUPFD_CLOEXEC 1030
#define MMAP_FLAG_FIXED 0x10

#define MAX_FDS 4096
#define MAX_MAPS 256
#define MAX_METHODS 64
#define MAX_CPUS 512
#define MAX_TAG_LOG 32

enum region_kind {
	KIND_NONE = 0,
	KIND_APP = 1,
	KIND_BOOT = 2,
};

struct map_entry {
	uint64_t start;
	uint64_t end;
	uint64_t file_off;
	enum region_kind kind;
};

struct method_spec {
	char name[128];
	uint64_t off;
	uint64_t size;
};

struct vcpu_stats {
	uint64_t app_tbs;
	uint64_t app_insns;
	uint64_t boot_tbs;
	uint64_t boot_insns;
	uint64_t other_tbs;
	uint64_t other_insns;
	uint64_t oat_pac_insns;
	uint64_t oat_ldr_zr_insns;
	uint64_t method_entries[MAX_METHODS];
	uint64_t method_insns[MAX_METHODS];
};

struct mem_check_ctx {
	uint64_t pc;
	uint64_t elf_off;
	enum region_kind kind;
	int rn;
};

struct pending_sys {
	int64_t num;
	enum region_kind open_kind;
	int dup_src_fd;
	int fcntl_cmd;
	uint64_t mmap_addr;
	uint64_t mmap_len;
	uint64_t mmap_flags;
	int mmap_fd;
	uint64_t mmap_off;
};

static char app_suffix[256];
static char boot_suffix[256];
static char out_path[512];
static struct method_spec methods[MAX_METHODS];
static int n_methods;

static GMutex state_lock;
static enum region_kind fd_kinds[MAX_FDS];
static struct map_entry maps[MAX_MAPS];
static int n_maps;
static uint64_t app_map_count;
static uint64_t boot_map_count;

static struct qemu_plugin_scoreboard *stats_score;
static struct qemu_plugin_register *xreg[MAX_CPUS][31];
static uint64_t oat_tagged_b4;
static uint64_t oat_tagged_other;
static uint64_t oat_mem_checked;
static uint64_t sigreturn_calls;
static uint64_t discon_exceptions;
static uint64_t discon_interrupts;
static int n_tag_logged;
static uint64_t tag_logged_pc[MAX_TAG_LOG];
static int n_pac_logged;
static int n_ldr_zr_logged;

static __thread struct pending_sys t_sys;
static __thread GByteArray *t_buf;

static uint64_t page_align_up(uint64_t len)
{
	return (len + 4095ull) & ~4095ull;
}

static bool has_suffix(const char *str, const char *suffix)
{
	size_t slen = strlen(str);
	size_t flen = strlen(suffix);

	if (flen == 0 || slen < flen)
		return false;
	if (strcmp(str + slen - flen, suffix) != 0)
		return false;
	return slen == flen || str[slen - flen - 1] == '/';
}

static bool read_guest_cstr(uint64_t vaddr, char *dst, size_t cap)
{
	size_t pos = 0;

	/* Strip top-byte tag (TBI) because stock bionic Scudo tags heap strings with 0xb4. */
	vaddr &= 0x00ffffffffffffffull;
	if (!t_buf)
		t_buf = g_byte_array_new();
	while (pos + 1 < cap) {
		size_t page_rem = 4096u - (size_t)((vaddr + pos) & 4095u);
		size_t want = cap - 1 - pos;

		if (want > 64)
			want = 64;
		if (want > page_rem)
			want = page_rem;
		g_byte_array_set_size(t_buf, 0);
		if (!qemu_plugin_read_memory_vaddr(vaddr + pos, t_buf, want) || t_buf->len < want) {
			dst[pos] = '\0';
			return pos > 0;
		}
		for (size_t i = 0; i < want; i++) {
			char c = (char)t_buf->data[i];
			dst[pos++] = c;
			if (c == '\0')
				return true;
		}
	}
	dst[cap - 1] = '\0';
	return true;
}

/* Remove or split any existing tracked region overlapping [start, end). */
static void maps_unmap_locked(uint64_t start, uint64_t end)
{
	int i = 0;

	while (i < n_maps) {
		struct map_entry m = maps[i];

		if (end <= m.start || start >= m.end) {
			i++;
			continue;
		}
		if (start <= m.start && end >= m.end) {
			maps[i] = maps[--n_maps];
			continue;
		}
		if (start <= m.start && end < m.end) {
			maps[i].file_off += end - m.start;
			maps[i].start = end;
			i++;
			continue;
		}
		if (start > m.start && end >= m.end) {
			maps[i].end = start;
			i++;
			continue;
		}
		maps[i].end = start;
		if (n_maps < MAX_MAPS) {
			maps[n_maps].start = end;
			maps[n_maps].end = m.end;
			maps[n_maps].file_off = m.file_off + (end - m.start);
			maps[n_maps].kind = m.kind;
			n_maps++;
		}
		i++;
	}
}

static bool maps_lookup(uint64_t pc, struct map_entry *out)
{
	bool found = false;

	g_mutex_lock(&state_lock);
	for (int i = 0; i < n_maps; i++) {
		if (pc >= maps[i].start && pc < maps[i].end) {
			*out = maps[i];
			found = true;
			break;
		}
	}
	g_mutex_unlock(&state_lock);
	return found;
}

static void on_vcpu_init(unsigned int cpu, void *userdata)
{
	GArray *all = qemu_plugin_get_registers();

	for (guint i = 0; cpu < MAX_CPUS && i < all->len; i++) {
		const qemu_plugin_reg_descriptor *d = &g_array_index(all, qemu_plugin_reg_descriptor, i);

		if (d->name[0] == 'x' && d->name[1] >= '0' && d->name[1] <= '9') {
			int n = atoi(d->name + 1);
			if (n >= 0 && n < 31)
				xreg[cpu][n] = d->handle;
		}
	}
	g_array_free(all, TRUE);
}

static void on_syscall(unsigned int vcpu, int64_t num, uint64_t a1, uint64_t a2, uint64_t a3,
		uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t a8, void *userdata)
{
	t_sys.num = num;
	t_sys.open_kind = KIND_NONE;
	t_sys.dup_src_fd = -1;
	t_sys.fcntl_cmd = -1;

	if (num == SYS_OPENAT) {
		char path[512];

		if (read_guest_cstr(a2, path, sizeof(path))) {
			if (has_suffix(path, app_suffix))
				t_sys.open_kind = KIND_APP;
			else if (has_suffix(path, boot_suffix))
				t_sys.open_kind = KIND_BOOT;
		}
	} else if (num == SYS_CLOSE) {
		int fd = (int)a1;

		if (fd >= 0 && fd < MAX_FDS) {
			g_mutex_lock(&state_lock);
			fd_kinds[fd] = KIND_NONE;
			g_mutex_unlock(&state_lock);
		}
	} else if (num == SYS_DUP || num == SYS_DUP3) {
		t_sys.dup_src_fd = (int)a1;
	} else if (num == SYS_FCNTL) {
		t_sys.dup_src_fd = (int)a1;
		t_sys.fcntl_cmd = (int)a2;
	} else if (num == SYS_MMAP) {
		t_sys.mmap_addr = a1;
		t_sys.mmap_len = a2;
		t_sys.mmap_flags = a4;
		t_sys.mmap_fd = (int)(int64_t)a5;
		t_sys.mmap_off = a6;
	} else if (num == SYS_MUNMAP) {
		uint64_t len = page_align_up(a2);

		if (len > 0) {
			g_mutex_lock(&state_lock);
			maps_unmap_locked(a1, a1 + len);
			g_mutex_unlock(&state_lock);
		}
	} else if (num == SYS_RT_SIGRETURN) {
		__atomic_fetch_add(&sigreturn_calls, 1, __ATOMIC_RELAXED);
	}
}

static void on_syscall_ret(unsigned int vcpu, int64_t num, int64_t ret, void *userdata)
{
	if (num != t_sys.num)
		return;
	if (num == SYS_OPENAT) {
		if (ret >= 0 && ret < MAX_FDS) {
			g_mutex_lock(&state_lock);
			fd_kinds[ret] = t_sys.open_kind;
			g_mutex_unlock(&state_lock);
		}
	} else if (num == SYS_DUP || num == SYS_DUP3 ||
			(num == SYS_FCNTL && (t_sys.fcntl_cmd == FCNTL_DUPFD ||
					t_sys.fcntl_cmd == FCNTL_DUPFD_CLOEXEC))) {
		if (ret >= 0 && ret < MAX_FDS && t_sys.dup_src_fd >= 0 && t_sys.dup_src_fd < MAX_FDS) {
			g_mutex_lock(&state_lock);
			fd_kinds[ret] = fd_kinds[t_sys.dup_src_fd];
			g_mutex_unlock(&state_lock);
		}
	} else if (num == SYS_MMAP) {
		uint64_t uret = (uint64_t)ret;

		/* Linux returns -errno in [-4095, -1] on mmap failure. */
		if (uret == 0 || uret >= (uint64_t)-4095ll)
			return;
		uint64_t len = page_align_up(t_sys.mmap_len);
		if (len == 0)
			return;

		g_mutex_lock(&state_lock);
		enum region_kind kind = KIND_NONE;
		if (t_sys.mmap_fd >= 0 && t_sys.mmap_fd < MAX_FDS)
			kind = fd_kinds[t_sys.mmap_fd];
		if (kind != KIND_NONE || (t_sys.mmap_flags & MMAP_FLAG_FIXED))
			maps_unmap_locked(uret, uret + len);
		if (kind != KIND_NONE && n_maps < MAX_MAPS) {
			maps[n_maps].start = uret;
			maps[n_maps].end = uret + len;
			maps[n_maps].file_off = t_sys.mmap_off;
			maps[n_maps].kind = kind;
			n_maps++;
			if (kind == KIND_APP)
				app_map_count++;
			else if (kind == KIND_BOOT)
				boot_map_count++;
		}
		g_mutex_unlock(&state_lock);
	}
}

static void on_discon(unsigned int vcpu, enum qemu_plugin_discon_type type,
		uint64_t from_pc, uint64_t to_pc, void *userdata)
{
	if (type == QEMU_PLUGIN_DISCON_EXCEPTION)
		__atomic_fetch_add(&discon_exceptions, 1, __ATOMIC_RELAXED);
	else if (type == QEMU_PLUGIN_DISCON_INTERRUPT)
		__atomic_fetch_add(&discon_interrupts, 1, __ATOMIC_RELAXED);
}

static bool is_pac_or_bti(uint32_t w)
{
	/* HINT-space PAC instructions (paciasp/autiasp/pacibsp/autibsp/etc.). */
	if (w == 0xd503233fu || w == 0xd50323bfu || w == 0xd503237fu || w == 0xd50323ffu ||
			w == 0xd503231fu || w == 0xd503239fu || w == 0xd503235fu || w == 0xd50323dfu ||
			w == 0xd503211fu || w == 0xd503215fu || w == 0xd503219fu || w == 0xd50321dfu ||
			w == 0xd50320ffu)
		return true;
	/* BTI landing pads (bti / bti c / bti j / bti jc). */
	if ((w & 0xffffff3fu) == 0xd503241fu)
		return true;
	/* Authenticated branches and returns (retaa, retab, braa, blraa, etc.). */
	if (w == 0xd65f0bffu || w == 0xd65f0fffu)
		return true;
	if ((w & 0xffdff800u) == 0xd71f0800u || (w & 0xffbff800u) == 0xd61f0800u)
		return true;
	/* Data-processing PAC/AUT/XPAC encodings (opcode2=00001, opcode[5:3]=000). */
	if ((w & 0xffffe000u) == 0xdac10000u)
		return true;
	return false;
}

static bool is_ldr_zero_reg(uint32_t w)
{
	/* ldrb/ldrh/ldr wzr/xzr, [Xn, #uimm] (unsigned offset). */
	if ((w & 0x3fc0001fu) == 0x3940001fu)
		return true;
	/* ldurb/ldurh/ldur wzr/xzr, [Xn, #simm] or pre/post-indexed into wzr/xzr. */
	if ((w & 0x3fe00c1fu) == 0x3840001fu || (w & 0x3fe00c1fu) == 0x3840041fu ||
			(w & 0x3fe00c1fu) == 0x38400c1fu)
		return true;
	/* ldrb/ldrh/ldr wzr/xzr, [Xn, Xm] (register offset). */
	if ((w & 0x3fe00c1fu) == 0x3860081fu)
		return true;
	return false;
}

static void check_tagged_base(unsigned int cpu, void *userdata)
{
	const struct mem_check_ctx *ctx = userdata;
	uint64_t val = 0;

	__atomic_fetch_add(&oat_mem_checked, 1, __ATOMIC_RELAXED);
	if (cpu >= MAX_CPUS || !xreg[cpu][ctx->rn])
		return;
	if (!t_buf)
		t_buf = g_byte_array_new();
	g_byte_array_set_size(t_buf, 0);
	if (!qemu_plugin_read_register(xreg[cpu][ctx->rn], t_buf) || t_buf->len < 8)
		return;
	memcpy(&val, t_buf->data, 8);
	uint8_t tag = (uint8_t)(val >> 56);
	if (tag == 0)
		return;
	if (tag == 0xb4u) {
		/* Stock bionic Scudo tags malloc/new pointers (e.g. Thread* in x19) with 0xb4. */
		__atomic_fetch_add(&oat_tagged_b4, 1, __ATOMIC_RELAXED);
		return;
	}
	__atomic_fetch_add(&oat_tagged_other, 1, __ATOMIC_RELAXED);
	g_mutex_lock(&state_lock);
	int i = 0;
	while (i < n_tag_logged && tag_logged_pc[i] != ctx->pc)
		i++;
	if (i == n_tag_logged && n_tag_logged < MAX_TAG_LOG) {
		tag_logged_pc[n_tag_logged++] = ctx->pc;
		fprintf(stderr, "oat_probe: unexpected tagged base x%d=%#" PRIx64
			" at pc=%#" PRIx64 " (off=%#" PRIx64 ")\n",
			ctx->rn, val, ctx->pc, ctx->elf_off);
	}
	g_mutex_unlock(&state_lock);
}

static qemu_plugin_u64 stat_u64(size_t offset)
{
	qemu_plugin_u64 entry = { stats_score, offset };

	return entry;
}

static void on_tb_trans(struct qemu_plugin_tb *tb, void *userdata)
{
	uint64_t tb_pc = qemu_plugin_tb_vaddr(tb);
	size_t n_insns = qemu_plugin_tb_n_insns(tb);
	struct map_entry region;

	if (!maps_lookup(tb_pc, &region)) {
		qemu_plugin_register_vcpu_tb_exec_inline_per_vcpu(tb, QEMU_PLUGIN_INLINE_ADD_U64,
			stat_u64(offsetof(struct vcpu_stats, other_tbs)), 1);
		qemu_plugin_register_vcpu_tb_exec_inline_per_vcpu(tb, QEMU_PLUGIN_INLINE_ADD_U64,
			stat_u64(offsetof(struct vcpu_stats, other_insns)), n_insns);
		return;
	}

	if (region.kind == KIND_APP) {
		qemu_plugin_register_vcpu_tb_exec_inline_per_vcpu(tb, QEMU_PLUGIN_INLINE_ADD_U64,
			stat_u64(offsetof(struct vcpu_stats, app_tbs)), 1);
		qemu_plugin_register_vcpu_tb_exec_inline_per_vcpu(tb, QEMU_PLUGIN_INLINE_ADD_U64,
			stat_u64(offsetof(struct vcpu_stats, app_insns)), n_insns);
	} else {
		qemu_plugin_register_vcpu_tb_exec_inline_per_vcpu(tb, QEMU_PLUGIN_INLINE_ADD_U64,
			stat_u64(offsetof(struct vcpu_stats, boot_tbs)), 1);
		qemu_plugin_register_vcpu_tb_exec_inline_per_vcpu(tb, QEMU_PLUGIN_INLINE_ADD_U64,
			stat_u64(offsetof(struct vcpu_stats, boot_insns)), n_insns);
	}

	for (size_t i = 0; i < n_insns; i++) {
		struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
		uint64_t ipc = qemu_plugin_insn_vaddr(insn);
		uint64_t elf_off = (ipc - region.start) + region.file_off;
		uint32_t w = 0;

		if (region.kind == KIND_APP) {
			for (int m = 0; m < n_methods; m++) {
				if (elf_off == methods[m].off) {
					qemu_plugin_register_vcpu_insn_exec_inline_per_vcpu(insn,
						QEMU_PLUGIN_INLINE_ADD_U64,
						stat_u64(offsetof(struct vcpu_stats, method_entries) +
							(size_t)m * sizeof(uint64_t)), 1);
				}
				if (elf_off >= methods[m].off && elf_off < methods[m].off + methods[m].size) {
					qemu_plugin_register_vcpu_insn_exec_inline_per_vcpu(insn,
						QEMU_PLUGIN_INLINE_ADD_U64,
						stat_u64(offsetof(struct vcpu_stats, method_insns) +
							(size_t)m * sizeof(uint64_t)), 1);
				}
			}
		}

		if (qemu_plugin_insn_data(insn, &w, 4) != 4)
			continue;

		if (is_pac_or_bti(w)) {
			qemu_plugin_register_vcpu_insn_exec_inline_per_vcpu(insn,
				QEMU_PLUGIN_INLINE_ADD_U64,
				stat_u64(offsetof(struct vcpu_stats, oat_pac_insns)), 1);
			g_mutex_lock(&state_lock);
			if (n_pac_logged < 16) {
				n_pac_logged++;
				fprintf(stderr, "oat_probe: PAC/BTI insn %#010x at pc=%#" PRIx64 " (off=%#" PRIx64 ")\n",
					w, ipc, elf_off);
			}
			g_mutex_unlock(&state_lock);
		}

		if (is_ldr_zero_reg(w)) {
			qemu_plugin_register_vcpu_insn_exec_inline_per_vcpu(insn,
				QEMU_PLUGIN_INLINE_ADD_U64,
				stat_u64(offsetof(struct vcpu_stats, oat_ldr_zr_insns)), 1);
			g_mutex_lock(&state_lock);
			if (n_ldr_zr_logged < 16) {
				n_ldr_zr_logged++;
				fprintf(stderr, "oat_probe: ldr wzr/xzr %#010x at pc=%#" PRIx64 " (off=%#" PRIx64 ")\n",
					w, ipc, elf_off);
			}
			g_mutex_unlock(&state_lock);
		}

		/* Check base register of non-sp, non-literal loads/stores in OAT code. */
		if ((w & 0x0a000000u) == 0x08000000u && (w & 0x3b000000u) != 0x18000000u &&
				((w >> 5) & 31u) != 31u) {
			struct mem_check_ctx *ctx = g_new(struct mem_check_ctx, 1);

			ctx->pc = ipc;
			ctx->elf_off = elf_off;
			ctx->kind = region.kind;
			ctx->rn = (int)((w >> 5) & 31u);
			qemu_plugin_register_vcpu_insn_exec_cb(insn, check_tagged_base,
				QEMU_PLUGIN_CB_R_REGS, ctx);
		}
	}
}

static void on_atexit(void *userdata)
{
	FILE *f = stderr;
	bool opened = false;

	if (out_path[0] != '\0') {
		FILE *fp = fopen(out_path, "w");
		if (fp) {
			f = fp;
			opened = true;
		}
	}

	uint64_t app_tbs = qemu_plugin_u64_sum(stat_u64(offsetof(struct vcpu_stats, app_tbs)));
	uint64_t app_insns = qemu_plugin_u64_sum(stat_u64(offsetof(struct vcpu_stats, app_insns)));
	uint64_t boot_tbs = qemu_plugin_u64_sum(stat_u64(offsetof(struct vcpu_stats, boot_tbs)));
	uint64_t boot_insns = qemu_plugin_u64_sum(stat_u64(offsetof(struct vcpu_stats, boot_insns)));
	uint64_t other_tbs = qemu_plugin_u64_sum(stat_u64(offsetof(struct vcpu_stats, other_tbs)));
	uint64_t other_insns = qemu_plugin_u64_sum(stat_u64(offsetof(struct vcpu_stats, other_insns)));
	uint64_t pac_insns = qemu_plugin_u64_sum(stat_u64(offsetof(struct vcpu_stats, oat_pac_insns)));
	uint64_t ldr_zr_insns = qemu_plugin_u64_sum(stat_u64(offsetof(struct vcpu_stats, oat_ldr_zr_insns)));

	fprintf(f, "OAT_PROBE_SUMMARY app_maps=%" PRIu64 " boot_maps=%" PRIu64 "\n",
		app_map_count, boot_map_count);
	fprintf(f, "OAT_PROBE_EXEC app_tbs=%" PRIu64 " app_insns=%" PRIu64
		" boot_tbs=%" PRIu64 " boot_insns=%" PRIu64
		" other_tbs=%" PRIu64 " other_insns=%" PRIu64 "\n",
		app_tbs, app_insns, boot_tbs, boot_insns, other_tbs, other_insns);
	fprintf(f, "OAT_PROBE_CHECKS oat_pac_insns=%" PRIu64 " oat_ldr_zr_insns=%" PRIu64
		" oat_mem_checked=%" PRIu64 " oat_tagged_b4=%" PRIu64 " oat_tagged_other=%" PRIu64
		" sigreturn_calls=%" PRIu64 " discon_exceptions=%" PRIu64
		" discon_interrupts=%" PRIu64 "\n",
		pac_insns, ldr_zr_insns, oat_mem_checked, oat_tagged_b4, oat_tagged_other,
		sigreturn_calls, discon_exceptions, discon_interrupts);

	for (int m = 0; m < n_methods; m++) {
		uint64_t entries = qemu_plugin_u64_sum(stat_u64(
			offsetof(struct vcpu_stats, method_entries) + (size_t)m * sizeof(uint64_t)));
		uint64_t insns = qemu_plugin_u64_sum(stat_u64(
			offsetof(struct vcpu_stats, method_insns) + (size_t)m * sizeof(uint64_t)));

		fprintf(f, "OAT_PROBE_METHOD name=%s off=%#" PRIx64 " size=%" PRIu64
			" entries=%" PRIu64 " insns=%" PRIu64 "\n",
			methods[m].name, methods[m].off, methods[m].size, entries, insns);
	}

	if (opened)
		fclose(f);
	qemu_plugin_scoreboard_free(stats_score);
}

static bool parse_method_arg(const char *spec)
{
	const char *c1 = strchr(spec, ':');

	if (!c1 || n_methods >= MAX_METHODS)
		return false;
	const char *c2 = strchr(c1 + 1, ':');
	if (!c2)
		return false;

	size_t nlen = (size_t)(c1 - spec);
	if (nlen == 0 || nlen >= sizeof(methods[0].name))
		return false;
	memcpy(methods[n_methods].name, spec, nlen);
	methods[n_methods].name[nlen] = '\0';
	methods[n_methods].off = strtoull(c1 + 1, NULL, 0);
	methods[n_methods].size = strtoull(c2 + 1, NULL, 0);
	n_methods++;
	return true;
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info,
		int argc, char **argv)
{
	for (int i = 0; i < argc; i++) {
		if (strncmp(argv[i], "app=", 4) == 0) {
			snprintf(app_suffix, sizeof(app_suffix), "%s", argv[i] + 4);
		} else if (strncmp(argv[i], "boot=", 5) == 0) {
			snprintf(boot_suffix, sizeof(boot_suffix), "%s", argv[i] + 5);
		} else if (strncmp(argv[i], "out=", 4) == 0) {
			snprintf(out_path, sizeof(out_path), "%s", argv[i] + 4);
		} else if (strncmp(argv[i], "method=", 7) == 0) {
			if (!parse_method_arg(argv[i] + 7)) {
				fprintf(stderr, "oat_probe: invalid method argument: %s\n", argv[i]);
				return -1;
			}
		} else {
			fprintf(stderr, "oat_probe: unknown argument: %s\n", argv[i]);
			return -1;
		}
	}

	if (app_suffix[0] == '\0' || boot_suffix[0] == '\0') {
		fprintf(stderr, "oat_probe: app=<suffix> and boot=<suffix> are required\n");
		return -1;
	}

	stats_score = qemu_plugin_scoreboard_new(sizeof(struct vcpu_stats));
	qemu_plugin_register_vcpu_init_cb(id, on_vcpu_init, NULL);
	qemu_plugin_register_vcpu_syscall_cb(id, on_syscall, NULL);
	qemu_plugin_register_vcpu_syscall_ret_cb(id, on_syscall_ret, NULL);
	qemu_plugin_register_vcpu_discon_cb(id, QEMU_PLUGIN_DISCON_EXCEPTION | QEMU_PLUGIN_DISCON_INTERRUPT,
		on_discon, NULL);
	qemu_plugin_register_vcpu_tb_trans_cb(id, on_tb_trans, NULL);
	qemu_plugin_register_atexit_cb(id, on_atexit, NULL);
	return 0;
}
