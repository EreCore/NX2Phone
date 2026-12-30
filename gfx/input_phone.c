/* SPDX-License-Identifier: GPL-2.0-or-later
 * Docked-capable virtual uinput devices (keyboard, mouse, controller) for NX2Phone.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "input_phone.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#if defined(NX2_SIM) || defined(NX2_SWITCH2)
#define NX2_PINP_WITH_LKL 1
struct lsm_ctx;
#include <lkl.h>
#include "nx2diag.h"
#include "nx2host.h"
#endif

#ifdef NX2_SWITCH2
#include <switch.h>
#include "nx2hw.h"
#endif

/* Linux uinput ioctl numbers (identical on AArch64 and x86-64). */
#define UI_DEV_CREATE   0x5501UL
#define UI_DEV_DESTROY  0x5502UL
#define UI_DEV_SETUP    0x405c5503UL
#define UI_ABS_SETUP    0x401c5504UL
#define UI_SET_EVBIT    0x40045564UL
#define UI_SET_KEYBIT   0x40045565UL
#define UI_SET_RELBIT   0x40045566UL
#define UI_SET_PROPBIT  0x4004556eUL
#define UI_SET_ABSBIT   0x40045567UL

#define SPEED_COUNT 5
static const float k_speed_mult[SPEED_COUNT] = { 0.5f, 0.75f, 1.0f, 1.4f, 2.0f };

/* Chorded system shortcut bits while MINUS is held. */
/* Minus and right on the cross: the picture turns on. Android has no key for that, so the stage tells it (control.c). */
static volatile uint32_t turns;
static int turn_held;
void nx2_phone_turn(void) { __atomic_add_fetch(&turns, 1, __ATOMIC_ACQ_REL); }
uint32_t nx2_phone_turns(void) { return __atomic_load_n(&turns, __ATOMIC_ACQUIRE); }

enum {
	CHORD_HOME    = 1u << 0,
	CHORD_BACK    = 1u << 1,
	CHORD_SWITCH  = 1u << 2,
	CHORD_VOL_UP  = 1u << 3,
	CHORD_VOL_DN  = 1u << 4,
	CHORD_MUTE    = 1u << 5,
	CHORD_POWER   = 1u << 6,
	CHORD_ALL     = 1u << 16,   /* no chord: X in cursor mode */
};

/* USB HID usage (0x04..0xe7) -> Linux key code (matches kernel hid-input.c). */
static const uint16_t k_hid2linux[256] = {
	[0x04] = 30,  [0x05] = 48,  [0x06] = 46,  [0x07] = 32,  [0x08] = 18,  [0x09] = 33,  [0x0a] = 34,  [0x0b] = 35,
	[0x0c] = 23,  [0x0d] = 36,  [0x0e] = 37,  [0x0f] = 38,  [0x10] = 50,  [0x11] = 49,  [0x12] = 24,  [0x13] = 25,
	[0x14] = 16,  [0x15] = 19,  [0x16] = 31,  [0x17] = 20,  [0x18] = 22,  [0x19] = 47,  [0x1a] = 17,  [0x1b] = 45,
	[0x1c] = 21,  [0x1d] = 44,  [0x1e] = 2,   [0x1f] = 3,   [0x20] = 4,   [0x21] = 5,   [0x22] = 6,   [0x23] = 7,
	[0x24] = 8,   [0x25] = 9,   [0x26] = 10,  [0x27] = 11,  [0x28] = 28,  [0x29] = 1,   [0x2a] = 14,  [0x2b] = 15,
	[0x2c] = 57,  [0x2d] = 12,  [0x2e] = 13,  [0x2f] = 26,  [0x30] = 27,  [0x31] = 43,  [0x32] = 43,  [0x33] = 39,
	[0x34] = 40,  [0x35] = 41,  [0x36] = 51,  [0x37] = 52,  [0x38] = 53,  [0x39] = 58,  [0x3a] = 59,  [0x3b] = 60,
	[0x3c] = 61,  [0x3d] = 62,  [0x3e] = 63,  [0x3f] = 64,  [0x40] = 65,  [0x41] = 66,  [0x42] = 67,  [0x43] = 68,
	[0x44] = 87,  [0x45] = 88,  [0x46] = 99,  [0x47] = 70,  [0x48] = 119, [0x49] = 110, [0x4a] = 102, [0x4b] = 104,
	[0x4c] = 111, [0x4d] = 107, [0x4e] = 109, [0x4f] = 106, [0x50] = 105, [0x51] = 108, [0x52] = 103, [0x53] = 69,
	[0x54] = 98,  [0x55] = 55,  [0x56] = 74,  [0x57] = 78,  [0x58] = 96,  [0x59] = 79,  [0x5a] = 80,  [0x5b] = 81,
	[0x5c] = 75,  [0x5d] = 76,  [0x5e] = 77,  [0x5f] = 71,  [0x60] = 72,  [0x61] = 73,  [0x62] = 82,  [0x63] = 83,
	[0x64] = 86,  [0x65] = 127, [0x66] = 116, [0x67] = 117, [0x68] = 183, [0x69] = 184, [0x6a] = 185, [0x6b] = 186,
	[0x6c] = 187, [0x6d] = 188, [0x6e] = 189, [0x6f] = 190, [0x70] = 191, [0x71] = 192, [0x72] = 193, [0x73] = 194,
	[0x74] = 134, [0x75] = 138, [0x76] = 130, [0x77] = 132, [0x78] = 128, [0x79] = 129, [0x7a] = 131, [0x7b] = 137,
	[0x7c] = 133, [0x7d] = 135, [0x7e] = 136, [0x7f] = 113, [0x80] = 115, [0x81] = 114,
	[0x85] = 121, [0x87] = 89,  [0x88] = 93,  [0x89] = 124, [0x8a] = 92,  [0x8b] = 94,  [0x8c] = 95,
	[0x90] = 122, [0x91] = 123, [0x92] = 90,  [0x93] = 91,  [0x94] = 85,  [0x9c] = 111,
	[0xe0] = 29,  [0xe1] = 42,  [0xe2] = 56,  [0xe3] = 125, [0xe4] = 97,  [0xe5] = 54,  [0xe6] = 100, [0xe7] = 126,
};

uint16_t nx2_phone_hid_to_linux(int usage)
{
	return (usage >= 0 && usage < 256) ? k_hid2linux[usage] : 0u;
}

static int bit_test(const uint64_t *bits, uint16_t code)
{
	if (code >= NX2_KEY_MAX_TRACKED)
		return 0;
	return (int)((bits[code / 64u] >> (code % 64u)) & 1ULL);
}

static void bit_set(uint64_t *bits, uint16_t code, int on)
{
	if (code >= NX2_KEY_MAX_TRACKED)
		return;
	uint64_t mask = 1ULL << (code % 64u);
	if (on)
		bits[code / 64u] |= mask;
	else
		bits[code / 64u] &= ~mask;
}

static int32_t clamp_stick(int32_t v)
{
	if (v < NX2_ABS_STICK_MIN)
		return NX2_ABS_STICK_MIN;
	if (v > NX2_ABS_STICK_MAX)
		return NX2_ABS_STICK_MAX;
	return v;
}

#ifdef NX2_PINP_WITH_LKL
static int lkl_open_uinput(void *user)
{
	(void)user;
	return (int)lkl_sys_open("/dev/uinput", LKL_O_WRONLY | LKL_O_NONBLOCK | LKL_O_CLOEXEC, 0);
}

static long lkl_ioctl_val(void *user, int fd, unsigned long req, unsigned long val)
{
	(void)user;
	return lkl_sys_ioctl(fd, (unsigned int)req, (long)val);
}

static long lkl_ioctl_ptr(void *user, int fd, unsigned long req, const void *ptr)
{
	(void)user;
	return lkl_sys_ioctl(fd, (unsigned int)req, (long)(uintptr_t)ptr);
}

static long lkl_write_ev(void *user, int fd, const struct nx2_input_event *ev, size_t count)
{
	(void)user;
	const char *p = (const char *)ev;
	size_t bytes = count * sizeof(*ev);
	size_t done = 0;
	while (done < bytes) {
		long r = lkl_sys_write(fd, p + done, bytes - done);
		if (r == -LKL_EINTR)
			continue;
		if (r <= 0)
			return r < 0 ? r : -EIO;
		done += (size_t)r;
	}
	return (long)done;
}

static int lkl_close_uinput(void *user, int fd)
{
	(void)user;
	return (int)lkl_sys_close(fd);
}

