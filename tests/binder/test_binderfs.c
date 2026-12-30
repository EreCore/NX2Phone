/* SPDX-License-Identifier: GPL-2.0-or-later
 * Guest test for binderfs mount, binder-control, features/, and binder_logs/.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "binder_util.h"

static int read_text_file(const char *path, char *buf, size_t cap)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0)
		return -1;
	ssize_t n = read(fd, buf, cap - 1);
	close(fd);
	if (n < 0)
		return -1;
	buf[n] = '\0';
	return (int)n;
}

int main(void)
{
	printf("TEST binder_fs: mount, binder-control, features/, binder_logs/\n");
	fflush(stdout);

	B_CHECK(b_mount_binderfs() == 0, "mount binderfs at %s", B_FS_DIR);
	B_CHECK(access(B_CTL, F_OK) == 0, "binder-control exists");
	B_CHECK(access(B_DEV, F_OK) == 0, "default binder device exists");
	B_CHECK(access(B_FS_DIR "/hwbinder", F_OK) == 0, "default hwbinder exists");
	B_CHECK(access(B_FS_DIR "/vndbinder", F_OK) == 0, "default vndbinder exists");

	/* Check features/ files */
	static const char *const feat_names[] = {
		"oneway_spam_detection",
		"extended_error",
		"freeze_notification",
		"transaction_report",
	};
	for (size_t i = 0; i < sizeof(feat_names) / sizeof(feat_names[0]); i++) {
		char p[128], buf[32];
		snprintf(p, sizeof(p), "%s/features/%s", B_FS_DIR, feat_names[i]);
		int n = read_text_file(p, buf, sizeof(buf));
		B_CHECK(n > 0 && buf[0] == '1', "feature %s = '%s'", feat_names[i], n > 0 ? buf : "<err>");
	}

	/* Check binder_logs/ entries */
	static const char *const log_names[] = {
		"state",
		"state_hashed",
		"stats",
		"transactions",
		"transactions_hashed",
		"transaction_log",
		"failed_transaction_log",
	};
	for (size_t i = 0; i < sizeof(log_names) / sizeof(log_names[0]); i++) {
		char p[128], buf[256];
		snprintf(p, sizeof(p), "%s/binder_logs/%s", B_FS_DIR, log_names[i]);
		int n = read_text_file(p, buf, sizeof(buf));
		B_CHECK(n >= 0, "binder_logs/%s readable (len=%d)", log_names[i], n);
	}

	/* Open binder-control and create/delete dynamic devices */
	int ctl = open(B_CTL, O_RDWR | O_CLOEXEC);
	B_CHECK(ctl >= 0, "open binder-control");

	/* Unlinking binder-control itself must fail with EPERM */
	B_CHECK(unlink(B_CTL) < 0 && errno == EPERM, "unlink binder-control returns EPERM");

	struct b_lat lat_add, lat_ver;
	b_lat_init(&lat_add, 64);
	b_lat_init(&lat_ver, 500);

	/* Dynamic device add, duplicate EEXIST, open/mmap/proc log, unlink */
	for (int i = 0; i < 32; i++) {
		struct binderfs_device dev;
		memset(&dev, 0, sizeof(dev));
		snprintf(dev.name, sizeof(dev.name), "dyn_%d", i);
		uint64_t t0 = b_now_ns();
		int r = ioctl(ctl, BINDER_CTL_ADD, &dev);
		b_lat_add(&lat_add, b_now_ns() - t0);
		B_CHECK(r == 0 && dev.major > 0, "BINDER_CTL_ADD %s (major=%u minor=%u)",
			dev.name, dev.major, dev.minor);

		char path[128];
		snprintf(path, sizeof(path), "%s/%s", B_FS_DIR, dev.name);
		B_CHECK(access(path, F_OK) == 0, "device node %s created", path);

		if (i == 0) {
			/* Duplicate name must fail with EEXIST */
			struct binderfs_device dup = dev;
			B_CHECK(ioctl(ctl, BINDER_CTL_ADD, &dup) < 0 && errno == EEXIST,
				"duplicate BINDER_CTL_ADD returns EEXIST");

			/* Open + mmap + verify binder_logs/proc/<pid> and stats appear */
			struct b_ctx ctx;
			B_CHECK(b_open(&ctx, path, 64 * 1024) == 0, "open+mmap %s", path);
			char proc_log[128], pbuf[1024];
			snprintf(proc_log, sizeof(proc_log), "%s/binder_logs/proc/%d", B_FS_DIR, getpid());
			int pn = read_text_file(proc_log, pbuf, sizeof(pbuf));
			B_CHECK(pn > 0 && strstr(pbuf, "binder proc state:") != NULL &&
				strstr(pbuf, "context dyn_0") != NULL,
				"binder_logs/proc/%d shows active context dyn_0", getpid());
			char sbuf[4096];
			int sn = read_text_file(B_FS_DIR "/binder_logs/stats", sbuf, sizeof(sbuf));
			B_CHECK(sn > 0 && strstr(sbuf, "pages:") != NULL,
				"binder_logs/stats reports pages info");

			/* Benchmark BINDER_VERSION ioctl */
			for (int k = 0; k < 500; k++) {
				struct binder_version v = { 0 };
				uint64_t tv = b_now_ns();
				int vr = ioctl(ctx.fd, BINDER_VERSION, &v);
				b_lat_add(&lat_ver, b_now_ns() - tv);
				if (vr != 0 || v.protocol_version != BINDER_CURRENT_PROTOCOL_VERSION) {
					B_CHECK(0, "BINDER_VERSION iter %d", k);
					break;
				}
			}

			/* Test MAP_SHARED mapping too on a second dynamic device */
			b_close(&ctx);
		}
		B_CHECK(unlink(path) == 0, "unlink %s", path);
		B_CHECK(access(path, F_OK) < 0 && errno == ENOENT, "%s removed after unlink", path);
	}

	/* Verify MAP_SHARED works on binder device too */
	struct b_ctx shctx;
	B_CHECK(b_open_flags(&shctx, B_DEV, B_VM_SIZE, O_RDWR | O_CLOEXEC, MAP_SHARED) == 0,
		"open+mmap(MAP_SHARED) %s", B_DEV);
	/* Verify first page is zeroed */
	if (shctx.vm) {
		const uint64_t *z = (const uint64_t *)shctx.vm;
		int nonzero = 0;
		for (size_t i = 0; i < 512; i++) {
			if (z[i] != 0)
				nonzero = 1;
		}
		B_CHECK(!nonzero, "mapped receive buffer is zero-initialized");
	}
	b_close(&shctx);

	/* Second independent binderfs mount with max=4 option */
	mkdir("/tmp/bfs2", 0755);
	B_CHECK(mount("binder", "/tmp/bfs2", "binder", 0, "max=4") == 0, "second binderfs mount max=4");
	int ctl2 = open("/tmp/bfs2/binder-control", O_RDWR | O_CLOEXEC);
	B_CHECK(ctl2 >= 0, "open /tmp/bfs2/binder-control");
	struct binderfs_device d2;
	memset(&d2, 0, sizeof(d2));
	snprintf(d2.name, sizeof(d2.name), "extra");
	B_CHECK(ioctl(ctl2, BINDER_CTL_ADD, &d2) == 0, "4th device in max=4 mount succeeds");
	memset(&d2, 0, sizeof(d2));
	snprintf(d2.name, sizeof(d2.name), "overflow");
	B_CHECK(ioctl(ctl2, BINDER_CTL_ADD, &d2) < 0 && errno == ENOSPC,
		"5th device in max=4 mount returns ENOSPC");
	close(ctl2);
	B_CHECK(umount("/tmp/bfs2") == 0, "umount /tmp/bfs2");

	close(ctl);

	b_lat_print("binder_ctl_add", &lat_add);
	b_lat_print("binder_version_ioctl", &lat_ver);
	b_lat_free(&lat_add);
	b_lat_free(&lat_ver);

	B_REPORT("binder_fs");
	return b_fails ? 1 : 0;
}
