/* SPDX-License-Identifier: GPL-2.0-or-later
 * Minimal zero-dependency ZIP parser + streaming STORED / RFC 1951 DEFLATE reader
 * for direct .xapk / .apks / .apkm installation without extra /data scratch space.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_ZIP_STREAM_H
#define NX2_ZIP_STREAM_H

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct nx2_zip_entry {
	char name[192];
	uint64_t local_off;
	uint64_t comp_size;
	uint64_t uncomp_size;
	uint16_t method;
};

typedef int (*nx2_zip_sink_fn)(void *ctx, const uint8_t *buf, size_t len);

static inline uint16_t nx2z_u16(const uint8_t *p)
{
	return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t nx2z_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t nx2z_u64(const uint8_t *p)
{
	return (uint64_t)nx2z_u32(p) | ((uint64_t)nx2z_u32(p + 4) << 32);
}

static int nx2z_read_full(int fd, uint64_t off, uint8_t *buf, size_t len)
{
	if (lseek(fd, (off_t)off, SEEK_SET) != (off_t)off)
		return -1;
	size_t got = 0;
	while (got < len) {
		ssize_t n = read(fd, buf + got, len - got);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return -1;
		got += (size_t)n;
	}
	return 0;
}

/* Scans ZIP Central Directory (including ZIP64 EOCD if present).
 * Returns total matching entries stored (up to max_out), or -1 on invalid ZIP. */
static int nx2_zip_scan(int fd, uint64_t file_size, struct nx2_zip_entry *out, int max_out)
{
	if (file_size < 22)
		return -1;
	size_t tail_len = file_size < 65557ULL ? (size_t)file_size : 65557U;
	uint8_t *tail = malloc(tail_len);
	if (!tail)
		return -1;
	uint64_t tail_off = file_size - tail_len;
	if (nx2z_read_full(fd, tail_off, tail, tail_len)) {
		free(tail);
		return -1;
	}
	int eocd = -1;
	for (int i = (int)tail_len - 22; i >= 0; i--) {
		if (nx2z_u32(tail + i) == 0x06054b50U) {
			uint16_t clen = nx2z_u16(tail + i + 20);
			if ((size_t)i + 22U + clen <= tail_len) {
				eocd = i;
				break;
			}
		}
	}
	if (eocd < 0) {
		free(tail);
		return -1;
	}
	uint64_t entries = nx2z_u16(tail + eocd + 10);
	uint64_t cd_size = nx2z_u32(tail + eocd + 12);
	uint64_t cd_off = nx2z_u32(tail + eocd + 16);

	/* Check for ZIP64 EOCD locator right before standard EOCD */
	if (eocd >= 20 && nx2z_u32(tail + eocd - 20) == 0x07064b50U) {
		uint64_t z64_off = nx2z_u64(tail + eocd - 12);
		uint8_t z64[56];
		if (z64_off + 56 <= file_size && !nx2z_read_full(fd, z64_off, z64, sizeof(z64)) &&
		    nx2z_u32(z64) == 0x06064b50U) {
			entries = nx2z_u64(z64 + 32);
			cd_size = nx2z_u64(z64 + 40);
			cd_off = nx2z_u64(z64 + 48);
		}
	}
	free(tail);

	if (!cd_size || cd_size > (32ULL << 20) || cd_off + cd_size > file_size)
		return -1;
	uint8_t *cd = malloc((size_t)cd_size);
	if (!cd)
		return -1;
	if (nx2z_read_full(fd, cd_off, cd, (size_t)cd_size)) {
		free(cd);
		return -1;
	}

	int count = 0;
	size_t pos = 0;
	for (uint64_t idx = 0; idx < entries && pos + 46 <= cd_size; idx++) {
		if (nx2z_u32(cd + pos) != 0x02014b50U) {
			free(cd);
			return -1;
		}
		uint16_t method = nx2z_u16(cd + pos + 10);
		uint64_t csz = nx2z_u32(cd + pos + 20);
		uint64_t usz = nx2z_u32(cd + pos + 24);
		uint16_t nlen = nx2z_u16(cd + pos + 28);
		uint16_t elen = nx2z_u16(cd + pos + 30);
		uint16_t klen = nx2z_u16(cd + pos + 32);
		uint64_t loff = nx2z_u32(cd + pos + 42);
		if (pos + 46 + nlen + elen + klen > cd_size) {
			free(cd);
			return -1;
		}
		/* Parse ZIP64 extra field (0x0001) if any field is 0xFFFFFFFF */
		const uint8_t *ex = cd + pos + 46 + nlen;
		for (size_t ep = 0; ep + 4 <= elen;) {
			uint16_t tag = nx2z_u16(ex + ep);
			uint16_t sz = nx2z_u16(ex + ep + 2);
			ep += 4;
			if (ep + sz > elen)
				break;
			if (tag == 0x0001) {
				size_t p2 = ep;
				if (usz == 0xFFFFFFFFU && p2 + 8 <= ep + sz) { usz = nx2z_u64(ex + p2); p2 += 8; }
				if (csz == 0xFFFFFFFFU && p2 + 8 <= ep + sz) { csz = nx2z_u64(ex + p2); p2 += 8; }
				if (loff == 0xFFFFFFFFU && p2 + 8 <= ep + sz) { loff = nx2z_u64(ex + p2); p2 += 8; }
			}
			ep += sz;
		}
		if (count < max_out && nlen > 0 && nlen < sizeof(out[0].name)) {
			struct nx2_zip_entry *e = &out[count++];
			memcpy(e->name, cd + pos + 46, nlen);
			e->name[nlen] = 0;
			e->local_off = loff;
			e->comp_size = csz;
			e->uncomp_size = usz;
			e->method = method;
		}
		pos += 46U + nlen + elen + klen;
	}
	free(cd);
	return count;
}

