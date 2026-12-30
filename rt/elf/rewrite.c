/* SPDX-License-Identifier: GPL-2.0-or-later
 * Classification of guest instructions that must not reach Horizon's kernel.
 * See rewrite.h. Encodings: Arm ARM (DDI 0487), C6 "A64 instruction set".
 */
#include "rewrite.h"
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

/* Timer frequency reported for CNTFRQ_EL0; the host sets it to the counter
 * that CNTPCT_EL0 really runs at (Horizon: 19.2 MHz system tick). */
uint64_t nx2_rewrite_cntfrq = 19200000;

#define SR(op0, op1, crn, crm, op2) NX2_SYSREG(op0, op1, crn, crm, op2)

/* ID register values consistent with the AT_HWCAP the host advertises
 * (host/sim/sim.c, host/horizon): FP ASIMD AES PMULL SHA1 SHA2 CRC32 ATOMICS
 * FPHP ASIMDHP ASIMDRDM LRCPC DCPOP ASIMDDP. */
uint64_t nx2_sysreg_value(uint16_t r, int *known, int *trap)
{
	*known = 1;
	*trap = 0;
	switch (r) {
	case SR(3, 0, 0, 0, 0): return 0x410fd4b0;             /* MIDR_EL1: Arm Cortex-A78C r0p0 */
	case SR(3, 0, 0, 0, 5): return 0x80000000;             /* MPIDR_EL1 */
	case SR(3, 0, 0, 0, 6): return 0;                      /* REVIDR_EL1 */
	case SR(3, 0, 0, 4, 0): return 0x0000000000110011ULL;  /* ID_AA64PFR0: EL0/EL1 A64, FP+FP16, ASIMD+FP16 */
	case SR(3, 0, 0, 4, 1): return 0;                      /* ID_AA64PFR1 */
	case SR(3, 0, 0, 6, 0):                                /* ID_AA64ISAR0 */
		return (2ULL << 4) | (1ULL << 8) | (1ULL << 12) | (1ULL << 16) | (2ULL << 20) |
		       (1ULL << 28) | (1ULL << 44);
	case SR(3, 0, 0, 6, 1): return (1ULL << 0) | (1ULL << 20); /* ID_AA64ISAR1: DPB, LRCPC */
	case SR(3, 0, 0, 7, 0): return 0x2;                    /* ID_AA64MMFR0: PARange 40 bit */
	case SR(3, 3, 0, 0, 1): return 0x8444c004;             /* CTR_EL0: 64-byte lines, PIPT I-cache */
	case SR(3, 3, 14, 0, 0): return nx2_rewrite_cntfrq;    /* CNTFRQ_EL0 */
	}
	/* Remaining ID space (op0=3, op1=0, CRn=0, CRm 1..7): RAZ, as Linux */
	if ((r & ~0x3fu) == SR(3, 0, 0, 0, 0) || (((r >> 7) & 0xf) == 0 && ((r >> 11) & 7) == 0 &&
						 (r >> 14) == 1 && ((r >> 3) & 0xf) >= 1 &&
						 ((r >> 3) & 0xf) <= 7))
		return 0;
	/* Debug comms (op0=2): read as zero */
	if ((r >> 14) == 0)
		return 0;
	*known = 0;
	*trap = 1;
	return 0;
}

/* MRS/MSR at EL0 that stay native (allowed on Horizon as on Linux). */
static int el0_native(uint16_t r, int write)
{
	switch (r) {
	case SR(3, 3, 4, 2, 0):   /* NZCV */
	case SR(3, 3, 4, 4, 0):   /* FPCR */
	case SR(3, 3, 4, 4, 1):   /* FPSR */
	case SR(3, 3, 4, 2, 5):   /* DIT */
	case SR(3, 3, 4, 2, 6):   /* SSBS */
	case SR(3, 3, 13, 0, 2):  /* TPIDR_EL0 */
		return 1;
	case SR(3, 3, 13, 0, 3):  /* TPIDRRO_EL0: read only */
	case SR(3, 3, 0, 0, 7):   /* DCZID_EL0: read only, architecturally EL0 */
	case SR(3, 3, 14, 0, 1):  /* CNTPCT_EL0: libnx reads it */
		return !write;
	}
	return 0;
}