/* Locate /dev/input/eventN via /sys/class/input/event*\/device/name. */
static void lkl_find_node(void *user, const char *name, char *node, size_t nsize)
{
	(void)user;
	if (!node || !nsize)
		return;
	node[0] = '\0';
	int d = (int)lkl_sys_open("/sys/class/input", LKL_O_RDONLY | LKL_O_DIRECTORY | LKL_O_CLOEXEC, 0);
	if (d < 0)
		return;
	_Alignas(8) char ents[4096];   /* struct dirent64 begins with 64 bit numbers */
	long n;
	while (!node[0] && (n = lkl_sys_getdents64(d, (void *)ents, sizeof(ents))) > 0) {
		for (long off = 0; off < n;) {
			struct {
				uint64_t ino;
				int64_t off;
				uint16_t reclen;
				uint8_t type;
				char name[];
			} *de = (void *)(ents + off);
			off += de->reclen;
			if (strncmp(de->name, "event", 5) != 0)
				continue;
			char path[128];
			char got[96];
			memset(got, 0, sizeof(got));
			snprintf(path, sizeof(path), "/sys/class/input/%s/device/name", de->name);
			int f = (int)lkl_sys_open(path, LKL_O_RDONLY | LKL_O_CLOEXEC, 0);
			long k = f >= 0 ? lkl_sys_read(f, got, sizeof(got) - 1) : -1;
			if (f >= 0)
				lkl_sys_close(f);
			if (k <= 0)
				continue;
			got[k] = '\0';
			got[strcspn(got, "\r\n")] = '\0';
			if (strcmp(got, name) == 0) {
				snprintf(node, nsize, "/dev/input/%s", de->name);
				break;
			}
		}
	}
	lkl_sys_close(d);
}

static const struct nx2_phone_input_ops k_lkl_ops = {
	.user = NULL,
	.open_uinput = lkl_open_uinput,
	.ioctl_val = lkl_ioctl_val,
	.ioctl_ptr = lkl_ioctl_ptr,
	.write_ev = lkl_write_ev,
	.close_uinput = lkl_close_uinput,
	.find_node = lkl_find_node,
};

#define PINP_LOGI(code, fmt, ...) NX2_LOGI(INPUT, code, fmt, ##__VA_ARGS__)
#define PINP_LOGW(code, fmt, ...) NX2_LOGW(INPUT, code, fmt, ##__VA_ARGS__)
#define PINP_LOGE(code, fmt, ...) NX2_LOGE(INPUT, code, fmt, ##__VA_ARGS__)
#else
#define PINP_LOGI(code, fmt, ...) ((void)0)
#define PINP_LOGW(code, fmt, ...) ((void)0)
#define PINP_LOGE(code, fmt, ...) ((void)0)
#endif

static int write_batch(struct nx2_phone_input *in, enum nx2_pinp_dev dev,
		       const struct nx2_input_event *evs, size_t n)
{
	if (!in || !in->open_ok || !in->ops || dev >= NX2_PINP_DEV_COUNT)
		return -ENODEV;
	int fd = in->fds[dev];
	if (fd < 0)
		return -ENODEV;
	if (!n)
		return 0;
	long r = in->ops->write_ev(in->ops->user, fd, evs, n);
	if (r < 0 || (size_t)r != n * sizeof(*evs)) {
		in->stats.write_errors++;
		PINP_LOGW(16035, "phone input write dev=%d count=%zu failed (%ld)", (int)dev, n, r);
		return r < 0 ? (int)r : -EIO;
	}
	uint64_t non_syn = 0;
	uint64_t syns = 0;
	for (size_t i = 0; i < n; i++) {
		if (evs[i].type == NX2_EV_SYN && evs[i].code == NX2_SYN_REPORT)
			syns++;
		else
			non_syn++;
	}
	if (dev == NX2_PINP_DEV_KBD)
		in->stats.kbd_events += non_syn;
	else if (dev == NX2_PINP_DEV_MOUSE)
		in->stats.mouse_events += non_syn;
	else if (dev == NX2_PINP_DEV_TOUCH)
		in->stats.touch_events += non_syn;
	else
		in->stats.pad_events += non_syn;
	in->stats.syn_reports += syns;
	return 0;
}

static int set_bit(const struct nx2_phone_input_ops *ops, int fd, unsigned long req, unsigned long bit)
{
	long r = ops->ioctl_val(ops->user, fd, req, bit);
	return r < 0 ? (int)r : 0;
}

static int setup_abs(const struct nx2_phone_input_ops *ops, int fd, uint16_t code,
		     int32_t min_v, int32_t max_v, int32_t fuzz, int32_t flat)
{
	int rc = set_bit(ops, fd, UI_SET_ABSBIT, code);
	if (rc)
		return rc;
	struct nx2_uinput_abs_setup as;
	memset(&as, 0, sizeof(as));
	as.code = code;
	as.absinfo.minimum = min_v;
	as.absinfo.maximum = max_v;
	as.absinfo.fuzz = fuzz;
	as.absinfo.flat = flat;
	long r = ops->ioctl_ptr(ops->user, fd, UI_ABS_SETUP, &as);
	return r < 0 ? (int)r : 0;
}