/* ---- Minimal RFC 1951 streaming DEFLATE decompressor ---- */
struct nx2z_huff {
	int16_t count[16];
	int16_t sym[288];
};

static int nx2z_build_huff(struct nx2z_huff *h, const uint8_t *lens, int n)
{
	int offs[16];
	memset(h->count, 0, sizeof(h->count));
	for (int i = 0; i < n; i++) {
		if (lens[i] > 15)
			return -1;
		h->count[lens[i]]++;
	}
	if (h->count[0] == n)
		return 0;
	int left = 1;
	for (int len = 1; len <= 15; len++) {
		left <<= 1;
		left -= h->count[len];
		if (left < 0)
			return -1;
	}
	offs[1] = 0;
	for (int len = 1; len < 15; len++)
		offs[len + 1] = offs[len] + h->count[len];
	for (int i = 0; i < n; i++)
		if (lens[i])
			h->sym[offs[lens[i]]++] = (int16_t)i;
	return 0;
}

struct nx2z_inf {
	int fd;
	uint64_t in_left;
	uint8_t in_buf[32768];
	size_t in_pos, in_len;
	uint32_t bitbuf;
	int bitcnt;
	uint8_t win[32768];
	size_t wpos;
	uint8_t out_buf[32768];
	size_t out_len;
	uint64_t written;
	nx2_zip_sink_fn sink;
	void *sink_ctx;
	int err;
};

static int nx2z_refill(struct nx2z_inf *s)
{
	if (!s->in_left)
		return -1;
	size_t want = s->in_left < sizeof(s->in_buf) ? (size_t)s->in_left : sizeof(s->in_buf);
	for (;;) {
		ssize_t n = read(s->fd, s->in_buf, want);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return -1;
		s->in_pos = 0;
		s->in_len = (size_t)n;
		s->in_left -= (uint64_t)n;
		return 0;
	}
}

static inline int nx2z_bits(struct nx2z_inf *s, int need)
{
	while (s->bitcnt < need) {
		if (s->in_pos >= s->in_len && nx2z_refill(s)) {
			s->err = -1;
			return -1;
		}
		s->bitbuf |= (uint32_t)s->in_buf[s->in_pos++] << s->bitcnt;
		s->bitcnt += 8;
	}
	int v = (int)(s->bitbuf & ((1U << need) - 1U));
	s->bitbuf >>= need;
	s->bitcnt -= need;
	return v;
}

