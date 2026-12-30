/* SPDX-License-Identifier: GPL-2.0-or-later
 * Flight recorder: the last 65536 events of all threads, in RAM. A crash
 * report prints the newest of them. When the console kills the game there is
 * no crash report, so nx2flight_card() writes them to the card all the time.
 * Project maintainer: EreCore (Dean Schroeder) */
#ifndef NX2_FLIGHT_H
#define NX2_FLIGHT_H
#include <stdint.h>

enum {
	NX2F_SYS = 1,      /* tid, system call: enters */
	NX2F_RET,          /* tid, result */
	NX2F_RUN,          /* tid, pid: a host thread goes on with it */
	NX2F_PARK,         /* tid */
	NX2F_MAP,          /* code image: pages << 40 | address >> 12 */
	NX2F_MAPPED,       /* result */
	NX2F_UNMAP,
	NX2F_UNMAPPED,
	NX2F_PROT,         /* rights of data: pages << 40 | address >> 12 */
	NX2F_PROTECTED,
	NX2F_OP,           /* event number of a critical operation (NX2_OP) */
	NX2F_DISK,         /* bytes << 1 | write */
	NX2F_DISKED,
	NX2F_THREAD,       /* a host thread starts or ends */
	NX2F_FRAME,        /* the host presents a picture: 1 begins, 0 done */
	NX2F_DATA,         /* guest memory: pages << 40 | address >> 12 */
	NX2F_DATAFREE,
	NX2F_NOTE,         /* not used any more */
	NX2F_VM_PC,        /* guest tid, syscall instruction */
	NX2F_VM_ADDR,      /* guest tid, exact address */
	NX2F_VM_LEN,       /* guest tid, length */
	NX2F_VM_ARG,       /* guest tid, protection or advice */
	NX2F_FROM,         /* guest tid, who called the system call's wrapper (x30) */
	NX2F_IOCTL,        /* guest tid, fd << 32 | request */
	NX2F_GL,           /* guest tid, address of the graphics call that begins */
	NX2F_NAME,         /* guest tid, 8 letters of the name of a graphics call */
	NX2F_NAMED,        /* guest tid, its address */
	NX2F_KINDS
};

/* Hot-path per-syscall / per-GL tracing (off by default to avoid ~1.6 GiB SD
 * writes and cross-core atomic barriers; set NX2_FLIGHT_ALL=1 to enable). */
extern int nx2flight_verbose;

void nx2flight(int type, int tid, uint64_t arg);
/* 1: all of that from now on, and on the card within some milliseconds, for a crash that is about to come. It costs time. */
void nx2flight_trace(int on);
/* the newest n events, oldest first, one line each */
void nx2flight_dump(int n, void (*line)(const char *text, void *arg), void *arg);
/* 05_flight.bin in the folder of the run: 24 bytes per event, written by a
 * thread of its own that holds nobody up. After a kill the last milliseconds
 * are missing (one write to the card). The file starts over after 48 MiB; the
 * number in each event tells the order. tools/flight.py reads it. -1: no file,
 * the reason is in the log. */
int nx2flight_card(const char *dir);
void nx2flight_card_close(void);
static inline uint64_t nx2flight_range(uint64_t addr, uint64_t len) { return (len >> 12) << 40 | (addr >> 12 & 0xffffffffffULL); }
#endif