int nx2_classify(uint32_t *insnp, struct nx2_site *s)
{
	uint32_t insn = *insnp;
	s->insn = insn;
	s->rt = 0;
	s->sysreg = 0;
	s->value = 0;

	/* Exception generation: 1101 0100 opc:3 imm16 op2:3 LL:2 */
	if ((insn & 0xff000000u) == 0xd4000000u) {
		uint32_t opc = (insn >> 21) & 7, ll = insn & 0x1f;
		if (opc == 0 && ll == 1)
			return s->kind = NX2_SITE_SVC;
		if ((opc == 0 && (ll == 2 || ll == 3)) ||   /* HVC, SMC */
		    (opc == 1 && ll == 0) ||                  /* BRK */
		    (opc == 2 && ll == 0) ||                  /* HLT */
		    (opc == 5 && ll >= 1 && ll <= 3))         /* DCPS1..3 */
			return s->kind = NX2_SITE_TRAP;
		return 0;
	}
	/* ERET, DRPS and the pointer-authenticated ERETAA/ERETAB */
	if (insn == 0xd69f03e0u || insn == 0xd6bf03e0u || insn == 0xd69f0bffu || insn == 0xd69f0fffu)
		return s->kind = NX2_SITE_TRAP;
	/* WFE/WFI: may trap at EL0 depending on SCTLR_EL1.nTWE/nTWI, which is
	 * not known for the game's process. Both may return at any time by
	 * definition, so YIELD is a correct replacement. */
	if (insn == 0xd503205fu || insn == 0xd503207fu) {
		*insnp = 0xd503203fu;   /* YIELD */
		return s->kind = NX2_SITE_INPLACE;
	}
	/* System instructions: 1101 0101 00 L op0:2 op1:3 CRn CRm op2 Rt */
	if ((insn & 0xffc00000u) == 0xd5000000u) {
		uint32_t l = (insn >> 21) & 1, op0 = (insn >> 19) & 3;
		uint16_t r = (uint16_t)((insn >> 5) & 0x7fff);
		uint32_t op1 = (insn >> 16) & 7;
		s->rt = insn & 0x1f;
		s->sysreg = r;
		if (op0 == 1) {   /* SYS/SYSL: DC/IC/AT/TLBI: only op1=3 forms are EL0 */
			return op1 == 3 ? 0 : (s->kind = NX2_SITE_TRAP);
		}
		if (op0 == 0)     /* MSR (immediate), hints, barriers, CLREX */
			return 0;
		if (!l) {         /* MSR (register) */
			return el0_native(r, 1) ? 0 : (s->kind = NX2_SITE_TRAP);
		}
		/* MRS */
		if (r == SR(3, 3, 14, 0, 2)) {   /* CNTVCT_EL0 -> CNTPCT_EL0 */
			*insnp = (insn & ~(0x7fffu << 5)) | ((uint32_t)SR(3, 3, 14, 0, 1) << 5);
			return s->kind = NX2_SITE_INPLACE;
		}
		if (el0_native(r, 0))
			return 0;
		int known, trap;
		s->value = nx2_sysreg_value(r, &known, &trap);
		return s->kind = trap ? NX2_SITE_TRAP : NX2_SITE_MRS_EMU;
	}
	return 0;
}

/* Every program looks through the code of all its libraries, 50 to 100 MiB, and
 * hardly any of it matters. So sixteen words are looked at together. Four bits
 * for each of them, set where (word & mask) == value for one of the pairs.
 * Without vectors every word may be one: whoever asks looks at it anyway. */
