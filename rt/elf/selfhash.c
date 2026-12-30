/* SPDX-License-Identifier: GPL-2.0-or-later
 * The self-check of BoringSSL's FIPS module after the loader's changes
 * (selfhash.h has the why).
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * What the library hashes (crypto/fipsmodule/bcm.cc, BORINGSSL_integrity_test,
 * shared library): HMAC-SHA256 with a key of 64 zero bytes over
 *   le64(size of the text) text le64(size of the constants) constants
 */
#include <arm_neon.h>
#include <stdlib.h>
#include <string.h>
#include "../rt.h"
#include "selfhash.h"
#include "nx2diag.h"

/* ---- SHA-256 (FIPS 180-4) ---- */
struct sha { uint32_t h[8]; uint64_t n; uint8_t buf[64]; };

static void sha_block(uint32_t *h, const uint8_t *p)
{
	static const uint32_t k[64] = {
		0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
		0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
		0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
		0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
		0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
		0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
		0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
		0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
	};
	/* The processor's own instructions for it: a megabyte and more in every program that uses libcrypto */
	uint32x4_t m[4], a = vld1q_u32(h), e = vld1q_u32(h + 4);
	const uint32x4_t a0 = a, e0 = e;
	for (int i = 0; i < 4; i++)
		m[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 16 * i)));
	for (int i = 0; i < 16; i++) {
		if (i >= 4)
			m[i & 3] = vsha256su1q_u32(vsha256su0q_u32(m[i & 3], m[(i + 1) & 3]), m[(i + 2) & 3], m[(i + 3) & 3]);
		const uint32x4_t wk = vaddq_u32(m[i & 3], vld1q_u32(k + 4 * i)), before = a;
		a = vsha256hq_u32(a, e, wk);
		e = vsha256h2q_u32(e, before, wk);
	}
	vst1q_u32(h, vaddq_u32(a, a0));
	vst1q_u32(h + 4, vaddq_u32(e, e0));
}

static void sha_start(struct sha *s)
{
	static const uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
	memcpy(s->h, h, sizeof(h));
	s->n = 0;
}

static void sha_add(struct sha *s, const void *data, uint64_t len)
{
	const uint8_t *p = data;
	uint64_t have = s->n % 64;
	s->n += len;
	if (have) {
		uint64_t k = 64 - have < len ? 64 - have : len;
		memcpy(s->buf + have, p, k);
		p += k;
		len -= k;
		if (have + k < 64)
			return;
		sha_block(s->h, s->buf);
	}
	for (; len >= 64; p += 64, len -= 64)
		sha_block(s->h, p);
	memcpy(s->buf, p, len);
}

static void sha_end(struct sha *s, uint8_t out[32])
{
	uint64_t bits = s->n * 8, pad = (s->n % 64 < 56 ? 56 : 120) - s->n % 64;
	uint8_t tail[72] = { 0x80 };
	for (int i = 0; i < 8; i++)
		tail[pad + (uint64_t)i] = (uint8_t)(bits >> (56 - 8 * i));
	sha_add(s, tail, pad + 8);
	for (int i = 0; i < 32; i++)
		out[i] = (uint8_t)(s->h[i / 4] >> (24 - 8 * (i % 4)));
}

/* ---- the HMAC of the module ---- */
static void add_part(struct sha *s, const uint8_t *p, uint64_t len)
{
	uint8_t le[8];
	for (int i = 0; i < 8; i++)
		le[i] = (uint8_t)(len >> (8 * i));
	sha_add(s, le, sizeof(le));
	sha_add(s, p, len);
}

static void hmac_text(struct sha *s, const uint8_t *image, uint64_t text, uint64_t end)
{
	uint8_t ipad[64];
	memset(ipad, 0x36, sizeof(ipad));   /* the key is zero */
	sha_start(s);
	sha_add(s, ipad, sizeof(ipad));
	add_part(s, image + text, end - text);
}

static void hmac_rest(const struct sha *text, const uint8_t *image, uint64_t ro, uint64_t end, uint8_t out[32])
{
	struct sha s = *text;
	uint8_t opad[64];
	add_part(&s, image + ro, end - ro);
	sha_end(&s, out);
	memset(opad, 0x5c, sizeof(opad));
	sha_start(&s);
	sha_add(&s, opad, sizeof(opad));
	sha_add(&s, out, 32);
	sha_end(&s, out);
}

/* ---- the borders ---- */
#define LONGEST 4096       /* bytes of the function before the comparison */
#define TARGETS 64

/* the address that word i computes with adr, or with the add behind an adrp;
 * -1: none. rd: into which register */
