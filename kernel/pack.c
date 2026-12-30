/* SPDX-License-Identifier: GPL-2.0-or-later
 * The start pack (pack.h).
 *
 * The file: struct head, for each piece a struct entry, then the packed
 * pieces one after the other. All numbers are little endian.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __ARM_FEATURE_CRC32
#include <arm_acle.h>
#endif

#include "nx2host.h"
#include "pack.h"

struct head {
	char magic[8];
	uint32_t pieces, piece;      /* how many, and how large each of them is on the disk */
	uint32_t largest, table;     /* bytes of the largest packed one; the check of all entries */
	unsigned char super[NX2_PACK_SUPER];
};
/* packed == NX2_PACK_PIECE: it could not be made smaller and is as it was */
struct entry { uint32_t number, packed, check; };

#define READ (1U << 20)      /* 12 ms, so long somebody else may have to wait */
#define MOST (1U << 16)      /* pieces: 16 GiB */
struct nx2_pack {
	int fd;
	struct head head;
	struct entry *entries;
	unsigned next;               /* the piece after the one that is there */
	unsigned char *buffer, *fresh;   /* fresh: where the card's bytes go, what was left lies before it */
	unsigned char *at;
	size_t have;
	uint64_t reads, bytes, ns;
	const unsigned char *memory; /* nx2_pack_hold: the pieces, */
	size_t *place;               /* and where each begins there */
};

uint32_t nx2_crc32(uint32_t before, const unsigned char *d, size_t n)
{
	uint32_t c = ~before;
#ifdef __ARM_FEATURE_CRC32
	for (uint64_t w; n >= 8; n -= 8, d += 8) {
		memcpy(&w, d, 8);
		c = __crc32d(c, w);
	}
	while (n--)
		c = __crc32b(c, *d++);
#else
	while (n--) {
		c ^= *d++;
		for (int k = 0; k < 8; k++)
			c = c >> 1 ^ (0xedb88320U & -(c & 1));
	}
#endif
	return ~c;
}

static uint32_t check(const unsigned char *d, size_t n) { return nx2_crc32(0, d, n); }

long nx2_lz4(const unsigned char *in, size_t size, unsigned char *out, size_t room)
{
	const unsigned char *const end = in + size;
	unsigned char *o = out, *const stop = out + room;
	while (in < end) {
		const unsigned token = *in++;
		size_t n = token >> 4;
		for (unsigned c = 255; n >= 15 && c == 255; n += c) {
			if (in == end)
				return -1;
			c = *in++;
		}
		if (n > (size_t)(end - in) || n > (size_t)(stop - o))
			return -1;
		if (n <= 16 && end - in >= 16 && stop - o >= 16)   /* most of them */
			memcpy(o, in, 16);
		else
			memcpy(o, in, n);
		o += n;
		in += n;
		if (in == end)          /* the last ones are only copied */
			return o - out;
		if (end - in < 2)
			return -1;
		const size_t back = in[0] | (size_t)in[1] << 8;
		in += 2;
		n = token & 15;
		for (unsigned c = 255; n >= 15 && c == 255; n += c) {
			if (in == end)
				return -1;
			c = *in++;
		}
		n += 4;
		if (!back || back > (size_t)(o - out) || n > (size_t)(stop - o))
			return -1;
		const unsigned char *from = o - back;
		unsigned char *const to = o + n;
		if (back >= 16 && (size_t)(stop - to) >= 16) {
			do {
				memcpy(o, from, 16);
				o += 16;
				from += 16;
			} while (o < to);
		} else if (back == 1) {
			memset(o, *from, n);
		} else {                /* it may go on with what it has just written */
			while (o < to)
				*o++ = *from++;
		}
		o = to;
	}
	return -1;
}

static int read_all(struct nx2_pack *p, void *to, size_t n)
{
	for (size_t done = 0; done < n;) {
		const ssize_t r = read(p->fd, (char *)to + done, n - done);
		if (r <= 0) {
			if (r < 0 && errno == EINTR)
				continue;
			return -1;
		}
		done += (size_t)r;
	}
	return 0;
}