struct pattern { uint32_t mask, value; };
#define ALL_WORDS ~0ULL
static inline uint64_t candidates(const uint32_t *w, const struct pattern *p, int n)
{
#ifdef __ARM_NEON
	uint16x4_t half[4];
	for (int i = 0; i < 4; i++) {
		const uint32x4_t v = vld1q_u32(w + 4 * i);
		uint32x4_t hit = vceqq_u32(vandq_u32(v, vdupq_n_u32(p[0].mask)), vdupq_n_u32(p[0].value));
		for (int k = 1; k < n; k++)
			hit = vorrq_u32(hit, vceqq_u32(vandq_u32(v, vdupq_n_u32(p[k].mask)), vdupq_n_u32(p[k].value)));
		half[i] = vmovn_u32(hit);
	}
	const uint8x16_t bytes = vcombine_u8(vmovn_u16(vcombine_u16(half[0], half[1])), vmovn_u16(vcombine_u16(half[2], half[3])));
	return vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(bytes), 4)), 0);
#else
	(void)w, (void)p, (void)n;
	return ALL_WORDS;
#endif
}
/* The words i of [0, n) that may be meant, in order. A block at the end that is not whole is looked at word by word. */
#define FOR_CANDIDATES(i, w, n, p, count) \
	for (uint64_t block_ = 0; block_ < (n); block_ += 16) \
		for (uint64_t hits_ = (n) - block_ >= 16 ? candidates((w) + block_, p, count) : (1ULL << 4 * ((n) - block_)) - 1, i; \
		     hits_ && (i = block_ + (uint64_t)__builtin_ctzll(hits_) / 4, 1); hits_ &= ~(15ULL << __builtin_ctzll(hits_)))

int nx2_scan(uint8_t *code, uint64_t len, uint64_t base_off,
	     int (*add)(void *ctx, const struct nx2_site *s), void *ctx, struct nx2_rewrite_stats *st)
{
	/* exceptions and system instructions; of the third group only what returns from an exception */
	static const struct pattern of_interest[] = { { 0xfe000000u, 0xd4000000u }, { 0xff800000u, 0xd6800000u } };
	int n = 0;
	FOR_CANDIDATES(k_, (const uint32_t *)(void *)code, len / 4, of_interest, 2) {
		const uint64_t off = 4 * k_;
		uint32_t orig;
		__builtin_memcpy(&orig, code + off, 4);
		/* fast reject: only the 0xd4/0xd5/0xd6 major groups are interesting */
		uint32_t top = orig >> 24;
		if (top < 0xd4 || top > 0xd6)
			continue;
		struct nx2_site s;
		uint32_t insn = orig;
		int k = nx2_classify(&insn, &s);
		if (!k)
			continue;
		s.offset = base_off + off;
		if (st) {
			switch (k) {
			case NX2_SITE_SVC: st->svc++; break;
			case NX2_SITE_MRS_EMU: st->mrs_emu++; break;
			case NX2_SITE_INPLACE: st->inplace++; break;
			case NX2_SITE_TRAP:
				if ((orig & 0xffe0001fu) == 0xd4200000u)
					st->brk++;
				else if ((orig & 0xff000000u) == 0xd4000000u)
					st->hvc_smc++;
				else if ((orig & 0xffc00000u) == 0xd5000000u && ((orig >> 21) & 1))
					st->sysreg_unknown++;
				else
					st->msr_trap++;
				break;
			}
		}
		if (k == NX2_SITE_INPLACE) {
			__builtin_memcpy(code + off, &insn, 4);
		}
		if (add && add(ctx, &s) < 0)
			return -1;
		n++;
	}
	return n;
}