static int create_device(const struct nx2_phone_input_ops *ops, enum nx2_pinp_dev dev,
			 char *node, size_t nsize)
{
	const char *name = dev == NX2_PINP_DEV_KBD ? NX2_PINP_NAME_KEYBOARD
			 : dev == NX2_PINP_DEV_MOUSE ? NX2_PINP_NAME_MOUSE
			 : dev == NX2_PINP_DEV_TOUCH ? NX2_PINP_NAME_TOUCH
			 : NX2_PINP_NAME_PAD;
	uint16_t product = dev == NX2_PINP_DEV_KBD ? NX2_PINP_PROD_KEYBOARD
			 : dev == NX2_PINP_DEV_MOUSE ? NX2_PINP_PROD_MOUSE
			 : dev == NX2_PINP_DEV_TOUCH ? NX2_PINP_PROD_TOUCH
			 : NX2_PINP_PROD_PAD;

	int fd = ops->open_uinput(ops->user);
	if (fd < 0) {
		PINP_LOGE(16030, "open /dev/uinput for \"%s\" failed (%d)", name, fd);
		return fd;
	}

	int rc = set_bit(ops, fd, UI_SET_EVBIT, NX2_EV_KEY);
	if (!rc && dev == NX2_PINP_DEV_KBD) {
		/* Standard keyboard keys (1..248) plus system navigation keys so a
		 * docked keyboard covers DPAD, HOME, BACK, APP_SWITCH, POWER, VOLUME. */
		for (unsigned k = 1; !rc && k <= 248u; k++)
			rc = set_bit(ops, fd, UI_SET_KEYBIT, k);
		if (!rc) rc = set_bit(ops, fd, UI_SET_KEYBIT, NX2_KEY_SELECT);
		if (!rc) rc = set_bit(ops, fd, UI_SET_KEYBIT, NX2_KEY_APPSELECT);
	} else if (!rc && dev == NX2_PINP_DEV_MOUSE) {
		/* Relative pointer only (no EV_ABS/BTN_TOUCH) so EventHub classifies it
		 * unambiguously as CURSOR (visible pointer in docked mode). */
		rc = set_bit(ops, fd, UI_SET_EVBIT, NX2_EV_REL);
		if (!rc) rc = set_bit(ops, fd, UI_SET_RELBIT, NX2_REL_X);
		if (!rc) rc = set_bit(ops, fd, UI_SET_RELBIT, NX2_REL_Y);
		if (!rc) rc = set_bit(ops, fd, UI_SET_RELBIT, NX2_REL_WHEEL);
		if (!rc) rc = set_bit(ops, fd, UI_SET_RELBIT, NX2_REL_HWHEEL);
		if (!rc) rc = set_bit(ops, fd, UI_SET_KEYBIT, NX2_BTN_LEFT);
		if (!rc) rc = set_bit(ops, fd, UI_SET_KEYBIT, NX2_BTN_RIGHT);
		if (!rc) rc = set_bit(ops, fd, UI_SET_KEYBIT, NX2_BTN_MIDDLE);
		if (!rc) rc = set_bit(ops, fd, UI_SET_KEYBIT, NX2_BTN_SIDE);
		if (!rc) rc = set_bit(ops, fd, UI_SET_KEYBIT, NX2_BTN_EXTRA);
	} else if (!rc && dev == NX2_PINP_DEV_TOUCH) {
		rc = set_bit(ops, fd, UI_SET_PROPBIT, 1); /* INPUT_PROP_DIRECT */
		if (!rc) rc = set_bit(ops, fd, UI_SET_KEYBIT, NX2_BTN_TOUCH);
		if (!rc) rc = set_bit(ops, fd, UI_SET_EVBIT, NX2_EV_ABS);
		if (!rc) rc = setup_abs(ops, fd, NX2_ABS_X, 0, 1279, 0, 0);
		if (!rc) rc = setup_abs(ops, fd, NX2_ABS_Y, 0, 719, 0, 0);
		if (!rc) rc = setup_abs(ops, fd, NX2_ABS_MT_SLOT, 0, NX2_TOUCH_SLOTS - 1, 0, 0);
		if (!rc) rc = setup_abs(ops, fd, NX2_ABS_MT_TRACKING_ID, 0, 65535, 0, 0);
		if (!rc) rc = setup_abs(ops, fd, NX2_ABS_MT_POSITION_X, 0, 1279, 0, 0);
		if (!rc) rc = setup_abs(ops, fd, NX2_ABS_MT_POSITION_Y, 0, 719, 0, 0);
	} else if (!rc && dev == NX2_PINP_DEV_PAD) {
		/* Gamepad + DPAD + docked system navigation keys + dual analog sticks + hat. */
		static const uint16_t pad_keys[] = {
			NX2_KEY_UP, NX2_KEY_DOWN, NX2_KEY_LEFT, NX2_KEY_RIGHT, NX2_KEY_SELECT,
			NX2_KEY_BACK, NX2_KEY_HOMEPAGE, NX2_KEY_APPSELECT, NX2_KEY_ALL_APPS,
			NX2_KEY_NOTIFICATIONS,
			NX2_KEY_POWER, NX2_KEY_VOLUMEUP, NX2_KEY_VOLUMEDOWN, NX2_KEY_MUTE,
			NX2_BTN_SOUTH, NX2_BTN_EAST, NX2_BTN_NORTH, NX2_BTN_WEST,
			NX2_BTN_TL, NX2_BTN_TR, NX2_BTN_TL2, NX2_BTN_TR2,
			NX2_BTN_SELECT, NX2_BTN_START, NX2_BTN_MODE,
			NX2_BTN_THUMBL, NX2_BTN_THUMBR,
		};
		rc = set_bit(ops, fd, UI_SET_EVBIT, NX2_EV_ABS);
		for (size_t i = 0; !rc && i < sizeof(pad_keys) / sizeof(pad_keys[0]); i++)
			rc = set_bit(ops, fd, UI_SET_KEYBIT, pad_keys[i]);
		if (!rc) rc = setup_abs(ops, fd, NX2_ABS_X, NX2_ABS_STICK_MIN, NX2_ABS_STICK_MAX,
					NX2_ABS_STICK_FUZZ, NX2_ABS_STICK_FLAT);
		if (!rc) rc = setup_abs(ops, fd, NX2_ABS_Y, NX2_ABS_STICK_MIN, NX2_ABS_STICK_MAX,
					NX2_ABS_STICK_FUZZ, NX2_ABS_STICK_FLAT);
		if (!rc) rc = setup_abs(ops, fd, NX2_ABS_RX, NX2_ABS_STICK_MIN, NX2_ABS_STICK_MAX,
					NX2_ABS_STICK_FUZZ, NX2_ABS_STICK_FLAT);
		if (!rc) rc = setup_abs(ops, fd, NX2_ABS_RY, NX2_ABS_STICK_MIN, NX2_ABS_STICK_MAX,
					NX2_ABS_STICK_FUZZ, NX2_ABS_STICK_FLAT);
		if (!rc) rc = setup_abs(ops, fd, NX2_ABS_HAT0X, -1, 1, 0, 0);
		if (!rc) rc = setup_abs(ops, fd, NX2_ABS_HAT0Y, -1, 1, 0, 0);
	}

	if (!rc) {
		struct nx2_uinput_setup su;
		memset(&su, 0, sizeof(su));
		su.id.bustype = NX2_PINP_BUS_VIRTUAL;
		su.id.vendor = NX2_PINP_VENDOR_ID;
		su.id.product = product;
		su.id.version = NX2_PINP_VERSION;
		snprintf(su.name, sizeof(su.name), "%s", name);
		long r = ops->ioctl_ptr(ops->user, fd, UI_DEV_SETUP, &su);
		if (!r)
			r = ops->ioctl_val(ops->user, fd, UI_DEV_CREATE, 0);
		if (r < 0)
			rc = (int)r;
	}

	if (rc) {
		PINP_LOGE(16031, "uinput setup \"%s\" failed (%d)", name, rc);
		ops->close_uinput(ops->user, fd);
		return rc;
	}

	if (ops->find_node && node && nsize)
		ops->find_node(ops->user, name, node, nsize);
	PINP_LOGI(16032, "phone input device \"%s\" (%04x:%04x): %s", name,
		  (unsigned)NX2_PINP_VENDOR_ID, (unsigned)product,
		  (node && node[0]) ? node : "?");
	return fd;
}

int nx2_phone_input_open(struct nx2_phone_input *in, const struct nx2_phone_input_ops *ops)
{
	if (!in)
		return -EINVAL;
	memset(in, 0, sizeof(*in));
	for (int i = 0; i < NX2_PINP_DEV_COUNT; i++)
		in->fds[i] = -1;
	in->speed_level = 2;
	in->pad_mode = NX2_PAD_MODE_NAV;
	in->input_mode = NX2_INPUT_MODE_CONTROLLER;
	in->touch_cur_slot = -1;
	in->touch_next_tid = 1;

	if (!ops) {
#ifdef NX2_PINP_WITH_LKL
		ops = &k_lkl_ops;
#else
		return -ENOSYS;
#endif
	}
	if (!ops->open_uinput || !ops->ioctl_val || !ops->ioctl_ptr ||
	    !ops->write_ev || !ops->close_uinput)
		return -EINVAL;

	in->ops = ops;
	for (int i = 0; i < NX2_PINP_DEV_COUNT; i++) {
		int fd = create_device(ops, (enum nx2_pinp_dev)i, in->nodes[i], sizeof(in->nodes[i]));
		if (fd < 0) {
			for (int j = 0; j < i; j++) {
				if (in->fds[j] >= 0) {
					(void)ops->ioctl_val(ops->user, in->fds[j], UI_DEV_DESTROY, 0);
					(void)ops->close_uinput(ops->user, in->fds[j]);
					in->fds[j] = -1;
				}
				in->nodes[j][0] = '\0';
			}
			in->ops = NULL;
			return fd;
		}
		in->fds[i] = fd;
	}
	in->open_ok = 1;
	return 0;
}

const char *nx2_phone_input_node(const struct nx2_phone_input *in, enum nx2_pinp_dev dev)
{
	if (!in || !in->open_ok || dev >= NX2_PINP_DEV_COUNT)
		return "";
	return in->nodes[dev];
}

void nx2_phone_input_set_speed(struct nx2_phone_input *in, int level)
{
	if (!in)
		return;
	if (level < 0)
		level = 0;
	if (level >= SPEED_COUNT)
		level = SPEED_COUNT - 1;
	in->speed_level = level;
}

int nx2_phone_input_get_speed(const struct nx2_phone_input *in)
{
	return in ? in->speed_level : 2;
}

enum nx2_pad_mode nx2_phone_input_get_mode(const struct nx2_phone_input *in)
{
	return in ? in->pad_mode : NX2_PAD_MODE_NAV;
}

enum nx2_input_mode nx2_phone_input_get_input_mode(const struct nx2_phone_input *in)
{
	return in ? in->input_mode : NX2_INPUT_MODE_CONTROLLER;
}

static void push_ev(struct nx2_input_event *buf, size_t *n, size_t cap,
		    uint16_t type, uint16_t code, int32_t value)
{
	if (*n < cap) {
		buf[*n].sec = 0;
		buf[*n].usec = 0;
		buf[*n].type = type;
		buf[*n].code = code;
		buf[*n].value = value;
		(*n)++;
	}
}

int nx2_phone_input_key(struct nx2_phone_input *in, uint16_t linux_code, int down)
{
	if (!in || !in->open_ok)
		return -ENODEV;
	if (linux_code == 0 || linux_code >= NX2_KEY_MAX_TRACKED)
		return -EINVAL;
	int want = down ? 1 : 0;
	if (bit_test(in->kbd_held, linux_code) == want)
		return 0;
	struct nx2_input_event evs[2];
	size_t n = 0;
	push_ev(evs, &n, 2, NX2_EV_KEY, linux_code, want);
	push_ev(evs, &n, 2, NX2_EV_SYN, NX2_SYN_REPORT, 0);
	int rc = write_batch(in, NX2_PINP_DEV_KBD, evs, n);
	if (!rc)
		bit_set(in->kbd_held, linux_code, want);
	return rc;
}