static int64_t computed(const uint8_t *image, uint64_t lo, uint64_t at, int *rd)
{
	uint32_t w, a;
	memcpy(&w, image + at, 4);
	*rd = (int)(w & 31);
	if ((w & 0x9f000000u) == 0x10000000u)   /* adr */
		return (int64_t)at + ((int64_t)((uint64_t)((w >> 5 & 0x7ffff) << 2 | (w >> 29 & 3)) << 43) >> 43);
	if ((w & 0xffc00000u) != 0x91000000u)   /* add xd, xn, #imm */
		return -1;
	for (int k = 1; k <= 8 && at >= lo + 4 * (uint64_t)k; k++) {
		memcpy(&a, image + at - 4 * k, 4);
		if ((a & 0x9f000000u) == 0x90000000u && (a & 31) == (w >> 5 & 31)) {   /* its adrp */
			int64_t pages = (int64_t)((uint64_t)((a >> 5 & 0x7ffff) << 2 | (a >> 29 & 3)) << 43) >> 43;
			return (int64_t)((at - 4 * (uint64_t)k) & ~0xfffULL) + pages * 4096 + (w >> 10 & 0xfff);
		}
	}
	return -1;
}

static int note(uint64_t *v, int n, uint64_t a)   /* sorted, each once */
{
	int i = 0;
	while (i < n && v[i] < a)
		i++;
	if ((i < n && v[i] == a) || n == TARGETS)
		return n;
	memmove(v + i + 1, v + i, (size_t)(n - i) * sizeof(*v));
	v[i] = a;
	return n + 1;
}

static int inside(const struct nx2_elf *e, uint64_t a, int prot)
{
	for (int i = 0; i < e->nseg; i++)
		if (e->seg[i].prot == prot && a >= e->seg[i].start - e->lo && a <= e->seg[i].start - e->lo + e->seg[i].bytes)
			return 1;
	return 0;
}

/* word k refers to the name of the check: try what its function refers to */
static int try_function(const uint8_t *image, const struct nx2_elf *e, uint64_t lo, uint64_t hi, uint64_t k, struct nx2_selfhash *h)
{
	uint64_t t[TARGETS], r[TARGETS], from = k, to = hi - k > 32 ? k + 32 : hi;
	int nt = 0, nr = 0, rd;
	h->at = 0;
	for (uint32_t w = 0; from > lo && k - from < LONGEST && (w & 0xfe407fffu) != 0xa8007bfdu;) {   /* stp x29, x30, [sp...]: its begin */
		from -= 4;
		memcpy(&w, image + from, 4);
	}
	for (uint64_t at = from; at < to; at += 4) {
		int64_t a = computed(image, lo, at, &rd);
		if (a < 0)
			continue;
		if (inside(e, (uint64_t)a, 5))
			nt = note(t, nt, (uint64_t)a);
		else if (inside(e, (uint64_t)a, 1))
			nr = note(r, nr, (uint64_t)a);
		if (!rd && at + 48 >= k && at <= k + 32 && inside(e, (uint64_t)a + 32, 1))
			h->at = (uint64_t)a;   /* the first argument: what is expected */
	}
	if (!h->at)
		return 0;
	/* the outermost ones of the code; a neighbour's may lie farther out */
	for (int a = 0; a < 3 && a < nt; a++)
		for (int b = nt - 1; b > a && b >= nt - 3; b--) {
			struct sha text;
			hmac_text(&text, image, t[a], t[b]);
			for (int c = 0; c < nr; c++)
				for (int d = nr - 1; d > c; d--) {
					uint8_t mac[32];
					hmac_rest(&text, image, r[c], r[d], mac);
					if (memcmp(mac, image + h->at, sizeof(mac)))
						continue;
					h->text = t[a];
					h->text_end = t[b];
					h->ro = r[c];
					h->ro_end = r[d];
					return 1;
				}
		}
	return 0;
}

int nx2_selfhash_find(const uint8_t *image, const struct nx2_elf *e, const char *path, struct nx2_selfhash *h)
{
	static const char name[] = "FIPS integrity test";
	*h = (struct nx2_selfhash){ 0 };
	for (int i = 0; i < e->nseg; i++) {
		if (e->seg[i].prot != 1)
			continue;
		const uint8_t *seg = image + (e->seg[i].start - e->lo), *hit = memmem(seg, e->seg[i].bytes, name, sizeof(name));
		if (!hit)
			continue;
		for (int k = 0; k < e->nseg; k++) {
			if (!(e->seg[k].prot & 4))
				continue;
			uint64_t lo = e->seg[k].start - e->lo, hi = lo + (e->seg[k].bytes & ~3ULL);
			int rd;
			for (uint64_t at = lo; at < hi; at += 4)
				if (computed(image, lo, at, &rd) == hit - image && try_function(image, e, lo, hi, at, h)) {
					NX2_LOGI(ELF, 6023, "%s: checks its own code, %llu KiB from %#llx and constants from %#llx",
						 path, (unsigned long long)((h->text_end - h->text) >> 10), (unsigned long long)h->text,
						 (unsigned long long)h->ro);
					return 1;
				}
		}
		NX2_LOGW(ELF, 6024, "%s: checks its own code, but how was not found out: it will end the program", path);
	}
	*h = (struct nx2_selfhash){ 0 };
	return 0;
}

void nx2_selfhash_renew(uint8_t *image, struct nx2_selfhash *h, int constant)
{
	if (!h->constant) {
		struct sha text;
		hmac_text(&text, image, h->text, h->text_end);
		hmac_rest(&text, image, h->ro, h->ro_end, h->renewed);
		h->constant = constant;
	}
	memcpy(image + h->at, h->renewed, sizeof(h->renewed));
}
