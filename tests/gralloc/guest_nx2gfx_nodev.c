/* SPDX-License-Identifier: GPL-2.0-or-later
 * Guest test verifying /dev/nx2gfx weak fallback returns -ENODEV without a host GPU session.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "../../common/nx2p_gfx.h"

int main(void)
{
	int bad = 0;
	int fd = open(NX2P_GFX_DEVICE, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		printf("FAIL open %s: errno=%d\n", NX2P_GFX_DEVICE, errno);
		return 1;
	}

	uint32_t ver = 0;
	if (ioctl(fd, NX2P_GFX_VERSION, &ver) != 0 || ver != NX2P_GFX_ABI) {
		printf("FAIL VERSION: ver=%u errno=%d\n", ver, errno);
		bad++;
	}

	struct nx2p_gfx_buffer b;
	memset(&b, 0, sizeof(b));
	b.width = 64;
	b.height = 64;
	b.layers = 1;
	b.format = NX2P_FMT_RGBA_8888;
	if (ioctl(fd, NX2P_GFX_ALLOC, &b) != -1 || errno != ENODEV) {
		printf("FAIL ALLOC without host session: errno=%d (expected ENODEV=%d)\n", errno, ENODEV);
		bad++;
	}

	struct nx2p_gfx_display d;
	if (ioctl(fd, NX2P_GFX_DISPLAY, &d) != -1 || errno != ENODEV) {
		printf("FAIL DISPLAY without host session: errno=%d (expected ENODEV=%d)\n", errno, ENODEV);
		bad++;
	}

	uint32_t on = 1;
	if (ioctl(fd, NX2P_GFX_VSYNC, &on) != -1 || errno != ENODEV) {
		printf("FAIL VSYNC without host session: errno=%d (expected ENODEV=%d)\n", errno, ENODEV);
		bad++;
	}

	close(fd);
	printf("NX2GFX-NODEV-%s (%d failures)\n", bad ? "FAIL" : "OK", bad);
	return bad != 0;
}