struct nx2_pack *nx2_pack_open(const char *path, const unsigned char *super, const char **why)
{
	*why = NULL;
	const int fd = open(path, O_RDONLY);
	if (fd < 0)
		return NULL;
	struct nx2_pack *p = calloc(1, sizeof(*p));
	if (!p) {
		*why = "no memory";
		close(fd);
		return NULL;
	}
	p->fd = fd;
	struct stat sb;
	const struct head *h = &p->head;
	if (read_all(p, &p->head, sizeof(p->head)) || memcmp(h->magic, "NX2PACK1", 8) || h->piece != NX2_PACK_PIECE ||
	    !h->pieces || h->pieces > MOST || !h->largest || h->largest > NX2_PACK_PIECE)
		*why = "it is not a start pack";
	else if (memcmp(h->super, super, NX2_PACK_SUPER))
		*why = "it belongs to another system";
	else if (!(p->entries = malloc(h->pieces * sizeof(*p->entries))))
		*why = "no memory";
	else if (read_all(p, p->entries, h->pieces * sizeof(*p->entries)) ||
		 check((unsigned char *)p->entries, h->pieces * sizeof(*p->entries)) != h->table)
		*why = "its table is damaged";
	uint64_t size = sizeof(*h) + (uint64_t)h->pieces * sizeof(*p->entries);
	for (unsigned i = 0; !*why && i < h->pieces; i++) {
		if (!p->entries[i].packed || p->entries[i].packed > h->largest)
			*why = "its table is damaged";
		size += p->entries[i].packed;
	}
	if (!*why && (fstat(fd, &sb) || (uint64_t)sb.st_size != size))
		*why = "it is not complete";
	/* what is left of a read is moved in front of the next one, which starts at a whole page */
	const size_t front = (h->largest + 4095UL) & ~4095UL;
	if (!*why && !(p->buffer = aligned_alloc(4096, front + READ)))
		*why = "no memory";
	if (*why) {
		nx2_pack_close(p);
		return NULL;
	}
	p->at = p->fresh = p->buffer + front;
	return p;
}

unsigned nx2_pack_pieces(const struct nx2_pack *p) { return p->head.pieces; }
uint32_t nx2_pack_number(const struct nx2_pack *p, unsigned i) { return p->entries[i].number; }

int nx2_pack_next(struct nx2_pack *p, uint32_t *number)
{
	if (p->next == p->head.pieces)
		return 0;
	if (p->next) {
		p->at += p->entries[p->next - 1].packed;
		p->have -= p->entries[p->next - 1].packed;
	}
	const struct entry *e = &p->entries[p->next];
	if (p->have < e->packed) {
		memmove(p->fresh - p->have, p->at, p->have);
		p->at = p->fresh - p->have;
		const uint64_t t0 = nx2h_monotonic_ns();
		ssize_t r;
		size_t got = 0;
		while (got < READ && ((r = read(p->fd, p->fresh + got, READ - got)) > 0 || (r < 0 && errno == EINTR)))
			got += r > 0 ? (size_t)r : 0;
		p->ns += nx2h_monotonic_ns() - t0;
		p->reads++;
		p->bytes += got;
		p->have += got;
		if (p->have < e->packed)
			return -1;
	}
	*number = e->number;
	p->next++;
	return 1;
}

static int unpack(const struct entry *e, const unsigned char *from, unsigned char *to)
{
	if (e->packed == NX2_PACK_PIECE) {
		memcpy(to, from, NX2_PACK_PIECE);
		return 0;
	}
	return nx2_lz4(from, e->packed, to, NX2_PACK_PIECE) == NX2_PACK_PIECE ? 0 : -1;
}

int nx2_pack_unpack(const struct nx2_pack *p, unsigned char *to)
{
	const struct entry *e = &p->entries[p->next - 1];
	return check(p->at, e->packed) != e->check ? -1 : unpack(e, p->at, to);
}

unsigned nx2_pack_hold(struct nx2_pack *p, unsigned char *memory, size_t room, const _Atomic int *stop)
{
	unsigned n = 0;
	size_t size = 0;
	if (p->next || p->place || !(p->place = malloc(p->head.pieces * sizeof(*p->place))))
		return 0;
	for (; n < p->head.pieces && p->entries[n].packed <= room - size; size += p->entries[n++].packed)
		p->place[n] = size;
	for (size_t done = 0; done < size;) {
		if (*stop)
			return 0;
		const uint64_t t0 = nx2h_monotonic_ns();
		const ssize_t r = read(p->fd, memory + done, size - done < READ ? size - done : READ);
		p->ns += nx2h_monotonic_ns() - t0;
		if (r <= 0) {
			if (r < 0 && errno == EINTR)
				continue;
			return 0;
		}
		p->reads++;
		p->bytes += (uint64_t)r;
		done += (size_t)r;
	}
	for (unsigned i = 0; i < n; i++)
		if (check(memory + p->place[i], p->entries[i].packed) != p->entries[i].check)
			return 0;
	p->memory = memory;
	return n;
}

int nx2_pack_piece(const struct nx2_pack *p, unsigned i, unsigned char *to)
{
	return unpack(&p->entries[i], p->memory + p->place[i], to);
}

void nx2_pack_costs(const struct nx2_pack *p, uint64_t *reads, uint64_t *bytes, uint64_t *ns)
{
	*reads = p->reads;
	*bytes = p->bytes;
	*ns = p->ns;
}

void nx2_pack_close(struct nx2_pack *p)
{
	if (!p)
		return;
	close(p->fd);
	free(p->buffer);
	free(p->place);
	free(p->entries);
	free(p);
}
