/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NX2_VA_H
#define NX2_VA_H
#include <stdint.h>
enum { NX2_VA_DATA = 0, NX2_VA_IMAGE = 1 };
/* Reservations from this size on lie in the parts of the image window that
 * the host has for them (nx2h_info()->huge_lo), if there is room. No library
 * is that large. In the window itself they leave NX2_VA_FOR_CODE to the code. */
#define NX2_VA_HUGE (1ULL << 30)
#define NX2_VA_MOST_ALIGNED (16ULL << 30)
#define NX2_VA_MOST_AT_ONCE (32ULL << 30)
#define NX2_VA_FOR_CODE (12ULL << 30)
void nx2_va_init(uint64_t data_lo, uint64_t data_hi, uint64_t image_lo, uint64_t image_hi);
uint64_t nx2_va_largest(void);         /* the longest piece that a huge reservation can get */
/* Returns an address a with (a + below) aligned to align, or 0. */
uint64_t nx2_va_alloc(int win, uint64_t len, uint64_t align, uint64_t below);
uint64_t nx2_va_near(int win, uint64_t addr, uint64_t len);   /* the free place nearest to addr, or 0 */
int nx2_va_claim(int win, uint64_t addr, uint64_t len);   /* 0 if it was free */
void nx2_va_free(int win, uint64_t addr, uint64_t len);
int nx2_va_window_of(uint64_t addr);                       /* -1: neither */
void nx2_va_stats(int win, uint64_t *used, int *fragments);
void nx2_va_say(void);                 /* how full they are, into the log */
#endif
