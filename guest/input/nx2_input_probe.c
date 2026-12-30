/* SPDX-License-Identifier: GPL-2.0-or-later
 * Guest evdev probe verifying NX2Phone virtual input devices, InputFlinger
 * classification rules, .idc/.kl configs, and live events through SYN_REPORT.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define MAX_DEVS 32
#define BIT_BYTES(max_bit) (((max_bit) / 8) + 1)

#ifndef KEY_APPSELECT
#define KEY_APPSELECT 580
#endif

/* Bitmask mirroring InputFlinger EventHub device classes. */
enum {
	CLS_KEYBOARD = 1u << 0,
	CLS_ALPHAKEY = 1u << 1,
	CLS_DPAD     = 1u << 2,
	CLS_GAMEPAD  = 1u << 3,
	CLS_JOYSTICK = 1u << 4,
	CLS_CURSOR   = 1u << 5,
	CLS_TOUCH    = 1u << 6
};

struct dev_info {
	int fd;
	char path[300];
	char name[96];
	struct input_id id;
	uint32_t classes;
	int kind; /* 0=other, 1=kbd, 2=mouse, 3=pad */
	uint64_t ev_count;
	uint64_t syn_count;
};

static int test_bit(const uint8_t *bits, size_t bytes, unsigned bit)
{
	if (bit / 8 >= bytes)
		return 0;
	return (bits[bit / 8] >> (bit % 8)) & 1;
}

static int any_bit(const uint8_t *bits, size_t bytes, unsigned start, unsigned end)
{
	for (unsigned b = start; b < end && b / 8 < bytes; b++) {
		if (test_bit(bits, bytes, b))
			return 1;
	}
	return 0;
}

static uint32_t classify_evdev(int fd, int *out_abs_ok)
{
	uint8_t ev_bits[BIT_BYTES(EV_MAX)];
	uint8_t key_bits[BIT_BYTES(KEY_MAX)];
	uint8_t rel_bits[BIT_BYTES(REL_MAX)];
	uint8_t abs_bits[BIT_BYTES(ABS_MAX)];
	memset(ev_bits, 0, sizeof(ev_bits));
	memset(key_bits, 0, sizeof(key_bits));
	memset(rel_bits, 0, sizeof(rel_bits));
	memset(abs_bits, 0, sizeof(abs_bits));

	(void)ioctl(fd, EVIOCGBIT(0, sizeof(ev_bits)), ev_bits);
	(void)ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key_bits)), key_bits);
	(void)ioctl(fd, EVIOCGBIT(EV_REL, sizeof(rel_bits)), rel_bits);
	(void)ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs_bits)), abs_bits);

	uint32_t cls = 0;

	/* EventHub keyboard / alphakey / dpad / gamepad checks. */
	int has_kbd_keys = any_bit(key_bits, sizeof(key_bits), 0, BTN_MISC) ||
			   any_bit(key_bits, sizeof(key_bits), BTN_WHEEL, KEY_MAX + 1);
	int has_gamepad = any_bit(key_bits, sizeof(key_bits), BTN_GAMEPAD, BTN_DIGI);
	if (has_kbd_keys || has_gamepad)
		cls |= CLS_KEYBOARD;
	if (test_bit(key_bits, sizeof(key_bits), KEY_Q))
		cls |= CLS_ALPHAKEY;
	if (test_bit(key_bits, sizeof(key_bits), KEY_UP) &&
	    test_bit(key_bits, sizeof(key_bits), KEY_DOWN) &&
	    test_bit(key_bits, sizeof(key_bits), KEY_LEFT) &&
	    test_bit(key_bits, sizeof(key_bits), KEY_RIGHT) &&
	    test_bit(key_bits, sizeof(key_bits), KEY_SELECT))
		cls |= CLS_DPAD;
	if (has_gamepad)
		cls |= CLS_GAMEPAD;

	/* Relative pointer: BTN_MOUSE (BTN_LEFT) + REL_X + REL_Y. */
	if (test_bit(key_bits, sizeof(key_bits), BTN_MOUSE) &&
	    test_bit(rel_bits, sizeof(rel_bits), REL_X) &&
	    test_bit(rel_bits, sizeof(rel_bits), REL_Y))
		cls |= CLS_CURSOR;

	/* Joystick: gamepad buttons + analog axes. */
	if (has_gamepad &&
	    test_bit(ev_bits, sizeof(ev_bits), EV_ABS) &&
	    test_bit(abs_bits, sizeof(abs_bits), ABS_X) &&
	    test_bit(abs_bits, sizeof(abs_bits), ABS_Y))
		cls |= CLS_JOYSTICK;

	/* Touch must NOT be set on any of our docked devices. */
	if (test_bit(key_bits, sizeof(key_bits), BTN_TOUCH) ||
	    test_bit(abs_bits, sizeof(abs_bits), ABS_MT_POSITION_X))
		cls |= CLS_TOUCH;

	if (out_abs_ok) {
		*out_abs_ok = 1;
		if (cls & CLS_JOYSTICK) {
			static const int stick_axes[4] = { ABS_X, ABS_Y, ABS_RX, ABS_RY };
			for (int i = 0; i < 4; i++) {
				struct input_absinfo ai;
				if (ioctl(fd, EVIOCGABS(stick_axes[i]), &ai) < 0 ||
				    ai.minimum != -32767 || ai.maximum != 32767 ||
				    ai.flat != 4096)
					*out_abs_ok = 0;
			}
			static const int hat_axes[2] = { ABS_HAT0X, ABS_HAT0Y };
			for (int i = 0; i < 2; i++) {
				struct input_absinfo ai;
				if (ioctl(fd, EVIOCGABS(hat_axes[i]), &ai) < 0 ||
				    ai.minimum != -1 || ai.maximum != 1)
					*out_abs_ok = 0;
			}
		}
	}
	return cls;
}

