/* SPDX-License-Identifier: GPL-2.0-or-later
 * The table in which the phone's kernel counts graphics memory, empty.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * libmeminfo ends whoever asks for it while it is missing, first of all
 * system_server. gpuMem.bpf should have made it, but its program hangs on a
 * trace point, and those need parts of the kernel that ours has no processor
 * support for (CONFIG_BPF_EVENTS). An empty table means "not known", and that
 * is what the framework then says.
 */
#include <errno.h>
#include <linux/bpf.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <syslog.h>
#include <unistd.h>

static int bpf(int command, union bpf_attr &a) { return (int)syscall(__NR_bpf, command, &a, sizeof(a)); }

int main()
{
	static const char path[] = "/sys/fs/bpf/map_gpuMem_gpu_mem_total_map";
	if (!access(path, F_OK))
		return 0;   /* the loader could do it after all */
	union bpf_attr a;
	memset(&a, 0, sizeof(a));
	a.map_type = BPF_MAP_TYPE_HASH;
	a.key_size = a.value_size = sizeof(uint64_t);
	a.max_entries = 1024;
	strcpy(a.map_name, "gpu_mem_total");
	const int fd = bpf(BPF_MAP_CREATE, a);
	const char *step = "BPF_MAP_CREATE";
	if (fd >= 0) {
		memset(&a, 0, sizeof(a));
		a.pathname = (uint64_t)(uintptr_t)path;
		a.bpf_fd = (uint32_t)fd;
		step = "BPF_OBJ_PIN";
		if (!bpf(BPF_OBJ_PIN, a)) {
			step = "chmod";
			if (!chmod(path, 0444))
				return 0;
		}
	}
	syslog(LOG_ERR, "nx2bpf: %s: %s", step, strerror(errno));
	return 1;
}