int nx2_phone_input_hid_keyboard(struct nx2_phone_input *in, const uint64_t keys[4])
{
	if (!in || !in->open_ok)
		return -ENODEV;
	if (!keys)
		return -EINVAL;
	struct nx2_input_event evs[65];
	size_t n = 0;
	int last_rc = 0;

	/* Scan all valid USB HID keyboard usages including modifiers (0xe0..0xe7). */
	for (int u = 4; u < 232; u++) {
		int on = (int)((keys[u / 64] >> (u % 64)) & 1ULL);
		int was = (int)((in->hid_prev[u / 64] >> (u % 64)) & 1ULL);
		if (on == was)
			continue;
		uint16_t code = nx2_phone_hid_to_linux(u);
		if (!code)
			continue;
		if (bit_test(in->kbd_held, code) == on)
			continue;
		push_ev(evs, &n, 64, NX2_EV_KEY, code, on);
		bit_set(in->kbd_held, code, on);
		if (n == 64) {
			push_ev(evs, &n, 65, NX2_EV_SYN, NX2_SYN_REPORT, 0);
			int rc = write_batch(in, NX2_PINP_DEV_KBD, evs, n);
			if (rc)
				last_rc = rc;
			n = 0;
		}
	}
	if (n > 0) {
		push_ev(evs, &n, 65, NX2_EV_SYN, NX2_SYN_REPORT, 0);
		int rc = write_batch(in, NX2_PINP_DEV_KBD, evs, n);
		if (rc)
			last_rc = rc;
	}
	memcpy(in->hid_prev, keys, sizeof(in->hid_prev));
	return last_rc;
}

static int mouse_commit(struct nx2_phone_input *in, enum nx2_pinp_mouse_src src,
			int rel_x, int rel_y, int wheel_v, int wheel_h,
			uint32_t btn_mask, int update_buttons)
{
	if (!in || !in->open_ok)
		return -ENODEV;

	static const uint16_t btn_codes[5] = {
		NX2_BTN_LEFT, NX2_BTN_RIGHT, NX2_BTN_MIDDLE, NX2_BTN_SIDE, NX2_BTN_EXTRA
	};

	uint32_t target = in->mouse_sent;
	if (update_buttons) {
		in->mouse_held[src] = btn_mask & NX2_MOUSE_BTN_MASK;
		target = (in->mouse_held[NX2_PINP_SRC_MOUSE] |
			  in->mouse_held[NX2_PINP_SRC_PAD_CURSOR]) & NX2_MOUSE_BTN_MASK;
	}

	struct nx2_input_event evs[12];
	size_t n = 0;
	if (rel_x != 0)
		push_ev(evs, &n, 12, NX2_EV_REL, NX2_REL_X, rel_x);
	if (rel_y != 0)
		push_ev(evs, &n, 12, NX2_EV_REL, NX2_REL_Y, rel_y);
	if (wheel_v != 0)
		push_ev(evs, &n, 12, NX2_EV_REL, NX2_REL_WHEEL, wheel_v);
	if (wheel_h != 0)
		push_ev(evs, &n, 12, NX2_EV_REL, NX2_REL_HWHEEL, wheel_h);

	uint32_t changed = target ^ in->mouse_sent;
	for (unsigned i = 0; i < 5; i++) {
		if (changed & (1u << i))
			push_ev(evs, &n, 12, NX2_EV_KEY, btn_codes[i], (target & (1u << i)) ? 1 : 0);
	}
	if (!n)
		return 0;
	push_ev(evs, &n, 12, NX2_EV_SYN, NX2_SYN_REPORT, 0);
	int rc = write_batch(in, NX2_PINP_DEV_MOUSE, evs, n);
	if (!rc)
		in->mouse_sent = target;
	return rc;
}

int nx2_phone_input_mouse_rel(struct nx2_phone_input *in, int dx, int dy,
			      int wheel_v, int wheel_h, uint32_t btn_mask)
{
	if (!in || !in->open_ok)
		return -ENODEV;
	float mult = k_speed_mult[in->speed_level];
	int out_x = 0;
	int out_y = 0;
	if (dx != 0) {
		float fx = in->mouse_rem_x + (float)dx * mult;
		out_x = (int)fx;
		in->mouse_rem_x = fx - (float)out_x;
	}
	if (dy != 0) {
		float fy = in->mouse_rem_y + (float)dy * mult;
		out_y = (int)fy;
		in->mouse_rem_y = fy - (float)out_y;
	}
	return mouse_commit(in, NX2_PINP_SRC_MOUSE, out_x, out_y, wheel_v, wheel_h, btn_mask, 1);
}

static void pad_set_key(struct nx2_phone_input *in, struct nx2_input_event *evs,
			size_t *n, size_t cap, uint16_t code, int want)
{
	int w = want ? 1 : 0;
	if (bit_test(in->pad_held, code) == w)
		return;
	push_ev(evs, n, cap, NX2_EV_KEY, code, w);
	bit_set(in->pad_held, code, w);
}

static void pad_set_axis(struct nx2_phone_input *in, struct nx2_input_event *evs,
			 size_t *n, size_t cap, int idx, uint16_t code, int32_t val)
{
	if (in->pad_axis[idx] == val)
		return;
	push_ev(evs, n, cap, NX2_EV_ABS, code, val);
	in->pad_axis[idx] = val;
}

static int pad_release_outputs(struct nx2_phone_input *in)
{
	struct nx2_input_event evs[40];
	size_t n = 0;
	for (uint16_t k = 1; k < NX2_KEY_MAX_TRACKED; k++) {
		if (bit_test(in->pad_held, k)) {
			push_ev(evs, &n, 39, NX2_EV_KEY, k, 0);
			bit_set(in->pad_held, k, 0);
			if (n == 39) {
				push_ev(evs, &n, 40, NX2_EV_SYN, NX2_SYN_REPORT, 0);
				int rc = write_batch(in, NX2_PINP_DEV_PAD, evs, n);
				if (rc)
					return rc;
				n = 0;
			}
		}
	}
	static const uint16_t axis_codes[6] = {
		NX2_ABS_X, NX2_ABS_Y, NX2_ABS_RX, NX2_ABS_RY, NX2_ABS_HAT0X, NX2_ABS_HAT0Y
	};
	for (int i = 0; i < 6; i++)
		pad_set_axis(in, evs, &n, 39, i, axis_codes[i], 0);
	int rc = 0;
	if (n > 0) {
		push_ev(evs, &n, 40, NX2_EV_SYN, NX2_SYN_REPORT, 0);
		rc = write_batch(in, NX2_PINP_DEV_PAD, evs, n);
	}
	in->pad_chord_keys = 0;
	in->pad_cursor_rem_x = 0.0f;
	in->pad_cursor_rem_y = 0.0f;
	in->pad_scroll_rem_v = 0.0f;
	in->pad_scroll_rem_h = 0.0f;
	int mrc = mouse_commit(in, NX2_PINP_SRC_PAD_CURSOR, 0, 0, 0, 0, 0, 1);
	return rc ? rc : mrc;
}

int nx2_phone_input_set_mode(struct nx2_phone_input *in, enum nx2_pad_mode mode)
{
	if (!in || !in->open_ok)
		return -ENODEV;
	if (mode != NX2_PAD_MODE_NAV && mode != NX2_PAD_MODE_CURSOR)
		return -EINVAL;
	if (in->pad_mode == mode)
		return 0;
	int rc = pad_release_outputs(in);
	in->pad_mode = mode;
	in->stats.mode_switches++;
	PINP_LOGI(16033, "controller mode -> %s", mode == NX2_PAD_MODE_CURSOR ? "cursor" : "nav");
	return rc;
}

/* A stick is fixed to the panel, and to the right means what is to the right
 * there. Android counts from where the picture stands upright: in a portrait game, a
 * game in portrait, the pointer went up instead, and nobody could answer the
 * question whether it may send notifications. */
static void panel_to_display(const struct nx2_phone_input *in, int32_t *x, int32_t *y)
{
	for (int r = 0; r < in->rotation; r++) {
		const int32_t was = *x;
		*x = *y;
		*y = -was;
	}
}

/* Radial deadzone + gamma 2.2 velocity curve (40..900 px/s) for stick-as-mouse cursor. */
static void stick_to_cursor_delta(int32_t sx_raw, int32_t sy_raw, float dt_s,
				  float speed_mult, float *rem_x, float *rem_y,
				  int *out_x, int *out_y)
{
	*out_x = 0;
	*out_y = 0;
	if (dt_s <= 0.0f)
		return;
	if (dt_s > 0.1f)
		dt_s = 0.1f;
	float sx = (float)clamp_stick(sx_raw) / (float)NX2_ABS_STICK_MAX;
	float sy = (float)clamp_stick(sy_raw) / (float)NX2_ABS_STICK_MAX;
	float r = sqrtf(sx * sx + sy * sy);
	const float dead = 0.12f;
	if (r <= dead) {
		*rem_x = 0.0f;
		*rem_y = 0.0f;
		return;
	}
	float k = (r > 1.0f ? 1.0f : r - dead) / (1.0f - dead);
	if (k > 1.0f)
		k = 1.0f;
	float vel = speed_mult * (40.0f + (900.0f - 40.0f) * powf(k, 2.2f));
	float fx = *rem_x + (sx / r) * vel * dt_s;
	float fy = *rem_y + (sy / r) * vel * dt_s;
	*out_x = (int)fx;
	*out_y = (int)fy;
	*rem_x = fx - (float)(*out_x);
	*rem_y = fy - (float)(*out_y);
}