static int nx2z_decode(struct nx2z_inf *s, const struct nx2z_huff *h)
{
	int code = 0, first = 0, index = 0;
	for (int len = 1; len <= 15; len++) {
		int b = nx2z_bits(s, 1);
		if (b < 0)
			return -1;
		code |= b;
		int cnt = h->count[len];
		if (code - cnt < first)
			return h->sym[index + (code - first)];
		index += cnt;
		first = (first + cnt) << 1;
		code <<= 1;
	}
	s->err = -1;
	return -1;
}

static int nx2z_flush(struct nx2z_inf *s)
{
	if (!s->out_len)
		return 0;
	if (s->sink(s->sink_ctx, s->out_buf, s->out_len)) {
		s->err = -1;
		return -1;
	}
	s->written += s->out_len;
	s->out_len = 0;
	return 0;
}

static inline int nx2z_emit(struct nx2z_inf *s, uint8_t b)
{
	s->win[s->wpos] = b;
	s->wpos = (s->wpos + 1) & 32767U;
	s->out_buf[s->out_len++] = b;
	if (s->out_len == sizeof(s->out_buf))
		return nx2z_flush(s);
	return 0;
}

static int nx2z_codes(struct nx2z_inf *s, const struct nx2z_huff *lt, const struct nx2z_huff *dt)
{
	static const uint16_t lbase[29] = {
		3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258
	};
	static const uint8_t lext[29] = {
		0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
	};
	static const uint16_t dbase[30] = {
		1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
		1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
	};
	static const uint8_t dext[30] = {
		0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
	};
	for (;;) {
		int sym = nx2z_decode(s, lt);
		if (sym < 0)
			return -1;
		if (sym < 256) {
			if (nx2z_emit(s, (uint8_t)sym))
				return -1;
		} else if (sym == 256) {
			return 0;
		} else {
			sym -= 257;
			if (sym >= 29)
				return -1;
			int ex = lext[sym] ? nx2z_bits(s, lext[sym]) : 0;
			if (ex < 0)
				return -1;
			int len = lbase[sym] + ex;
			int dsym = nx2z_decode(s, dt);
			if (dsym < 0 || dsym >= 30)
				return -1;
			int dex = dext[dsym] ? nx2z_bits(s, dext[dsym]) : 0;
			if (dex < 0)
				return -1;
			unsigned dist = (unsigned)(dbase[dsym] + dex);
			if (dist == 0 || dist > 32768U)
				return -1;
			while (len-- > 0) {
				uint8_t b = s->win[(s->wpos - dist) & 32767U];
				if (nx2z_emit(s, b))
					return -1;
			}
		}
	}
}