static int file_contains(const char *path, const char *needle)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return 0;
	char buf[8192];
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = '\0';
	return strstr(buf, needle) != NULL;
}

static int verify_configs(const char *cfg_dir)
{
	static const struct {
		const char *rel;
		const char *req1;
		const char *req2;
	} checks[] = {
		{ "idc/Vendor_057e_Product_2011.idc", "device.internal = 0", "keyboard.layout = Vendor_057e_Product_2011" },
		{ "idc/Vendor_057e_Product_2012.idc", "device.internal = 0", "cursor.mode = pointer" },
		{ "idc/Vendor_057e_Product_2013.idc", "device.internal = 0", "keyboard.layout = Vendor_057e_Product_2013" },
		{ "keylayout/Vendor_057e_Product_2011.kl", "key 158   BACK", "key 580   APP_SWITCH" },
		{ "keylayout/Vendor_057e_Product_2013.kl", "key 0x130 BUTTON_A", "axis 0x00 X flat 4096" },
	};
	for (size_t i = 0; i < sizeof(checks) / sizeof(checks[0]); i++) {
		char full[256];
		snprintf(full, sizeof(full), "%s/%s", cfg_dir, checks[i].rel);
		if (!file_contains(full, checks[i].req1) || !file_contains(full, checks[i].req2)) {
			fprintf(stderr, "nx2_input_probe: config check failed for %s\n", full);
			return -1;
		}
	}
	printf("PROBE configs_ok dir=%s count=%zu\n", cfg_dir, sizeof(checks) / sizeof(checks[0]));
	return 0;
}