static void stick_to_scroll(int32_t raw, float dt_s, float *rem, int *out_step)
{
	*out_step = 0;
	if (dt_s <= 0.0f)
		return;
	if (dt_s > 0.1f)
		dt_s = 0.1f;
	float s = (float)clamp_stick(raw) / (float)NX2_ABS_STICK_MAX;
	float mag = fabsf(s);
	if (mag <= 0.25f) {
		*rem = 0.0f;
		return;
	}
	float norm = (mag - 0.25f) / 0.75f;
	float rate = (s > 0.0f ? 1.0f : -1.0f) * (2.0f + 10.0f * norm * norm);
	float acc = *rem + rate * dt_s;
	*out_step = (int)acc;
	*rem = acc - (float)(*out_step);
}

#define GESTURES (NX2_PAD_BTN_UP | NX2_PAD_BTN_DOWN | NX2_PAD_BTN_LEFT | NX2_PAD_BTN_RIGHT | NX2_PAD_BTN_Y)

static int32_t clamp_coord(int32_t v, int32_t max_v)
{
	if (v < 0)
		return 0;
	if (v > max_v)
		return max_v;
	return v;
}

static int32_t alloc_tracking_id(struct nx2_phone_input *in)
{
	int32_t tid = in->touch_next_tid++;
	if (in->touch_next_tid > 65535)
		in->touch_next_tid = 1;
	return tid;
}

static int touch_any_real_active(const struct nx2_phone_input *in)
{
	for (int s = 0; s < NX2_TOUCH_REAL_SLOTS; s++)
		if (in->touch_slot_active[s])
			return 1;
	return 0;
}

static int touch_any_active(const struct nx2_phone_input *in)
{
	for (int s = 0; s < NX2_TOUCH_SLOTS; s++)
		if (in->touch_slot_active[s])
			return 1;
	return 0;
}

static void touch_select_slot(struct nx2_phone_input *in, struct nx2_input_event *evs,
			      size_t *n, size_t cap, int slot)
{
	if (in->touch_cur_slot != slot) {
		push_ev(evs, n, cap, NX2_EV_ABS, NX2_ABS_MT_SLOT, slot);
		in->touch_cur_slot = slot;
	}
}

/* Emit one gesture contact on dedicated slot NX2_TOUCH_GESTURE_SLOT so real
 * touchscreen fingers (slots 0..8) and virtual game gestures never collide. */
static int contact(struct nx2_phone_input *in, int down, int x, int y)
{
	struct nx2_input_event evs[12];
	size_t n = 0;
	int cx = clamp_coord(x, 1279);
	int cy = clamp_coord(y, 719);
	const int slot = NX2_TOUCH_GESTURE_SLOT;
	const int was = in->touch_slot_active[slot];

	if (!down && !was) {
		in->finger = 0;
		return 0;
	}
	touch_select_slot(in, evs, &n, 11, slot);
	if (down) {
		if (!was)
			push_ev(evs, &n, 11, NX2_EV_ABS, NX2_ABS_MT_TRACKING_ID, alloc_tracking_id(in));
		push_ev(evs, &n, 11, NX2_EV_ABS, NX2_ABS_MT_POSITION_X, cx);
		push_ev(evs, &n, 11, NX2_EV_ABS, NX2_ABS_MT_POSITION_Y, cy);
		in->touch_slot_active[slot] = 1;
		in->touch_slot_x[slot] = cx;
		in->touch_slot_y[slot] = cy;
	} else {
		push_ev(evs, &n, 11, NX2_EV_ABS, NX2_ABS_MT_TRACKING_ID, -1);
		in->touch_slot_active[slot] = 0;
	}

	int any = touch_any_active(in);
	if (any != in->touch_btn_down) {
		push_ev(evs, &n, 11, NX2_EV_KEY, NX2_BTN_TOUCH, any);
		in->touch_btn_down = any;
	}
	if (down && !touch_any_real_active(in)) {
		push_ev(evs, &n, 11, NX2_EV_ABS, NX2_ABS_X, cx);
		push_ev(evs, &n, 11, NX2_EV_ABS, NX2_ABS_Y, cy);
	}
	push_ev(evs, &n, 12, NX2_EV_SYN, NX2_SYN_REPORT, 0);
	int rc = write_batch(in, NX2_PINP_DEV_TOUCH, evs, n);
	if (!rc)
		in->finger = down;
	return rc;
}

static int release_real_touches(struct nx2_phone_input *in)
{
	struct nx2_input_event evs[48];
	size_t n = 0;
	int changed = 0;
	for (int s = 0; s < NX2_TOUCH_REAL_SLOTS; s++) {
		if (!in->touch_slot_active[s])
			continue;
		touch_select_slot(in, evs, &n, 46, s);
		push_ev(evs, &n, 46, NX2_EV_ABS, NX2_ABS_MT_TRACKING_ID, -1);
		in->touch_slot_active[s] = 0;
		in->touch_slot_fid[s] = 0;
		changed = 1;
	}
	if (!changed)
		return 0;
	int any = touch_any_active(in);
	if (any != in->touch_btn_down) {
		push_ev(evs, &n, 47, NX2_EV_KEY, NX2_BTN_TOUCH, any);
		in->touch_btn_down = any;
	}
	push_ev(evs, &n, 48, NX2_EV_SYN, NX2_SYN_REPORT, 0);
	return write_batch(in, NX2_PINP_DEV_TOUCH, evs, n);
}

int nx2_phone_input_touch_frame(struct nx2_phone_input *in, const struct nx2_touch_point *pts, size_t count)
{
	if (!in || !in->open_ok)
		return -ENODEV;
	if (in->input_mode == NX2_INPUT_MODE_CONTROLLER)
		return release_real_touches(in);
	if (count > NX2_TOUCH_REAL_SLOTS)
		count = NX2_TOUCH_REAL_SLOTS;

	int seen[NX2_TOUCH_REAL_SLOTS];
	memset(seen, 0, sizeof(seen));
	int pt_slot[NX2_TOUCH_REAL_SLOTS];
	for (size_t i = 0; i < count; i++)
		pt_slot[i] = -1;

	/* Match existing fingers to their active slots first. */
	for (size_t i = 0; i < count; i++) {
		for (int s = 0; s < NX2_TOUCH_REAL_SLOTS; s++) {
			if (in->touch_slot_active[s] && !seen[s] &&
			    in->touch_slot_fid[s] == pts[i].finger_id) {
				seen[s] = 1;
				pt_slot[i] = s;
				break;
			}
		}
	}

	struct nx2_input_event evs[96];
	size_t n = 0;

	/* Release lifted fingers first so freed slots are available immediately. */
	for (int s = 0; s < NX2_TOUCH_REAL_SLOTS; s++) {
		if (in->touch_slot_active[s] && !seen[s]) {
			touch_select_slot(in, evs, &n, 90, s);
			push_ev(evs, &n, 90, NX2_EV_ABS, NX2_ABS_MT_TRACKING_ID, -1);
			in->touch_slot_active[s] = 0;
			in->touch_slot_fid[s] = 0;
		}
	}

	/* Assign free slots to new fingers and update moved fingers. */
	int primary_x = -1, primary_y = -1;
	int primary_moved = 0;
	for (size_t i = 0; i < count; i++) {
		int s = pt_slot[i];
		int is_new = 0;
		if (s < 0) {
			for (int k = 0; k < NX2_TOUCH_REAL_SLOTS; k++) {
				if (!in->touch_slot_active[k]) {
					s = k;
					is_new = 1;
					break;
				}
			}
		}
		if (s < 0)
			continue;
		int32_t cx = clamp_coord(pts[i].x, 1279);
		int32_t cy = clamp_coord(pts[i].y, 719);
		if (is_new || cx != in->touch_slot_x[s] || cy != in->touch_slot_y[s]) {
			touch_select_slot(in, evs, &n, 90, s);
			if (is_new) {
				push_ev(evs, &n, 90, NX2_EV_ABS, NX2_ABS_MT_TRACKING_ID, alloc_tracking_id(in));
				in->touch_slot_active[s] = 1;
				in->touch_slot_fid[s] = pts[i].finger_id;
			}
			if (is_new || cx != in->touch_slot_x[s]) {
				push_ev(evs, &n, 90, NX2_EV_ABS, NX2_ABS_MT_POSITION_X, cx);
				in->touch_slot_x[s] = cx;
			}
			if (is_new || cy != in->touch_slot_y[s]) {
				push_ev(evs, &n, 90, NX2_EV_ABS, NX2_ABS_MT_POSITION_Y, cy);
				in->touch_slot_y[s] = cy;
			}
			if (primary_x < 0) {
				primary_x = cx;
				primary_y = cy;
				primary_moved = 1;
			}
		} else if (primary_x < 0) {
			primary_x = cx;
			primary_y = cy;
		}
	}

	if (!n)
		return 0;

	int any = touch_any_active(in);
	if (any != in->touch_btn_down) {
		push_ev(evs, &n, 94, NX2_EV_KEY, NX2_BTN_TOUCH, any);
		in->touch_btn_down = any;
	}
	if (primary_moved && primary_x >= 0) {
		push_ev(evs, &n, 95, NX2_EV_ABS, NX2_ABS_X, primary_x);
		push_ev(evs, &n, 95, NX2_EV_ABS, NX2_ABS_Y, primary_y);
	}
	push_ev(evs, &n, 96, NX2_EV_SYN, NX2_SYN_REPORT, 0);
	return write_batch(in, NX2_PINP_DEV_TOUCH, evs, n);
}

