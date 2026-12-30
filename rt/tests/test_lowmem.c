/* SPDX-License-Identifier: GPL-2.0-or-later
 * Runs guest_lowmem under the NX2Phone runtime and verifies zero low-4GiB and
 * host-memory leaks across normal exit, fork, concurrent exec, and orphan fork.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <stdio.h>
#include <lkl.h>

#include "rt.h"
#include "mm/low.h"
#include "mm/va.h"
#include "nx2host.h"
#include "nx2kernel.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main(int argc, char **argv)
{
	CHECK(argc == 2 && !nx2h_init());
	const struct nx2h_info *info = nx2h_info();
	nx2_va_init(info->data_lo, info->data_hi, info->image_lo, info->image_hi);
	CHECK(!nx2k_start(64ULL << 20, NULL));
	lkl_sys_mkdir("/proc", 0755);
	CHECK(!lkl_sys_mount("proc", "/proc", "proc", 0, NULL));

	FILE *in = fopen(argv[1], "rb");
	CHECK(in);
	int fd = lkl_sys_open("/lowmem", LKL_O_WRONLY | LKL_O_CREAT, 0755);
	CHECK(fd >= 0);
	char buf[16384];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), in)))
		CHECK(lkl_sys_write(fd, buf, n) == (long)n);
	CHECK(!ferror(in) && !fclose(in) && !lkl_sys_close(fd));

	struct { uint64_t handler, flags, mask; } dfl = { 0 };
	long sa[6] = { 17, (long)&dfl, 0, 8, 0, 0 };
	CHECK(!lkl_syscall(134, sa));

	struct nx2p_low_info li0, li;
	nx2p_low_info(&li0);
	CHECK(li0.reserved > 0 && li0.committed == 0);

	static const char *const modes[] = { "main", "orphan", "neighbour" };
	uint64_t base_data = 0;
	for (unsigned i = 0; i < 3; i++) {
		char *args[] = { "/lowmem", (char *)modes[i], NULL };
		char *env[] = { NULL };
		int status = 0;
		long pid = nx2_spawn(args[0], args, env);
		CHECK(pid > 0 && nx2_wait_child(pid, &status, 0) == pid);
		CHECK(!nx2_guest_drain(5000));
		if (status)
			fprintf(stderr, "%s ended with status %#x\n", modes[i], status);
		CHECK(status == 0);

		struct nx2h_stats st;
		nx2h_stats(&st);
		nx2p_low_info(&li);
		if (!i)
			base_data = st.data_bytes;
		printf("%-9s low_committed=%llu low_largest=%llu MiB data=%llu KiB\n",
		       modes[i], (unsigned long long)li.committed,
		       (unsigned long long)(li.largest >> 20), (unsigned long long)(st.data_bytes >> 10));
		CHECK(li.committed == 0);
		CHECK(li.largest == li0.largest);
		CHECK(st.data_bytes == base_data);
	}

	nx2_sigtramp_close();
	nx2_image_cache_clear();
	struct nx2h_stats st;
	nx2h_stats(&st);
	CHECK(!st.image_maps);
	nx2k_stop();
	printf("PASS: test_lowmem\n");
	return 0;
}