int main(int argc, char **argv)
{
	const char *cfg_dir = NULL;
	const char *ready_file = NULL;
	int expect_events = 0;
	int timeout_ms = 5000;

	setbuf(stdout, NULL);
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--config-dir") == 0 && i + 1 < argc) {
			cfg_dir = argv[++i];
		} else if (strcmp(argv[i], "--ready-file") == 0 && i + 1 < argc) {
			ready_file = argv[++i];
		} else if (strcmp(argv[i], "--expect-events") == 0) {
			expect_events = 1;
		} else if (strcmp(argv[i], "--timeout-ms") == 0 && i + 1 < argc) {
			timeout_ms = atoi(argv[++i]);
		} else {
			fprintf(stderr, "usage: %s [--config-dir DIR] [--ready-file FILE] [--expect-events] [--timeout-ms MS]\n",
				argv[0]);
			return 2;
		}
	}

	if (cfg_dir && verify_configs(cfg_dir) != 0)
		return 1;

	DIR *dir = opendir("/dev/input");
	if (!dir) {
		fprintf(stderr, "nx2_input_probe: opendir /dev/input failed: %s\n", strerror(errno));
		return 1;
	}

	struct dev_info devs[MAX_DEVS];
	int ndevs = 0;
	int found_kbd = 0, found_mouse = 0, found_pad = 0;

	struct dirent *de;
	while ((de = readdir(dir)) != NULL && ndevs < MAX_DEVS) {
		if (strncmp(de->d_name, "event", 5) != 0)
			continue;
		struct dev_info *d = &devs[ndevs];
		memset(d, 0, sizeof(*d));
		snprintf(d->path, sizeof(d->path), "/dev/input/%s", de->d_name);
		d->fd = open(d->path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (d->fd < 0)
			continue;
		if (ioctl(d->fd, EVIOCGID, &d->id) < 0 ||
		    ioctl(d->fd, EVIOCGNAME(sizeof(d->name) - 1), d->name) < 0) {
			close(d->fd);
			continue;
		}
		int abs_ok = 1;
		d->classes = classify_evdev(d->fd, &abs_ok);
		if (d->id.vendor == 0x057eu && d->id.product == 0x2011u) {
			d->kind = 1;
			found_kbd = 1;
			if ((d->classes & (CLS_KEYBOARD | CLS_ALPHAKEY | CLS_DPAD)) !=
			    (CLS_KEYBOARD | CLS_ALPHAKEY | CLS_DPAD) ||
			    (d->classes & (CLS_CURSOR | CLS_TOUCH))) {
				fprintf(stderr, "nx2_input_probe: bad keyboard class mask 0x%x\n", d->classes);
				closedir(dir);
				return 1;
			}
		} else if (d->id.vendor == 0x057eu && d->id.product == 0x2012u) {
			d->kind = 2;
			found_mouse = 1;
			if (!(d->classes & CLS_CURSOR) || (d->classes & (CLS_TOUCH | CLS_KEYBOARD))) {
				fprintf(stderr, "nx2_input_probe: bad mouse class mask 0x%x\n", d->classes);
				closedir(dir);
				return 1;
			}
		} else if (d->id.vendor == 0x057eu && d->id.product == 0x2013u) {
			d->kind = 3;
			found_pad = 1;
			if ((d->classes & (CLS_KEYBOARD | CLS_DPAD | CLS_GAMEPAD | CLS_JOYSTICK)) !=
			    (CLS_KEYBOARD | CLS_DPAD | CLS_GAMEPAD | CLS_JOYSTICK) ||
			    (d->classes & CLS_TOUCH) || !abs_ok) {
				fprintf(stderr, "nx2_input_probe: bad pad class mask 0x%x abs_ok=%d\n",
					d->classes, abs_ok);
				closedir(dir);
				return 1;
			}
		}
		printf("PROBE dev=%s id=%04x:%04x:%04x:%04x name=\"%s\" classes=0x%02x\n",
		       d->path, d->id.bustype, d->id.vendor, d->id.product, d->id.version,
		       d->name, d->classes);
		ndevs++;
	}
	closedir(dir);

	if (!found_kbd || !found_mouse || !found_pad) {
		fprintf(stderr, "nx2_input_probe: missing devices (kbd=%d mouse=%d pad=%d)\n",
			found_kbd, found_mouse, found_pad);
		for (int i = 0; i < ndevs; i++)
			close(devs[i].fd);
		return 1;
	}

	if (!expect_events) {
		printf("PROBE summary devs=%d status=PASS\n", ndevs);
		for (int i = 0; i < ndevs; i++)
			close(devs[i].fd);
		return 0;
	}

	/* Signal host feeder after all evdev fds are open so zero events are missed. */
	if (ready_file) {
		int rf = open(ready_file, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
		if (rf >= 0) {
			const char ok[] = "ready\n";
			if (write(rf, ok, sizeof(ok) - 1) < 0)
				fprintf(stderr, "nx2_input_probe: write ready file failed\n");
			close(rf);
		}
	}

	struct pollfd pfds[MAX_DEVS];
	for (int i = 0; i < ndevs; i++) {
		pfds[i].fd = devs[i].fd;
		pfds[i].events = POLLIN;
		pfds[i].revents = 0;
	}

	/* Track essential docked milestones across all three devices. */
	int saw_kbd_q = 0, saw_kbd_enter = 0, saw_kbd_app = 0;
	int saw_rel_x = 0, saw_rel_y = 0, saw_wheel = 0, saw_btn_left = 0;
	int saw_pad_a = 0, saw_pad_home = 0, saw_pad_back = 0, saw_pad_switch = 0;
	int saw_pad_vol = 0, saw_pad_select = 0, saw_pad_abs = 0, saw_pad_hat = 0;
	int saw_all_syn = 0;

	int elapsed = 0;
	const int slice_ms = 50;
	while (elapsed < timeout_ms) {
		int pr = poll(pfds, (nfds_t)ndevs, slice_ms);
		if (pr < 0) {
			if (errno == EINTR)
				continue;
			fprintf(stderr, "nx2_input_probe: poll failed: %s\n", strerror(errno));
			break;
		}
		if (pr == 0) {
			elapsed += slice_ms;
			continue;
		}
		for (int i = 0; i < ndevs; i++) {
			if (!(pfds[i].revents & POLLIN))
				continue;
			struct input_event ev;
			for (;;) {
				ssize_t n = read(devs[i].fd, &ev, sizeof(ev));
				if (n < 0) {
					if (errno == EAGAIN || errno == EWOULDBLOCK)
						break;
					fprintf(stderr, "nx2_input_probe: read %s failed: %s\n",
						devs[i].path, strerror(errno));
					break;
				}
				if (n != (ssize_t)sizeof(ev))
					break;
				if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
					devs[i].syn_count++;
				} else {
					devs[i].ev_count++;
				}
				if (devs[i].kind == 1 && ev.type == EV_KEY && ev.value == 1) {
					if (ev.code == KEY_Q) saw_kbd_q = 1;
					if (ev.code == KEY_ENTER) saw_kbd_enter = 1;
					if (ev.code == KEY_APPSELECT) saw_kbd_app = 1;
				} else if (devs[i].kind == 2) {
					if (ev.type == EV_REL && ev.code == REL_X && ev.value != 0) saw_rel_x = 1;
					if (ev.type == EV_REL && ev.code == REL_Y && ev.value != 0) saw_rel_y = 1;
					if (ev.type == EV_REL && ev.code == REL_WHEEL && ev.value != 0) saw_wheel = 1;
					if (ev.type == EV_KEY && ev.code == BTN_LEFT && ev.value == 1) saw_btn_left = 1;
				} else if (devs[i].kind == 3) {
					if (ev.type == EV_KEY && ev.value == 1) {
						if (ev.code == BTN_SOUTH) saw_pad_a = 1;
						if (ev.code == KEY_HOMEPAGE) saw_pad_home = 1;
						if (ev.code == KEY_BACK) saw_pad_back = 1;
						if (ev.code == KEY_APPSELECT) saw_pad_switch = 1;
						if (ev.code == KEY_VOLUMEUP) saw_pad_vol = 1;
						if (ev.code == BTN_SELECT) saw_pad_select = 1;
					}
					if (ev.type == EV_ABS && ev.code == ABS_X && ev.value != 0) saw_pad_abs = 1;
					if (ev.type == EV_ABS && ev.code == ABS_HAT0Y && ev.value != 0) saw_pad_hat = 1;
				}
			}
		}

		int syn_ok = 1;
		for (int i = 0; i < ndevs; i++) {
			if (devs[i].kind >= 1 && devs[i].kind <= 3 && devs[i].syn_count == 0)
				syn_ok = 0;
		}
		if (syn_ok && saw_kbd_q && saw_kbd_enter && saw_kbd_app &&
		    saw_rel_x && saw_rel_y && saw_wheel && saw_btn_left &&
		    saw_pad_a && saw_pad_home && saw_pad_back && saw_pad_switch &&
		    saw_pad_vol && saw_pad_select && saw_pad_abs && saw_pad_hat) {
			saw_all_syn = 1;
			break;
		}
	}

	for (int i = 0; i < ndevs; i++) {
		printf("PROBE stats dev=%s kind=%d events=%llu syn=%llu\n",
		       devs[i].path, devs[i].kind,
		       (unsigned long long)devs[i].ev_count,
		       (unsigned long long)devs[i].syn_count);
		close(devs[i].fd);
	}

	if (!saw_all_syn) {
		fprintf(stderr,
			"nx2_input_probe: incomplete milestones kbd(%d,%d,%d) mouse(%d,%d,%d,%d) pad(%d,%d,%d,%d,%d,%d,%d,%d)\n",
			saw_kbd_q, saw_kbd_enter, saw_kbd_app,
			saw_rel_x, saw_rel_y, saw_wheel, saw_btn_left,
			saw_pad_a, saw_pad_home, saw_pad_back, saw_pad_switch,
			saw_pad_vol, saw_pad_select, saw_pad_abs, saw_pad_hat);
		return 1;
	}
	printf("PROBE live_events status=PASS\n");
	return 0;
}