int nx2_phone_input_set_input_mode(struct nx2_phone_input *in, enum nx2_input_mode mode)
{
	if (!in || !in->open_ok)
		return -ENODEV;
	if (mode != NX2_INPUT_MODE_CONTROLLER &&
	    mode != NX2_INPUT_MODE_TOUCH &&
	    mode != NX2_INPUT_MODE_BOTH)
		return -EINVAL;
	if (in->input_mode == mode)
		return 0;

	int first_err = 0;
	if (mode == NX2_INPUT_MODE_TOUCH) {
		/* Controller disabled: release all held pad keys, cursor buttons, and active gestures. */
		if (in->finger) {
			int rc = contact(in, 0, 0, 0);
			if (rc && !first_err) first_err = rc;
		}
		in->gesture = in->pending = in->step = 0;
		in->next_touch = 0;
		in->pad_prev_raw = 0;
		in->pad_alone = 0;
		in->pad_chord_active = 0;
		int prc = pad_release_outputs(in);
		if (prc && !first_err) first_err = prc;
	}
	if (mode == NX2_INPUT_MODE_CONTROLLER) {
		int trc = release_real_touches(in);
		if (trc && !first_err) first_err = trc;
	}
	in->input_mode = mode;
	in->emergency_unlocked = 0;
	PINP_LOGI(16034, "input mode -> %s",
		  mode == NX2_INPUT_MODE_TOUCH ? "touch" : mode == NX2_INPUT_MODE_BOTH ? "both" : "controller");
	return first_err;
}

int nx2_phone_input_game(struct nx2_phone_input *in, int active, int rotation)
{
	if (!in || !in->open_ok) return -ENODEV;
	if (in->game == active && in->rotation == rotation) return 0;
	if (in->finger) {
		int rc = contact(in, 0, 0, 0);
		if (rc) return rc;
	}
	in->gesture = in->pending = in->step = 0;
	in->next_touch = 0;
	in->game = active;
	in->rotation = rotation;
	/* A held game key must not turn into a launcher shortcut on exit. */
	in->pad_alone &= ~(NX2_PAD_BTN_X | NX2_PAD_BTN_Y | NX2_PAD_BTN_R);
	return 0;
}

/* Advance one SYN frame per deadline. Keep polling Plus, the sticks and
 * the display while a gesture is in progress. Buffer one quick follow-up. */
int nx2_phone_input_touch_tick(struct nx2_phone_input *in, uint64_t now)
{
	if (!in || !in->open_ok) return -ENODEV;
	if (in->input_mode == NX2_INPUT_MODE_TOUCH && !in->emergency_unlocked) return 0;
	if (!in->game || now < in->next_touch) return 0;
	if (!in->gesture) {
		if (!in->pending) return 0;
		in->gesture = in->pending;
		in->pending = 0;
		in->step = 0;
	}
	const uint32_t key = in->gesture;
	int i = in->step, tap = key == NX2_PAD_BTN_Y;
	int dx = (key == NX2_PAD_BTN_RIGHT) - (key == NX2_PAD_BTN_LEFT);
	int dy = (key == NX2_PAD_BTN_DOWN) - (key == NX2_PAD_BTN_UP);
	/* Invert InputReader's rotation from panel to display coordinates. */
	for (int r = 0; r < in->rotation; r++) {
		int tmp = dx;
		dx = -dy;
		dy = tmp;
	}
	int down = tap ? !(i & 1) : i <= 5;
	int rc = contact(in, down, 640 + dx * i * 48, 360 + dy * i * 48);
	if (rc) return rc;
	in->next_touch = now + (tap ? (down ? 40000000ULL : 72000000ULL) : 16000000ULL);
	if (++in->step == (tap ? 4 : 7)) in->gesture = 0;
	return 0;
}

