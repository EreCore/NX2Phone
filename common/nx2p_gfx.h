/* SPDX-License-Identifier: GPL-2.0-or-later WITH Linux-syscall-note
 * /dev/nx2gfx - picture buffers and the screen, between guest and host.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * This file is the contract between four parts that are written separately:
 *   kernel/drivers/nx2gfx.c   the device in the library kernel (WP31)
 *   guest/gralloc/            allocator and mapper of the phone system (WP31)
 *   guest/egl/                its EGL and OpenGL ES driver (WP30)
 *   guest/composer/           its hardware composer (WP32)
 *   gfx/buffers.c             the host side: textures, CPU copies, screen (WP32)
 * Changes only through the maintainer of the interface; NX2P_GFX_ABI goes up.
 *
 * A buffer is a file descriptor. It can be passed through binder and unix
 * sockets like any other, and the host frees its memory when the last
 * descriptor of the last process is closed - also when a process dies. All
 * processes and the host live in one address space, so an address handed out
 * here is valid for everybody.
 *
 * Row 0 is the top row of the picture, always, in CPU memory and in the
 * texture. Whoever renders with OpenGL's origin at the bottom turns it.
 */
#ifndef NX2P_GFX_H
#define NX2P_GFX_H

#ifdef __KERNEL__
#include <linux/ioctl.h>
#include <linux/types.h>
#else
#include <stdint.h>
#include <sys/ioctl.h>
typedef uint32_t __nx2p_u32;
typedef int32_t __nx2p_s32;
typedef uint64_t __nx2p_u64;
#endif
#ifdef __KERNEL__
typedef __u32 __nx2p_u32;
typedef __s32 __nx2p_s32;
typedef __u64 __nx2p_u64;
#endif

#define NX2P_GFX_ABI 1
#define NX2P_GFX_DEVICE "/dev/nx2gfx"

/* The numbers of the phone system's own list of pixel formats
 * (hardware/interfaces/graphics/common), so nobody translates. */
enum nx2p_gfx_format {
	NX2P_FMT_RGBA_8888 = 1,
	NX2P_FMT_RGBX_8888 = 2,
	NX2P_FMT_RGB_565 = 4,
	NX2P_FMT_BGRA_8888 = 5,
	NX2P_FMT_RGBA_FP16 = 0x16,
	NX2P_FMT_BLOB = 0x21,              /* width bytes, height 1, never a texture */
	NX2P_FMT_IMPLEMENTATION = 0x22,    /* the driver chooses: RGBA_8888 */
	NX2P_FMT_YCBCR_420_888 = 0x23,     /* NV12, both planes in one allocation */
	NX2P_FMT_RGBA_1010102 = 0x2b,
	NX2P_FMT_R_8 = 0x38,
	NX2P_FMT_YV12 = 0x32315659,
};

/* where the newest contents are */
#define NX2P_BUF_CPU_VALID 1u
#define NX2P_BUF_GPU_VALID 2u

struct nx2p_gfx_buffer {
	__nx2p_u32 width, height;          /* in */
	__nx2p_u32 layers, format;         /* in; layers 1 */
	__nx2p_u64 usage;                  /* in: BufferUsage bits, kept as they are */
	char name[64];                     /* in: for the log, may be empty */
	__nx2p_s32 fd;                     /* out of ALLOC */
	__nx2p_u32 stride;                 /* out: pixels per row (BLOB: bytes) */
	__nx2p_u64 size;                   /* out: bytes of the CPU copy */
	__nx2p_u64 id;                     /* out: never used twice */
	__nx2p_u32 plane_offset[3], plane_stride[3];   /* out: bytes; for YUV formats */
	__nx2p_u32 state;                  /* out: NX2P_BUF_* */
	__nx2p_u32 reserved[3];
};

#define NX2P_ACCESS_READ  1u
#define NX2P_ACCESS_WRITE 2u
struct nx2p_gfx_access {
	__nx2p_u32 begin;                  /* 1: begin, 0: end (the same mode again) */
	__nx2p_u32 mode;                   /* NX2P_ACCESS_* */
	__nx2p_s32 acquire_fence;          /* sync_file or -1; the kernel waits for it */
	__nx2p_s32 release_fence;          /* out of end: sync_file or -1 (already done) */
	__nx2p_u64 address;                /* out of begin: the CPU copy, row 0 first */
};

struct nx2p_gfx_display {
	__nx2p_u32 width, height;          /* 1280 x 720 */
	__nx2p_u32 refresh_mhz;            /* 60000 */
	__nx2p_u32 dpi;
	__nx2p_u32 docked;
	__nx2p_u32 reserved[3];
};

struct nx2p_gfx_present {
	__nx2p_s32 buffer;                 /* RGBA_8888 or RGBX_8888, size of the display */
	__nx2p_s32 acquire_fence;          /* the host waits for it before it reads the buffer */
	__nx2p_u64 expected_ns;            /* CLOCK_MONOTONIC, 0: next refresh */
	__nx2p_u64 frame;                  /* out: number of this picture */
	__nx2p_s32 present_fence;          /* out: signals when it is on the screen; -1 if the host cannot say */
	__nx2p_s32 release_fence;          /* out: the previous picture's buffer is free after it; -1: already */
};

/* read() and poll() on /dev/nx2gfx itself: whole events only */
enum { NX2P_EV_VSYNC = 1, NX2P_EV_DISPLAY = 2 };
struct nx2p_gfx_event {
	__nx2p_u32 type, value;
	__nx2p_u64 ns;                     /* CLOCK_MONOTONIC */
	__nx2p_u64 count;                  /* refreshes since the start: a jump shows missed ones */
};

/* on /dev/nx2gfx */
#define NX2P_GFX_VERSION   _IOR('N', 0x00, __nx2p_u32)
#define NX2P_GFX_ALLOC     _IOWR('N', 0x01, struct nx2p_gfx_buffer)
#define NX2P_GFX_DISPLAY   _IOR('N', 0x10, struct nx2p_gfx_display)
#define NX2P_GFX_PRESENT   _IOWR('N', 0x11, struct nx2p_gfx_present)
#define NX2P_GFX_VSYNC     _IOW('N', 0x12, __nx2p_u32)      /* events on (1) or off (0) for this descriptor */
#define NX2P_GFX_BRIGHTNESS _IOW('N', 0x13, __nx2p_u32)     /* how much light the screen gives, 0 to 1000 */
/* on a buffer's descriptor */
#define NX2P_BUF_INFO      _IOR('N', 0x20, struct nx2p_gfx_buffer)
#define NX2P_BUF_ACCESS    _IOWR('N', 0x21, struct nx2p_gfx_access)

/* the same layout for kernel, bionic, glibc and newlib */
_Static_assert(sizeof(struct nx2p_gfx_buffer) == 152 && sizeof(struct nx2p_gfx_access) == 24 && sizeof(struct nx2p_gfx_display) == 32 &&
	       sizeof(struct nx2p_gfx_present) == 32 && sizeof(struct nx2p_gfx_event) == 24, "nx2p_gfx.h layout");

/* Errors are the usual ones: EINVAL for a bad argument, ENOMEM, EBADF for a
 * descriptor that is no buffer, ENODEV when the host has no GPU session. */
#endif