static int nx2z_inflate(int fd, uint64_t comp_size, uint64_t expect_size, nx2_zip_sink_fn sink, void *ctx)
{
	struct nx2z_inf *s = calloc(1, sizeof(*s));
	if (!s)
		return -1;
	s->fd = fd;
	s->in_left = comp_size;
	s->sink = sink;
	s->sink_ctx = ctx;

	int last = 0, rc = 0;
	while (!last && !rc) {
		last = nx2z_bits(s, 1);
		int type = nx2z_bits(s, 2);
		if (last < 0 || type < 0) { rc = -1; break; }
		if (type == 0) {
			s->bitbuf = 0;
			s->bitcnt = 0;
			int lo = nx2z_bits(s, 8), hi = nx2z_bits(s, 8);
			int nlo = nx2z_bits(s, 8), nhi = nx2z_bits(s, 8);
			if (lo < 0 || hi < 0 || nlo < 0 || nhi < 0) { rc = -1; break; }
			uint16_t len = (uint16_t)(lo | (hi << 8));
			uint16_t nlen = (uint16_t)(nlo | (nhi << 8));
			if ((uint16_t)(len ^ nlen) != 0xFFFFU) { rc = -1; break; }
			for (uint16_t i = 0; i < len; i++) {
				int b = nx2z_bits(s, 8);
				if (b < 0 || nx2z_emit(s, (uint8_t)b)) { rc = -1; break; }
			}
		} else if (type == 1) {
			uint8_t ll[288], dl[30];
			for (int i = 0; i < 144; i++) ll[i] = 8;
			for (int i = 144; i < 256; i++) ll[i] = 9;
			for (int i = 256; i < 280; i++) ll[i] = 7;
			for (int i = 280; i < 288; i++) ll[i] = 8;
			memset(dl, 5, sizeof(dl));
			struct nx2z_huff lt, dt;
			if (nx2z_build_huff(&lt, ll, 288) || nx2z_build_huff(&dt, dl, 30) ||
			    nx2z_codes(s, &lt, &dt))
				rc = -1;
		} else if (type == 2) {
			static const uint8_t order[19] = {
				16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
			};
			int nlen = nx2z_bits(s, 5) + 257;
			int ndist = nx2z_bits(s, 5) + 1;
			int ncode = nx2z_bits(s, 4) + 4;
			if (nlen > 286 || ndist > 30 || ncode > 19 || s->err) { rc = -1; break; }
			uint8_t clens[19] = { 0 };
			for (int i = 0; i < ncode; i++) {
				int v = nx2z_bits(s, 3);
				if (v < 0) { rc = -1; break; }
				clens[order[i]] = (uint8_t)v;
			}
			struct nx2z_huff ct, lt, dt;
			if (rc || nx2z_build_huff(&ct, clens, 19)) { rc = -1; break; }
			uint8_t lens[320];
			int idx = 0, total = nlen + ndist;
			while (idx < total) {
				int sym = nx2z_decode(s, &ct);
				if (sym < 0) { rc = -1; break; }
				if (sym < 16) {
					lens[idx++] = (uint8_t)sym;
				} else {
					uint8_t val = 0;
					int rep = 0;
					if (sym == 16) {
						if (!idx) { rc = -1; break; }
						val = lens[idx - 1];
						rep = 3 + nx2z_bits(s, 2);
					} else if (sym == 17) {
						rep = 3 + nx2z_bits(s, 3);
					} else {
						rep = 11 + nx2z_bits(s, 7);
					}
					if (s->err || idx + rep > total) { rc = -1; break; }
					while (rep-- > 0)
						lens[idx++] = val;
				}
			}
			if (!rc && (nx2z_build_huff(&lt, lens, nlen) ||
				    nx2z_build_huff(&dt, lens + nlen, ndist) ||
				    nx2z_codes(s, &lt, &dt)))
				rc = -1;
		} else {
			rc = -1;
		}
	}
	if (!rc)
		rc = nx2z_flush(s);
	if (!rc && s->written != expect_size)
		rc = -1;
	free(s);
	return rc;
}

/* Streams a ZIP entry (STORED or DEFLATE) to sink. Returns 0 on exact success. */
static int nx2_zip_stream(int fd, const struct nx2_zip_entry *e, nx2_zip_sink_fn sink, void *ctx)
{
	uint8_t lh[30];
	if (nx2z_read_full(fd, e->local_off, lh, sizeof(lh)) || nx2z_u32(lh) != 0x04034b50U)
		return -1;
	uint64_t data_off = e->local_off + 30U + nx2z_u16(lh + 26) + nx2z_u16(lh + 28);
	if (lseek(fd, (off_t)data_off, SEEK_SET) != (off_t)data_off)
		return -1;
	if (e->method == 0) {
		if (e->comp_size != e->uncomp_size)
			return -1;
		uint8_t *buf = malloc(262144);
		if (!buf)
			return -1;
		uint64_t left = e->uncomp_size;
		int rc = 0;
		while (left && !rc) {
			size_t want = left < 262144U ? (size_t)left : 262144U;
			ssize_t n = read(fd, buf, want);
			if (n < 0 && errno == EINTR)
				continue;
			if (n <= 0) { rc = -1; break; }
			if (sink(ctx, buf, (size_t)n)) { rc = -1; break; }
			left -= (uint64_t)n;
		}
		free(buf);
		return rc;
	}
	if (e->method == 8)
		return nx2z_inflate(fd, e->comp_size, e->uncomp_size, sink, ctx);
	return -1;
}

#endif