int nx2_phone_input_pad(struct nx2_phone_input *in, const struct nx2_pad_frame *frame,
			uint64_t dt_ns)
{
	if (!in || !in->open_ok)
		return -ENODEV;
	if (!frame)
		return -EINVAL;
	if (in->input_mode == NX2_INPUT_MODE_TOUCH && !in->emergency_unlocked)
		return 0;

	uint32_t raw = frame->buttons;
	uint32_t prev = in->pad_prev_raw;
	uint32_t rising = raw & ~prev;
	int minus_now = (raw & NX2_PAD_BTN_MINUS) != 0;
	int minus_was = (prev & NX2_PAD_BTN_MINUS) != 0;
	in->pad_prev_raw = raw;
	/* what was pressed together with MINUS means nothing else when MINUS is let go first */
	in->pad_alone = (in->pad_alone & raw) | (minus_now ? 0u : rising);

	struct nx2_input_event evs[40];
	size_t n = 0;
	int rc = 0;

	/* MINUS + Y toggles NAV <-> CURSOR mode on rising edge. */
	if (minus_now && (rising & NX2_PAD_BTN_Y)) {
		in->pad_chord_active = 1;
		rc = nx2_phone_input_set_mode(in, in->pad_mode == NX2_PAD_MODE_NAV
					      ? NX2_PAD_MODE_CURSOR : NX2_PAD_MODE_NAV);
		return rc;
	}

	/* Docked system chords while MINUS is held (Home, Back, Overview, Volume, Power). */
	uint32_t chord_want = 0;
	if (minus_now) {
		if (raw & NX2_PAD_BTN_A)     chord_want |= CHORD_HOME;
		if (raw & NX2_PAD_BTN_B)     chord_want |= CHORD_BACK;
		if (raw & NX2_PAD_BTN_X)     chord_want |= CHORD_SWITCH;
		if (raw & NX2_PAD_BTN_UP)    chord_want |= CHORD_VOL_UP;
		if (raw & NX2_PAD_BTN_DOWN)  chord_want |= CHORD_VOL_DN;
		if (raw & NX2_PAD_BTN_LEFT)  chord_want |= CHORD_MUTE;
		if ((raw & NX2_PAD_BTN_RIGHT) && !turn_held)
			nx2_phone_turn();
		turn_held = !!(raw & NX2_PAD_BTN_RIGHT);
		if (raw & NX2_PAD_BTN_PLUS)  chord_want |= CHORD_POWER;
		if (chord_want)
			in->pad_chord_active = 1;
	}

	/* Emit system chord key transitions. */
	static const struct { uint32_t bit; uint16_t key; } chord_map[] = {
		{ CHORD_HOME,   NX2_KEY_HOMEPAGE },
		{ CHORD_BACK,   NX2_KEY_BACK },
		{ CHORD_SWITCH, NX2_KEY_APPSELECT },
		{ CHORD_VOL_UP, NX2_KEY_VOLUMEUP },
		{ CHORD_VOL_DN, NX2_KEY_VOLUMEDOWN },
		{ CHORD_MUTE,   NX2_KEY_MUTE },
		{ CHORD_POWER,  NX2_KEY_POWER },
		{ CHORD_ALL,    NX2_KEY_ALL_APPS },
	};
	const int cursor = in->pad_mode == NX2_PAD_MODE_CURSOR && !minus_now;
	for (size_t i = 0; i < sizeof(chord_map) / sizeof(chord_map[0]); i++) {
		int on = (chord_want & chord_map[i].bit) != 0;
		/* the HOME button in any mode, and in cursor mode: L back, R home, X all apps, Y the last ones */
		const uint32_t alone = chord_map[i].bit == CHORD_HOME   ? NX2_PAD_BTN_R
				     : chord_map[i].bit == CHORD_BACK   ? NX2_PAD_BTN_B
				     : chord_map[i].bit == CHORD_ALL    ? NX2_PAD_BTN_X
				     : chord_map[i].bit == CHORD_SWITCH ? NX2_PAD_BTN_Y : 0;
		if ((cursor && (!in->game || chord_map[i].bit == CHORD_BACK) && (in->pad_alone & alone)) || (chord_map[i].bit == CHORD_HOME && (raw & NX2_PAD_BTN_HOME)))
			on = 1;
		pad_set_key(in, evs, &n, 38, chord_map[i].key, on);
	}
	in->pad_chord_keys = chord_want;

	/* Plain MINUS tap (pressed and released without any chord) emits BTN_SELECT. */
	int emit_select_tap = (!minus_now && minus_was && !in->pad_chord_active);
	if (!minus_now)
		in->pad_chord_active = 0;

	/* Effective buttons masked out while MINUS chord modifier is held. */
	uint32_t eff = minus_now ? 0u : raw;
	if (in->game) {
		uint32_t pressed = eff & rising & GESTURES;
		if (pressed) in->pending = pressed & (0u - pressed);
		eff &= ~GESTURES;
	}

	/* D-Pad keys work in both modes so menus remain navigable even in cursor mode. */
	int d_up    = (eff & NX2_PAD_BTN_UP) != 0;
	int d_down  = (eff & NX2_PAD_BTN_DOWN) != 0;
	int d_left  = (eff & NX2_PAD_BTN_LEFT) != 0;
	int d_right = (eff & NX2_PAD_BTN_RIGHT) != 0;
	pad_set_key(in, evs, &n, 38, NX2_KEY_UP, d_up);
	pad_set_key(in, evs, &n, 38, NX2_KEY_DOWN, d_down);
	pad_set_key(in, evs, &n, 38, NX2_KEY_LEFT, d_left);
	pad_set_key(in, evs, &n, 38, NX2_KEY_RIGHT, d_right);

	int mrc = 0;
	if (in->pad_mode == NX2_PAD_MODE_NAV) {
		pad_set_key(in, evs, &n, 38, NX2_BTN_SOUTH,  (eff & NX2_PAD_BTN_A) != 0);
		pad_set_key(in, evs, &n, 38, NX2_BTN_EAST,   (eff & NX2_PAD_BTN_B) != 0);
		pad_set_key(in, evs, &n, 38, NX2_BTN_NORTH,  (eff & NX2_PAD_BTN_X) != 0);
		pad_set_key(in, evs, &n, 38, NX2_BTN_WEST,   (eff & NX2_PAD_BTN_Y) != 0);
		pad_set_key(in, evs, &n, 38, NX2_BTN_TL,     (eff & NX2_PAD_BTN_L) != 0);
		pad_set_key(in, evs, &n, 38, NX2_BTN_TR,     (eff & NX2_PAD_BTN_R) != 0);
		pad_set_key(in, evs, &n, 38, NX2_BTN_TL2,    (eff & NX2_PAD_BTN_ZL) != 0);
		pad_set_key(in, evs, &n, 38, NX2_BTN_TR2,    (eff & NX2_PAD_BTN_ZR) != 0);
		pad_set_key(in, evs, &n, 38, NX2_BTN_START,  (eff & NX2_PAD_BTN_PLUS) != 0);
		pad_set_key(in, evs, &n, 38, NX2_BTN_THUMBL, (eff & NX2_PAD_BTN_STICK_L) != 0);
		pad_set_key(in, evs, &n, 38, NX2_BTN_THUMBR, (eff & NX2_PAD_BTN_STICK_R) != 0);
		pad_set_key(in, evs, &n, 38, NX2_BTN_MODE,   (eff & NX2_PAD_BTN_HOME) != 0);

		int32_t hat_x = (d_right ? 1 : 0) - (d_left ? 1 : 0);
		int32_t hat_y = (d_down ? 1 : 0) - (d_up ? 1 : 0);
		pad_set_axis(in, evs, &n, 38, 0, NX2_ABS_X, clamp_stick(frame->lx));
		pad_set_axis(in, evs, &n, 38, 1, NX2_ABS_Y, clamp_stick(frame->ly));
		pad_set_axis(in, evs, &n, 38, 2, NX2_ABS_RX, clamp_stick(frame->rx));
		pad_set_axis(in, evs, &n, 38, 3, NX2_ABS_RY, clamp_stick(frame->ry));
		pad_set_axis(in, evs, &n, 38, 4, NX2_ABS_HAT0X, hat_x);
		pad_set_axis(in, evs, &n, 38, 5, NX2_ABS_HAT0Y, hat_y);
	} else {
		/* Cursor mode: left stick moves mouse, right stick scrolls, A/ZR=left, L=right. */
		float dt_s = (float)dt_ns * 1e-9f;
		int dx = 0, dy = 0, sv = 0, sh = 0;
		int32_t lx = clamp_stick(frame->lx), ly = clamp_stick(frame->ly);
		int32_t rx = clamp_stick(frame->rx), ry = clamp_stick(frame->ry);
		panel_to_display(in, &lx, &ly);
		panel_to_display(in, &rx, &ry);
		stick_to_cursor_delta(lx, ly, dt_s, k_speed_mult[in->speed_level],
				      &in->pad_cursor_rem_x, &in->pad_cursor_rem_y, &dx, &dy);
		/* Negate ry so pushing right stick UP scrolls content UP (positive REL_WHEEL). */
		stick_to_scroll(-ry, dt_s, &in->pad_scroll_rem_v, &sv);
		stick_to_scroll(rx, dt_s, &in->pad_scroll_rem_h, &sh);

		uint32_t mbtn = 0;
		if (eff & (NX2_PAD_BTN_A | NX2_PAD_BTN_ZR))
			mbtn |= NX2_MOUSE_BTN_LEFT;
		if (eff & NX2_PAD_BTN_L)
			mbtn |= NX2_MOUSE_BTN_RIGHT;
		mrc = mouse_commit(in, NX2_PINP_SRC_PAD_CURSOR, dx, dy, sv, sh, mbtn, 1);
	}

	if (n > 0) {
		push_ev(evs, &n, 40, NX2_EV_SYN, NX2_SYN_REPORT, 0);
		rc = write_batch(in, NX2_PINP_DEV_PAD, evs, n);
	}

	if (emit_select_tap && !rc) {
		struct nx2_input_event tap_down[2];
		struct nx2_input_event tap_up[2];
		size_t nd = 0, nu = 0;
		/* with the pointer it opens and closes the notifications and quick settings */
		const uint16_t tap = in->pad_mode == NX2_PAD_MODE_CURSOR ? NX2_KEY_NOTIFICATIONS : NX2_BTN_SELECT;
		push_ev(tap_down, &nd, 2, NX2_EV_KEY, tap, 1);
		push_ev(tap_down, &nd, 2, NX2_EV_SYN, NX2_SYN_REPORT, 0);
		push_ev(tap_up, &nu, 2, NX2_EV_KEY, tap, 0);
		push_ev(tap_up, &nu, 2, NX2_EV_SYN, NX2_SYN_REPORT, 0);
		rc = write_batch(in, NX2_PINP_DEV_PAD, tap_down, nd);
		if (!rc)
			rc = write_batch(in, NX2_PINP_DEV_PAD, tap_up, nu);
	}

	return rc ? rc : mrc;
}

struct nx2_pad_frame nx2_phone_pad_from_horizon(uint32_t buttons, int32_t lx, int32_t ly,
						int32_t rx, int32_t ry)
{
	/* Horizon sticks report +Y up; Linux evdev ABS_Y/ABS_RZ and REL_Y use +Y down. */
	struct nx2_pad_frame f;
	f.buttons = buttons;
	f.lx = clamp_stick(lx);
	f.ly = -clamp_stick(ly);
	f.rx = clamp_stick(rx);
	f.ry = -clamp_stick(ry);
	return f;
}