/* A program that finds itself broken often writes to address 0 and then calls
 * abort() (Mozilla's MOZ_CRASH: 53790 places in libxul.so, all of them like
 * this). On Linux the fault ends that program; on the console any fault ends
 * the host program with everything in it. Without the write it is abort()
 * that ends it, by a signal, and only it.
 *
 *	mov x8, xzr
 *	...                   at most six, none branches or changes x8
 *	str x9, [x8]          -> nop
 *	adrp x8 / ldr x8, [x8, #n] / blr x8      or nop / adr / blr, bl, brk
 */
static int calls_next(const uint32_t *w)
{
	uint32_t m = w[1] & 31;
	if ((w[1] & 0xfc000000u) == 0x94000000u || (w[1] & 0xffe0001fu) == 0xd4200000u)
		return 1;
	if ((w[1] & 0x9f000000u) == 0x90000000u)
		return (w[2] & 0xffc003ffu) == (0xf9400000u | m << 5 | m) && w[3] == (0xd63f0000u | m << 5);
	return w[1] == NX2_INSN_NOP && (w[2] & 0x9f000000u) == 0x10000000u && w[3] == (0xd63f0000u | (w[2] & 31) << 5);
}

static int is_zero(const uint32_t *w, uint64_t i, uint32_t rn)
{
	for (uint64_t k = 1; k <= 7 && k <= i; k++) {
		uint32_t p = w[i - k];
		if (p == (0xaa1f03e0u | rn) || p == (0xd2800000u | rn))   /* mov xN, xzr; mov xN, #0 */
			return 1;
		if ((p & 0x7c000000u) == 0x14000000u || (p & 0xfe000000u) == 0xd6000000u ||   /* b, bl, br, blr, ret */
		    (p & 0xfe000000u) == 0x54000000u || (p & 0x7c000000u) == 0x34000000u)      /* b.cond, cbz, tbz */
			return 0;
		int str_imm = (p & 0xbfc00000u) == 0xb9000000u;   /* only reads its registers */
		if (!str_imm && ((p & 31) == rn || ((p >> 10) & 31) == rn || ((p & 0x0a000000u) == 0x08000000u && ((p >> 5) & 31) == rn)))
			return 0;
	}
	return 0;
}

int nx2_quiet_crashes(uint8_t *code, uint64_t len)
{
	static const struct pattern store[] = { { 0xbffffc00u, 0xb9000000u } };   /* str wT or xT, [xN] */
	uint32_t *w = (uint32_t *)(void *)code;
	uint64_t n = len / 4;
	int found = 0;
	FOR_CANDIDATES(i, w, n, store, 1) {
		if (!i || i + 3 >= n || (w[i] & store->mask) != store->value)
			continue;
		uint32_t rn = (w[i] >> 5) & 31;
		if (rn == 31 || !calls_next(w + i) || !is_zero(w, i, rn))
			continue;
		w[i] = NX2_INSN_NOP;
		found++;
	}
	return found;
}

int nx2_unsign(uint8_t *code, uint64_t len)
{
	/* hints with a key, returns with a key */
	static const struct pattern sign[] = { { 0xfffffd1fu, 0xd503211fu }, { 0xfffffbffu, 0xd65f0bffu } };
	uint32_t *w = (uint32_t *)(void *)code;
	int found = 0;
	FOR_CANDIDATES(i, w, len / 4, sign, 2) {
		if (w[i] == 0xd503233fu || w[i] == 0xd503237fu)              /* paciasp, pacibsp */
			w[i] = 0xd503245fu;                                  /* bti c */
		else if ((w[i] & 0xffffff1fu) == 0xd503231fu ||              /* paciaz to autibsp */
			 (w[i] & 0xffffff3fu) == 0xd503211fu)                /* pacia1716 to autib1716 */
			w[i] = NX2_INSN_NOP;
		else if (w[i] == 0xd65f0bffu || w[i] == 0xd65f0fffu)         /* retaa, retab */
			w[i] = 0xd65f03c0u;                                  /* ret */
		else
			continue;
		found++;
	}
	return found;
}
