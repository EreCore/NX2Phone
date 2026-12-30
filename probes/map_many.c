/* SPDX-License-Identifier: GPL-2.0-or-later
 * M3 measures the cost of many live images and of individual large images.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "map_image.h"
#include "mem_common.h"

#include <errno.h>
#ifdef NX2_SWITCH2
#include <switch.h>
#endif

#define IMAGE_CAP 2300
#define IMAGE_SIZE UINT64_C(65536)

/* RO makes all uncovered pages read-only. */
static const struct nx2h_range permissions[] = {
	{ 0, NX2H_PAGE, NX2H_PROT_R | NX2H_PROT_X },
	{ NX2H_PAGE, NX2H_PAGE, NX2H_PROT_R | NX2H_PROT_W },
};

static int sysres(uint64_t *value)
{
#ifdef NX2_SWITCH2
	u64 v;
	Result rc = svcGetInfo(&v, InfoType_SystemResourceSizeUsed, CUR_PROCESS_HANDLE, 0);
	if (R_FAILED(rc)) {
		nx2p_log(NX2P_RUNTIME, NX2P_K, MAP_PHASE, "FAIL", "system resource query rc=%#x", rc);
		return -1;
	}
	*value = v;
#else
	struct nx2h_stats st;
	nx2h_stats(&st);
	*value = st.sysres_used;
#endif
	return 0;
}

static int install(struct map_image *im, unsigned slot, uint64_t size, uint64_t *ns)
{
	const struct nx2h_info *info = nx2h_info();
	/* nx2h_init reserved this window for images. Leave 64 KiB between neighbours. */
	uint64_t dst = (info->image_lo + 2 * IMAGE_SIZE - 1) & ~(IMAGE_SIZE - 1);
	dst += slot * (2 * IMAGE_SIZE);
	if (dst >= info->image_hi || size > info->image_hi - dst) {
		mem_host_error(MAP_PHASE, "image window too small", NX2H_ENOSPACE);
		return NX2H_ENOSPACE;
	}
	return map_install(MAP_PHASE, im, dst, size, permissions, MEM_LEN(permissions), 0, ns);
}

static int count_images(void)
{
	static struct map_image images[IMAGE_CAP];   /* keep the main thread stack small */
	static const unsigned marks[] = { 64, 512, 1024, 2048, IMAGE_CAP };
	struct nx2p_step s;
	uint64_t before, peak, map_total = 0, map_max = 0, ns;
	unsigned count = 0;
	if (sysres(&before))
		return -1;
	int bad = 0;
	for (size_t i = 0; i < MEM_LEN(marks); i++) {
		nx2p_begin(&s, NX2P_RUNTIME, MAP_PHASE, "grow to %u live 64 KiB RX/RW/R images", marks[i]);
		int rc = 0;
		while (count < marks[i]) {
			if (mem_exit_wanted()) {
				rc = ECANCELED;
				break;
			}
			rc = install(&images[count], count, IMAGE_SIZE, &ns);
			if (rc)
				break;
			map_total += ns;
			if (ns > map_max)
				map_max = ns;
			count++;
		}
		if (nx2p_end(&s, !rc, (uint64_t)(int64_t)rc, "%u live", count)) {
			bad = 1;
			break;
		}
	}
	int measured = !sysres(&peak);
	nx2p_begin(&s, NX2P_RUNTIME, MAP_PHASE, "release %u images in reverse order", count);
	uint64_t unmap_total = 0;
	unsigned released = 0;
	int err = 0;
	for (unsigned i = count; i; i--) {
		nx2p_beat();
		int rc = map_remove(MAP_PHASE, &images[i - 1], &ns);
		if (rc) {
			err = rc;
		} else {
			unmap_total += ns;
			released++;
		}
	}
	bad |= nx2p_end(&s, !err, (uint64_t)(int64_t)err, "%u released", released);
	nx2p_put_u64(MAP_PHASE, "m3.count_max", count, "");
	if (count) {
		nx2p_put_u64(MAP_PHASE, "m3.map_ns_avg", map_total / count, "ns");
		nx2p_put_u64(MAP_PHASE, "m3.map_ns_max", map_max, "ns");
		if (measured) {
			int64_t delta = (int64_t)peak - (int64_t)before;
			nx2p_put_i64(MAP_PHASE, "m3.sysres_per_map", delta / count, "B");
		}
	}
	if (released)
		nx2p_put_u64(MAP_PHASE, "m3.unmap_ns_avg", unmap_total / released, "ns");
	return bad || !measured ? -1 : 0;
}

static int large_image(unsigned mib, const char *key)
{
	struct map_image im;
	struct nx2p_step s;
	uint64_t ns, unmap_ns;
	nx2p_begin(&s, NX2P_RUNTIME, MAP_PHASE, "one %u MiB image", mib);
	int rc = install(&im, 0, mib * MEM_MIB, &ns);
	if (!rc) {
		rc = map_remove(MAP_PHASE, &im, &unmap_ns);
		nx2p_put_u64(MAP_PHASE, key, ns, "ns");
	}
	return nx2p_end(&s, !rc, (uint64_t)(int64_t)rc, "%u MiB", mib);
}

int map_many_run(void)
{
	struct nx2h_stats st;
	nx2h_stats(&st);
	/* A previous failed cleanup must never push the global count past the cap. */
	if (st.image_maps) {
		nx2p_log(NX2P_RUNTIME, NX2P_K, MAP_PHASE, "FAIL", "window already has %d images", st.image_maps);
		nx2p_put_bool(MAP_PHASE, "m3.ok", 0);
		return -1;
	}
	int bad = count_images();
	static const struct { unsigned mib; const char *key; } sizes[] = {
		{ 1, "m3.map_ns_1m" }, { 16, "m3.map_ns_16m" }, { 64, "m3.map_ns_64m" },
	};
	for (size_t i = 0; i < MEM_LEN(sizes); i++) {
		nx2h_stats(&st);
		if (mem_exit_wanted() || st.image_maps) {
			mem_skip(NX2P_RUNTIME, MAP_PHASE, st.image_maps ? "image still live" : "exit requested");
			bad = 1;
			break;
		}
		bad |= large_image(sizes[i].mib, sizes[i].key);
	}
	nx2p_put_bool(MAP_PHASE, "m3.ok", !bad);
	return bad ? -1 : 0;
}