int nx2_phone_input_release_all(struct nx2_phone_input *in)
{
	if (!in || !in->open_ok)
		return -ENODEV;
	int first_err = nx2_phone_input_game(in, 0, 0);
	int trc = release_real_touches(in);
	if (trc && !first_err)
		first_err = trc;

	/* Release every held keyboard key. */
	struct nx2_input_event kevs[65];
	size_t kn = 0;
	for (uint16_t k = 1; k < NX2_KEY_MAX_TRACKED; k++) {
		if (!bit_test(in->kbd_held, k))
			continue;
		push_ev(kevs, &kn, 64, NX2_EV_KEY, k, 0);
		bit_set(in->kbd_held, k, 0);
		if (kn == 64) {
			push_ev(kevs, &kn, 65, NX2_EV_SYN, NX2_SYN_REPORT, 0);
			int rc = write_batch(in, NX2_PINP_DEV_KBD, kevs, kn);
			if (rc && !first_err)
				first_err = rc;
			kn = 0;
		}
	}
	if (kn > 0) {
		push_ev(kevs, &kn, 65, NX2_EV_SYN, NX2_SYN_REPORT, 0);
		int rc = write_batch(in, NX2_PINP_DEV_KBD, kevs, kn);
		if (rc && !first_err)
			first_err = rc;
	}
	memset(in->hid_prev, 0, sizeof(in->hid_prev));

	/* Release every held mouse button from all sources. */
	in->mouse_held[NX2_PINP_SRC_MOUSE] = 0;
	in->mouse_held[NX2_PINP_SRC_PAD_CURSOR] = 0;
	in->mouse_rem_x = 0.0f;
	in->mouse_rem_y = 0.0f;
	int mrc = mouse_commit(in, NX2_PINP_SRC_MOUSE, 0, 0, 0, 0, 0, 1);
	if (mrc && !first_err)
		first_err = mrc;

	/* Release all controller keys and center all axes. */
	in->pad_prev_raw = 0;
	in->pad_chord_active = 0;
	int prc = pad_release_outputs(in);
	if (prc && !first_err)
		first_err = prc;

	return first_err;
}

void nx2_phone_input_close(struct nx2_phone_input *in)
{
	if (!in)
		return;
	if (in->open_ok)
		(void)nx2_phone_input_release_all(in);
	if (in->ops) {
		for (int i = 0; i < NX2_PINP_DEV_COUNT; i++) {
			if (in->fds[i] >= 0) {
				(void)in->ops->ioctl_val(in->ops->user, in->fds[i], UI_DEV_DESTROY, 0);
				(void)in->ops->close_uinput(in->ops->user, in->fds[i]);
				in->fds[i] = -1;
			}
			in->nodes[i][0] = '\0';
		}
	}
	in->open_ok = 0;
	in->ops = NULL;
}

void nx2_phone_input_stats(const struct nx2_phone_input *in, struct nx2_phone_input_stats *out)
{
	if (!out)
		return;
	if (!in) {
		memset(out, 0, sizeof(*out));
		return;
	}
	*out = in->stats;
}

/* The thread that hands the controller on also waits for the phone's kernel now and then, and a button pressed and let
 * go meanwhile was never seen. Another one that waits for nothing looks too (stage/control.c), and what it saw counts. */
static volatile uint64_t pad_seen;
void nx2_phone_pad_seen(uint64_t buttons) { __atomic_fetch_or(&pad_seen, buttons, __ATOMIC_ACQ_REL); }

#ifdef NX2_SWITCH2
int nx2_phone_input_poll_horizon(struct nx2_phone_input *in, void *pad_state, uint64_t now_ns)
{
	if (!in || !in->open_ok)
		return -ENODEV;
	uint64_t dt_ns = (in->horizon_last_poll_ns && now_ns > in->horizon_last_poll_ns)
		       ? (now_ns - in->horizon_last_poll_ns) : 16666667ULL;
	in->horizon_last_poll_ns = now_ns;
	int first_err = 0;

	/* 1. USB Keyboard (HidKeyboardState). */
	HidKeyboardState ks;
	if (hidGetKeyboardStates(&ks, 1) >= 1) {
		uint64_t kbuf[4];
		memcpy(kbuf, ks.keys, sizeof(kbuf));
		uint64_t prev_ev = in->stats.kbd_events;
		int rc = nx2_phone_input_hid_keyboard(in, kbuf);
		if (rc && !first_err)
			first_err = rc;
		if (in->stats.kbd_events > prev_ev)
			nx2h_input_note_usb_kbd(1, (uint32_t)(in->stats.kbd_events - prev_ev));
	}

	/* 2. USB Mouse (HidMouseState, newest-first ring processed oldest-to-newest). */
	HidMouseState ms[16];
	size_t mn = hidGetMouseStates(ms, 16);
	if (mn > 0 && (ms[0].attributes & HidMouseAttribute_IsConnected)) {
		if (!in->horizon_mouse_seen || ms[0].sampling_number < in->horizon_mouse_seen) {
			mn = 1;
			in->horizon_mouse_seen = 0;
		}
		uint32_t mev = 0;
		for (size_t i = mn; i-- > 0;) {
			if (ms[i].sampling_number <= in->horizon_mouse_seen)
				continue;
			in->horizon_mouse_seen = ms[i].sampling_number;
			uint32_t b = 0;
			if (ms[i].buttons & HidMouseButton_Left)    b |= NX2_MOUSE_BTN_LEFT;
			if (ms[i].buttons & HidMouseButton_Right)   b |= NX2_MOUSE_BTN_RIGHT;
			if (ms[i].buttons & HidMouseButton_Middle)  b |= NX2_MOUSE_BTN_MIDDLE;
			if (ms[i].buttons & HidMouseButton_Back)    b |= NX2_MOUSE_BTN_BACK;
			if (ms[i].buttons & HidMouseButton_Forward) b |= NX2_MOUSE_BTN_FORWARD;
			in->horizon_mouse_btns = b;
			int rc = nx2_phone_input_mouse_rel(in, ms[i].delta_x, ms[i].delta_y,
							   ms[i].wheel_delta_y, ms[i].wheel_delta_x, b);
			if (rc && !first_err)
				first_err = rc;
			mev++;
		}
		if (mev)
			nx2h_input_note_usb_mouse(1, mev);
	} else if (in->horizon_mouse_btns) {
		in->horizon_mouse_btns = 0;
		int rc = nx2_phone_input_mouse_rel(in, 0, 0, 0, 0, 0);
		if (rc && !first_err)
			first_err = rc;
		nx2h_input_note_usb_mouse(0, 0);
	}

	/* 3. Switch 2 Touchscreen (multi-touch when Touch or Both mode is active). */
	if (in->input_mode != NX2_INPUT_MODE_CONTROLLER) {
		HidTouchScreenState ts;
		if (hidGetTouchScreenStates(&ts, 1) >= 1 && ts.count > 0) {
			size_t cnt = (size_t)ts.count;
			if (cnt > NX2_TOUCH_REAL_SLOTS)
				cnt = NX2_TOUCH_REAL_SLOTS;
			struct nx2_touch_point pts[NX2_TOUCH_REAL_SLOTS];
			for (size_t i = 0; i < cnt; i++) {
				pts[i].finger_id = ts.touches[i].finger_id;
				pts[i].x = (int32_t)ts.touches[i].x;
				pts[i].y = (int32_t)ts.touches[i].y;
			}
			int trc = nx2_phone_input_touch_frame(in, pts, cnt);
			if (trc && !first_err)
				first_err = trc;
			nx2h_input_note_touch((uint32_t)cnt);
		} else {
			int trc = nx2_phone_input_touch_frame(in, NULL, 0);
			if (trc && !first_err)
				first_err = trc;
		}
	}

	/* 4. Switch 2 Controller (Joy-Con / Pro Controller via libounce PadState). */
	if (pad_state) {
		PadState *pad = (PadState *)pad_state;
		padUpdate(pad);
		u64 hbtn = padGetButtons(pad) | __atomic_exchange_n(&pad_seen, 0, __ATOMIC_ACQ_REL);
		uint32_t pbtn = (uint32_t)(hbtn & 0xffffULL);
		const int docked = appletGetOperationMode() == AppletOperationMode_Console;
		/* Safety escape hatch: in Touch-only mode, holding Minus+L+R unlocks controller
		 * so the user can never be locked out even if the touchscreen stops responding. */
		const uint32_t unlock_mask = NX2_PAD_BTN_MINUS | NX2_PAD_BTN_L | NX2_PAD_BTN_R;
		int combo = (pbtn & unlock_mask) == unlock_mask;
		if (in->input_mode == NX2_INPUT_MODE_TOUCH && !in->emergency_unlocked &&
		    combo && !in->emergency_combo_held) {
			in->emergency_unlocked = 1;
			PINP_LOGI(16036, "input mode emergency unlock (Minus+L+R): controller re-enabled");
		}
		in->emergency_combo_held = combo;
		if (in->input_mode != NX2_INPUT_MODE_TOUCH || in->emergency_unlocked || docked) {
			HidAnalogStickState sl = padGetStickPos(pad, 0);
			HidAnalogStickState sr = padGetStickPos(pad, 1);
			struct nx2_pad_frame pf = nx2_phone_pad_from_horizon(pbtn, sl.x, sl.y, sr.x, sr.y);
			int saved_unlocked = in->emergency_unlocked;
			if (docked)
				in->emergency_unlocked = 1;
			int rc = nx2_phone_input_pad(in, &pf, dt_ns);
			in->emergency_unlocked = saved_unlocked;
			if (rc && !first_err)
				first_err = rc;
		}
	}

	return first_err;
}
#endif
