/* SPDX-License-Identifier: GPL-2.0-or-later
 * The start pack: what the start reads from the system disk, in the order in
 * which it reads it, packed into one file beside the disk (disk/start.pak,
 * made by tools/disk/startpack.py). One reader from the first byte to
 * the last: the card gives such a file 85 MB/s, and half as many of them are
 * needed as with the pieces from where they lie.
 * A second one, disk/apps.pak, has what every program reads when it starts. It
 * stays in memory.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2PACK_H
#define NX2PACK_H
#include <stddef.h>
#include <stdint.h>

enum { NX2_PACK_PIECE = 256 << 10 /* of the disk */, NX2_PACK_SUPER = 1024 };
struct nx2_pack;

/* super: the ext4 superblock of the disk it has to belong to. That has a name
 * which follows from everything on it. NULL: no pack, *why says what is wrong
 * with the file or is NULL if there is none. */
struct nx2_pack *nx2_pack_open(const char *path, const unsigned char *super, const char **why);
unsigned nx2_pack_pieces(const struct nx2_pack *p);
uint32_t nx2_pack_number(const struct nx2_pack *p, unsigned i);   /* the place on the disk of piece i */
/* Reads the next piece as it is in the file. 1: *number is its place on the
 * disk, 0: that was the last one, -1: the card failed. */
int nx2_pack_next(struct nx2_pack *p, uint32_t *number);
/* Unpacks what nx2_pack_next read: NX2_PACK_PIECE bytes. -1: it is damaged. */
int nx2_pack_unpack(const struct nx2_pack *p, unsigned char *to);
/* Instead of the two above: all of it as it is in the file into memory, or as many of the first pieces as have room
 * there. How many, 0: the card failed, a piece is damaged, or *stop was set. */
unsigned nx2_pack_hold(struct nx2_pack *p, unsigned char *memory, size_t room, const _Atomic int *stop);
/* Unpacks piece i of those: NX2_PACK_PIECE bytes. In any order, by any thread. */
int nx2_pack_piece(const struct nx2_pack *p, unsigned i, unsigned char *to);
/* For whoever counts: reads and bytes of the card, and the time it took. */
void nx2_pack_costs(const struct nx2_pack *p, uint64_t *reads, uint64_t *bytes, uint64_t *ns);
void nx2_pack_close(struct nx2_pack *p);

/* One LZ4 block. Lengths and distances are checked, whatever the input is.
 * The number of bytes, or -1. */
long nx2_lz4(const unsigned char *in, size_t size, unsigned char *out, size_t room);
/* CRC-32 as zlib has it, before: of what comes in front, 0 */
uint32_t nx2_crc32(uint32_t before, const unsigned char *d, size_t n);
#endif
