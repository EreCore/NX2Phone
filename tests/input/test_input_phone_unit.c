/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host unit tests for gfx/input_phone.c and guest/input/{idc,keylayout}.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "../../stage/control.h"
#include "input_phone.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UI_DEV_CREATE   0x5501UL
#define UI_DEV_DESTROY  0x5502UL
#define UI_DEV_SETUP    0x405c5503UL
#define UI_ABS_SETUP    0x401c5504UL
#define UI_SET_EVBIT    0x40045564UL
#define UI_SET_KEYBIT   0x40045565UL
#define UI_SET_RELBIT   0x40045566UL
#define UI_SET_PROPBIT  0x4004556eUL
#define UI_SET_ABSBIT   0x40045567UL

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

#define MAX_REC_FDS 16
#define MAX_REC_EVS 1024

struct rec_dev {
	int open;
	int created;
	int destroyed;
	struct nx2_uinput_setup setup;
	uint64_t ev_bits;
	uint64_t key_bits[12];
	uint64_t rel_bits;
	uint64_t abs_bits;
	struct nx2_uinput_absinfo abs_info[64];
	int abs_seen[64];
};

struct rec_ev {
	int fd;
	struct nx2_input_event ev;
};

struct rec_ctx {
	struct rec_dev devs[MAX_REC_FDS];
	int next_fd;
	int open_calls;
	int ioctl_calls;
	int fail_open_at;
	int fail_ioctl_at;
	int fail_write;
	struct rec_ev evs[MAX_REC_EVS];
	size_t n_evs;
};

static int bit_has(const uint64_t *arr, size_t nwords, unsigned bit)
{
	if (bit / 64u >= nwords)
		return 0;
	return (int)((arr[bit / 64u] >> (bit % 64u)) & 1ULL);
}

static void bit_put(uint64_t *arr, size_t nwords, unsigned bit)
{
	if (bit / 64u < nwords)
		arr[bit / 64u] |= 1ULL << (bit % 64u);
}

static int mock_open(void *user)
{
	struct rec_ctx *c = user;
	c->open_calls++;
	if (c->fail_open_at > 0 && c->open_calls == c->fail_open_at)
		return -ENODEV;
	CHECK(c->next_fd < MAX_REC_FDS);
	int fd = c->next_fd++;
	memset(&c->devs[fd], 0, sizeof(c->devs[fd]));
	c->devs[fd].open = 1;
	return fd;
}

static long mock_ioctl_val(void *user, int fd, unsigned long req, unsigned long val)
{
	struct rec_ctx *c = user;
	c->ioctl_calls++;
	CHECK(fd >= 0 && fd < c->next_fd && c->devs[fd].open);
	if (c->fail_ioctl_at > 0 && c->ioctl_calls == c->fail_ioctl_at)
		return -EINVAL;
	struct rec_dev *d = &c->devs[fd];
	switch (req) {
	case UI_SET_EVBIT:
		if (val < 64)
			d->ev_bits |= 1ULL << val;
		return 0;
	case UI_SET_KEYBIT:
		bit_put(d->key_bits, 12, (unsigned)val);
		return 0;
	case UI_SET_RELBIT:
		if (val < 64)
			d->rel_bits |= 1ULL << val;
		return 0;
	case UI_SET_PROPBIT:
		return val == 1 ? 0 : -EINVAL;
	case UI_SET_ABSBIT:
		if (val < 64)
			d->abs_bits |= 1ULL << val;
		return 0;
	case UI_DEV_CREATE:
		d->created = 1;
		return 0;
	case UI_DEV_DESTROY:
		d->destroyed = 1;
		return 0;
	default:
		return -ENOTTY;
	}
}

static long mock_ioctl_ptr(void *user, int fd, unsigned long req, const void *ptr)
{
	struct rec_ctx *c = user;
	c->ioctl_calls++;
	CHECK(fd >= 0 && fd < c->next_fd && c->devs[fd].open);
	if (c->fail_ioctl_at > 0 && c->ioctl_calls == c->fail_ioctl_at)
		return -EFAULT;
	struct rec_dev *d = &c->devs[fd];
	if (req == UI_DEV_SETUP) {
		memcpy(&d->setup, ptr, sizeof(d->setup));
		return 0;
	}
	if (req == UI_ABS_SETUP) {
		const struct nx2_uinput_abs_setup *as = ptr;
		CHECK(as->code < 64);
		d->abs_info[as->code] = as->absinfo;
		d->abs_seen[as->code] = 1;
		return 0;
	}
	return -ENOTTY;
}

static long mock_write(void *user, int fd, const struct nx2_input_event *ev, size_t count)
{
	struct rec_ctx *c = user;
	CHECK(fd >= 0 && fd < c->next_fd && c->devs[fd].open);
	if (c->fail_write)
		return -EIO;
	for (size_t i = 0; i < count; i++) {
		CHECK(c->n_evs < MAX_REC_EVS);
		c->evs[c->n_evs].fd = fd;
		c->evs[c->n_evs].ev = ev[i];
		c->n_evs++;
	}
	return (long)(count * sizeof(*ev));
}

static int mock_close(void *user, int fd)
{
	struct rec_ctx *c = user;
	CHECK(fd >= 0 && fd < c->next_fd && c->devs[fd].open);
	c->devs[fd].open = 0;
	return 0;
}

static void mock_find_node(void *user, const char *name, char *node, size_t nsize)
{
	(void)user;
	if (strcmp(name, NX2_PINP_NAME_KEYBOARD) == 0)
		snprintf(node, nsize, "/dev/input/event0");
	else if (strcmp(name, NX2_PINP_NAME_MOUSE) == 0)
		snprintf(node, nsize, "/dev/input/event1");
	else
		snprintf(node, nsize, "/dev/input/event2");
}

static struct nx2_phone_input_ops make_ops(struct rec_ctx *c)
{
	struct nx2_phone_input_ops ops = {
		.user = c,
		.open_uinput = mock_open,
		.ioctl_val = mock_ioctl_val,
		.ioctl_ptr = mock_ioctl_ptr,
		.write_ev = mock_write,
		.close_uinput = mock_close,
		.find_node = mock_find_node,
	};
	return ops;
}

static void clear_evs(struct rec_ctx *c)
{
	c->n_evs = 0;
}

static int count_ev(const struct rec_ctx *c, int fd, uint16_t type, uint16_t code, int32_t value)
{
	int found = 0;
	for (size_t i = 0; i < c->n_evs; i++) {
		if (c->evs[i].fd == fd &&
		    c->evs[i].ev.type == type &&
		    c->evs[i].ev.code == code &&
		    c->evs[i].ev.value == value)
			found++;
	}
	return found;
}

static int sum_rel(const struct rec_ctx *c, int fd, uint16_t code)
{
	int total = 0;
	for (size_t i = 0; i < c->n_evs; i++) {
		if (c->evs[i].fd == fd &&
		    c->evs[i].ev.type == NX2_EV_REL &&
		    c->evs[i].ev.code == code)
			total += c->evs[i].ev.value;
	}
	return total;
}

static void assert_all_batches_terminated_with_syn(const struct rec_ctx *c)
{
	if (c->n_evs == 0)
		return;
	const struct rec_ev *last = &c->evs[c->n_evs - 1];
	CHECK(last->ev.type == NX2_EV_SYN && last->ev.code == NX2_SYN_REPORT && last->ev.value == 0);
}

static void test_open_rollback_and_descriptors(void)
{
	struct nx2_phone_input in;
	/* On host, ops == NULL must cleanly report -ENOSYS. */
	CHECK(nx2_phone_input_open(&in, NULL) == -ENOSYS);
	CHECK(nx2_phone_input_open(NULL, NULL) == -EINVAL);

	/* Fail on 2nd open -> 1st device must be destroyed and closed cleanly. */
	struct rec_ctx c;
	memset(&c, 0, sizeof(c));
	c.fail_open_at = 2;
	struct nx2_phone_input_ops ops = make_ops(&c);
	CHECK(nx2_phone_input_open(&in, &ops) == -ENODEV);
	CHECK(c.devs[0].created == 1 && c.devs[0].destroyed == 1 && c.devs[0].open == 0);

	/* Fail mid-ioctl on 3rd device -> devices 0 and 1 destroyed & closed, fd 2 closed. */
	memset(&c, 0, sizeof(c));
	c.fail_ioctl_at = 270; /* Inside pad creation after kbd (~253) and mouse (~12). */
	CHECK(nx2_phone_input_open(&in, &ops) < 0);
	for (int i = 0; i < c.next_fd; i++)
		CHECK(c.devs[i].open == 0);
	CHECK(c.devs[0].destroyed == 1 && c.devs[1].destroyed == 1);

	/* Clean open -> inspect all 4 device setups and capability bitmasks. */
	memset(&c, 0, sizeof(c));
	CHECK(nx2_phone_input_open(&in, &ops) == 0);
	CHECK(strcmp(nx2_phone_input_node(&in, NX2_PINP_DEV_KBD), "/dev/input/event0") == 0);
	CHECK(strcmp(nx2_phone_input_node(&in, NX2_PINP_DEV_MOUSE), "/dev/input/event1") == 0);
	CHECK(strcmp(nx2_phone_input_node(&in, NX2_PINP_DEV_PAD), "/dev/input/event2") == 0);

	/* Keyboard: 057e:2011, EV_KEY only, KEY_Q + DPAD + KEY_APPSELECT, no touch/cursor. */
	CHECK(c.devs[0].setup.id.bustype == NX2_PINP_BUS_VIRTUAL);
	CHECK(c.devs[0].setup.id.vendor == NX2_PINP_VENDOR_ID);
	CHECK(c.devs[0].setup.id.product == NX2_PINP_PROD_KEYBOARD);
	CHECK(strcmp(c.devs[0].setup.name, NX2_PINP_NAME_KEYBOARD) == 0);
	CHECK(c.devs[0].ev_bits == (1ULL << NX2_EV_KEY));
	CHECK(bit_has(c.devs[0].key_bits, 12, 16)); /* KEY_Q -> ALPHAKEY */
	CHECK(bit_has(c.devs[0].key_bits, 12, NX2_KEY_SELECT));
	CHECK(bit_has(c.devs[0].key_bits, 12, NX2_KEY_APPSELECT));
	CHECK(!bit_has(c.devs[0].key_bits, 12, NX2_BTN_LEFT));

	/* Mouse: 057e:2012, EV_KEY + EV_REL ONLY (no EV_ABS / BTN_TOUCH -> EventHub CURSOR). */
	CHECK(c.devs[1].setup.id.product == NX2_PINP_PROD_MOUSE);
	CHECK(strcmp(c.devs[1].setup.name, NX2_PINP_NAME_MOUSE) == 0);
	CHECK(c.devs[1].ev_bits == ((1ULL << NX2_EV_KEY) | (1ULL << NX2_EV_REL)));
	CHECK((c.devs[1].rel_bits & (1ULL << NX2_REL_X)) != 0);
	CHECK((c.devs[1].rel_bits & (1ULL << NX2_REL_Y)) != 0);
	CHECK((c.devs[1].rel_bits & (1ULL << NX2_REL_WHEEL)) != 0);
	CHECK((c.devs[1].rel_bits & (1ULL << NX2_REL_HWHEEL)) != 0);
	CHECK(bit_has(c.devs[1].key_bits, 12, NX2_BTN_LEFT));
	CHECK(bit_has(c.devs[1].key_bits, 12, NX2_BTN_EXTRA));
	CHECK(c.devs[1].abs_bits == 0);

	/* Controller: 057e:2013, EV_KEY + EV_ABS, gamepad + DPAD + system keys + 6 axes. */
	CHECK(c.devs[2].setup.id.product == NX2_PINP_PROD_PAD);
	CHECK(strcmp(c.devs[2].setup.name, NX2_PINP_NAME_PAD) == 0);
	CHECK(c.devs[2].ev_bits == ((1ULL << NX2_EV_KEY) | (1ULL << NX2_EV_ABS)));
	CHECK(bit_has(c.devs[2].key_bits, 12, NX2_BTN_SOUTH));
	CHECK(bit_has(c.devs[2].key_bits, 12, NX2_BTN_THUMBR));
	CHECK(bit_has(c.devs[2].key_bits, 12, NX2_KEY_HOMEPAGE));
	CHECK(bit_has(c.devs[2].key_bits, 12, NX2_KEY_APPSELECT));
	CHECK(c.devs[2].abs_seen[NX2_ABS_X] && c.devs[2].abs_info[NX2_ABS_X].minimum == -32767 &&
	      c.devs[2].abs_info[NX2_ABS_X].maximum == 32767 &&
	      c.devs[2].abs_info[NX2_ABS_X].flat == 4096);
	CHECK(c.devs[2].abs_seen[NX2_ABS_RX] && c.devs[2].abs_seen[NX2_ABS_RY]);
	CHECK(c.devs[2].abs_seen[NX2_ABS_HAT0X] && c.devs[2].abs_info[NX2_ABS_HAT0X].minimum == -1 &&
	      c.devs[2].abs_info[NX2_ABS_HAT0X].maximum == 1);

	nx2_phone_input_close(&in);
	for (int i = 0; i < NX2_PINP_DEV_COUNT; i++)
		CHECK(c.devs[i].destroyed == 1 && c.devs[i].open == 0);
}

static void test_keyboard_and_hid_bitmap(void)
{
	struct rec_ctx c;
	memset(&c, 0, sizeof(c));
	struct nx2_phone_input_ops ops = make_ops(&c);
	struct nx2_phone_input in;
	CHECK(nx2_phone_input_open(&in, &ops) == 0);

	CHECK(nx2_phone_hid_to_linux(0x04) == 30); /* HID A -> KEY_A */
	CHECK(nx2_phone_hid_to_linux(0x14) == 16); /* HID Q -> KEY_Q */
	CHECK(nx2_phone_hid_to_linux(0x28) == 28); /* HID Enter -> KEY_ENTER */
	CHECK(nx2_phone_hid_to_linux(0xe1) == 42); /* HID LeftShift -> KEY_LEFTSHIFT */
	CHECK(nx2_phone_hid_to_linux(999) == 0);

	/* Direct key + duplicate suppression + invalid code check. */
	CHECK(nx2_phone_input_key(&in, 0, 1) == -EINVAL);
	CHECK(nx2_phone_input_key(&in, 16, 1) == 0);
	CHECK(nx2_phone_input_key(&in, 16, 1) == 0); /* duplicate ignored */
	CHECK(c.n_evs == 2);
	CHECK(count_ev(&c, 0, NX2_EV_KEY, 16, 1) == 1);
	assert_all_batches_terminated_with_syn(&c);

	/* HID bitmap: press A (0x04) + LeftShift (0xe1) together -> single SYN_REPORT. */
	clear_evs(&c);
	uint64_t bmp[4] = { 0, 0, 0, 0 };
	bmp[0x04 / 64] |= 1ULL << (0x04 % 64);
	bmp[0xe1 / 64] |= 1ULL << (0xe1 % 64);
	CHECK(nx2_phone_input_hid_keyboard(&in, bmp) == 0);
	CHECK(c.n_evs == 3);
	CHECK(count_ev(&c, 0, NX2_EV_KEY, 30, 1) == 1);
	CHECK(count_ev(&c, 0, NX2_EV_KEY, 42, 1) == 1);
	assert_all_batches_terminated_with_syn(&c);

	/* Release all via nx2_phone_input_release_all -> releases KEY_Q, KEY_A, KEY_LEFTSHIFT. */
	clear_evs(&c);
	CHECK(nx2_phone_input_release_all(&in) == 0);
	CHECK(count_ev(&c, 0, NX2_EV_KEY, 16, 0) == 1);
	CHECK(count_ev(&c, 0, NX2_EV_KEY, 30, 0) == 1);
	CHECK(count_ev(&c, 0, NX2_EV_KEY, 42, 0) == 1);
	assert_all_batches_terminated_with_syn(&c);

	nx2_phone_input_close(&in);
}

static void test_mouse_speed_scroll_and_arbitration(void)
{
	struct rec_ctx c;
	memset(&c, 0, sizeof(c));
	struct nx2_phone_input_ops ops = make_ops(&c);
	struct nx2_phone_input in;
	CHECK(nx2_phone_input_open(&in, &ops) == 0);

	/* Speed 0 = 0.5x: two dx=1 ticks accumulate into one REL_X=1. */
	nx2_phone_input_set_speed(&in, 0);
	CHECK(nx2_phone_input_get_speed(&in) == 0);
	CHECK(nx2_phone_input_mouse_rel(&in, 1, 0, 0, 0, 0) == 0);
	CHECK(c.n_evs == 0);
	CHECK(nx2_phone_input_mouse_rel(&in, 1, 0, 0, 0, 0) == 0);
	CHECK(c.n_evs == 2);
	CHECK(count_ev(&c, 1, NX2_EV_REL, NX2_REL_X, 1) == 1);
	assert_all_batches_terminated_with_syn(&c);

	/* Speed 4 = 2.0x + wheel + buttons. */
	clear_evs(&c);
	nx2_phone_input_set_speed(&in, 99); /* clamps to 4 */
	CHECK(nx2_phone_input_get_speed(&in) == 4);
	CHECK(nx2_phone_input_mouse_rel(&in, 5, -3, 2, -1,
					NX2_MOUSE_BTN_LEFT | NX2_MOUSE_BTN_RIGHT) == 0);
	CHECK(count_ev(&c, 1, NX2_EV_REL, NX2_REL_X, 10) == 1);
	CHECK(count_ev(&c, 1, NX2_EV_REL, NX2_REL_Y, -6) == 1);
	CHECK(count_ev(&c, 1, NX2_EV_REL, NX2_REL_WHEEL, 2) == 1);
	CHECK(count_ev(&c, 1, NX2_EV_REL, NX2_REL_HWHEEL, -1) == 1);
	CHECK(count_ev(&c, 1, NX2_EV_KEY, NX2_BTN_LEFT, 1) == 1);
	CHECK(count_ev(&c, 1, NX2_EV_KEY, NX2_BTN_RIGHT, 1) == 1);
	assert_all_batches_terminated_with_syn(&c);

	/* Button arbitration: USB mouse holds LEFT; pad cursor mode toggles & releases -> LEFT stays held! */
	CHECK(nx2_phone_input_set_mode(&in, NX2_PAD_MODE_CURSOR) == 0);
	clear_evs(&c);
	struct nx2_pad_frame pf = { .buttons = NX2_PAD_BTN_A };
	CHECK(nx2_phone_input_pad(&in, &pf, 16666667ULL) == 0);
	CHECK(count_ev(&c, 1, NX2_EV_KEY, NX2_BTN_LEFT, 1) == 0); /* already down */
	pf.buttons = 0;
	CHECK(nx2_phone_input_pad(&in, &pf, 16666667ULL) == 0);
	CHECK(count_ev(&c, 1, NX2_EV_KEY, NX2_BTN_LEFT, 0) == 0); /* still held by mouse */

	/* Releasing mouse buttons now emits LEFT=0 and RIGHT=0. */
	CHECK(nx2_phone_input_mouse_rel(&in, 0, 0, 0, 0, 0) == 0);
	CHECK(count_ev(&c, 1, NX2_EV_KEY, NX2_BTN_LEFT, 0) == 1);
	CHECK(count_ev(&c, 1, NX2_EV_KEY, NX2_BTN_RIGHT, 0) == 1);

	nx2_phone_input_close(&in);
}

static void test_controller_nav_chords_and_cursor_mode(void)
{
	struct rec_ctx c;
	memset(&c, 0, sizeof(c));
	struct nx2_phone_input_ops ops = make_ops(&c);
	struct nx2_phone_input in;
	CHECK(nx2_phone_input_open(&in, &ops) == 0);

	/* Horizon helper negates +Y up to Linux +Y down. */
	struct nx2_pad_frame hf = nx2_phone_pad_from_horizon(NX2_PAD_BTN_A | NX2_PAD_BTN_UP,
							     12000, 20000, -5000, -15000);
	CHECK(hf.lx == 12000 && hf.ly == -20000 && hf.rx == -5000 && hf.ry == 15000);
	CHECK(nx2_phone_input_pad(&in, &hf, 16666667ULL) == 0);
	CHECK(count_ev(&c, 2, NX2_EV_KEY, NX2_BTN_SOUTH, 1) == 1);
	CHECK(count_ev(&c, 2, NX2_EV_KEY, NX2_KEY_UP, 1) == 1);
	CHECK(count_ev(&c, 2, NX2_EV_ABS, NX2_ABS_X, 12000) == 1);
	CHECK(count_ev(&c, 2, NX2_EV_ABS, NX2_ABS_Y, -20000) == 1);
	CHECK(count_ev(&c, 2, NX2_EV_ABS, NX2_ABS_HAT0Y, -1) == 1);
	assert_all_batches_terminated_with_syn(&c);

	/* Release NAV frame. */
	struct nx2_pad_frame zero = { 0 };
	CHECK(nx2_phone_input_pad(&in, &zero, 16666667ULL) == 0);

	/* Docked chords while MINUS is held: HOME, BACK, APP_SWITCH, VOL_UP, VOL_DN, MUTE, POWER. */
	static const struct { uint32_t btn; uint16_t key; } chords[] = {
		{ NX2_PAD_BTN_A,    NX2_KEY_HOMEPAGE },
		{ NX2_PAD_BTN_B,    NX2_KEY_BACK },
		{ NX2_PAD_BTN_X,    NX2_KEY_APPSELECT },
		{ NX2_PAD_BTN_UP,   NX2_KEY_VOLUMEUP },
		{ NX2_PAD_BTN_DOWN, NX2_KEY_VOLUMEDOWN },
		{ NX2_PAD_BTN_LEFT, NX2_KEY_MUTE },
		{ NX2_PAD_BTN_PLUS, NX2_KEY_POWER },
	};
	for (size_t i = 0; i < sizeof(chords) / sizeof(chords[0]); i++) {
		clear_evs(&c);
		struct nx2_pad_frame m = { .buttons = NX2_PAD_BTN_MINUS };
		CHECK(nx2_phone_input_pad(&in, &m, 16666667ULL) == 0);
		m.buttons = NX2_PAD_BTN_MINUS | chords[i].btn;
		CHECK(nx2_phone_input_pad(&in, &m, 16666667ULL) == 0);
		CHECK(count_ev(&c, 2, NX2_EV_KEY, chords[i].key, 1) == 1);
		CHECK(count_ev(&c, 2, NX2_EV_KEY, NX2_BTN_SOUTH, 1) == 0);
		CHECK(count_ev(&c, 2, NX2_EV_KEY, NX2_KEY_UP, 1) == 0);
		CHECK(nx2_phone_input_pad(&in, &zero, 16666667ULL) == 0);
		CHECK(count_ev(&c, 2, NX2_EV_KEY, chords[i].key, 0) == 1);
		/* Consumed MINUS chord must NOT emit BTN_SELECT tap on release. */
		CHECK(count_ev(&c, 2, NX2_EV_KEY, NX2_BTN_SELECT, 1) == 0);
	}

	/* Plain MINUS tap without any chord emits BTN_SELECT down + up. */
	clear_evs(&c);
	struct nx2_pad_frame m_only = { .buttons = NX2_PAD_BTN_MINUS };
	CHECK(nx2_phone_input_pad(&in, &m_only, 16666667ULL) == 0);
	CHECK(c.n_evs == 0);
	CHECK(nx2_phone_input_pad(&in, &zero, 16666667ULL) == 0);
	CHECK(count_ev(&c, 2, NX2_EV_KEY, NX2_BTN_SELECT, 1) == 1);
	CHECK(count_ev(&c, 2, NX2_EV_KEY, NX2_BTN_SELECT, 0) == 1);

	/* MINUS + Y toggles NAV -> CURSOR mode and releases held NAV outputs. */
	struct nx2_pad_frame hold_a = { .buttons = NX2_PAD_BTN_A, .lx = 25000 };
	CHECK(nx2_phone_input_pad(&in, &hold_a, 16666667ULL) == 0);
	clear_evs(&c);
	struct nx2_pad_frame toggle = { .buttons = NX2_PAD_BTN_MINUS | NX2_PAD_BTN_Y };
	CHECK(nx2_phone_input_pad(&in, &toggle, 16666667ULL) == 0);
	CHECK(nx2_phone_input_get_mode(&in) == NX2_PAD_MODE_CURSOR);
	CHECK(count_ev(&c, 2, NX2_EV_KEY, NX2_BTN_SOUTH, 0) == 1);
	CHECK(count_ev(&c, 2, NX2_EV_ABS, NX2_ABS_X, 0) == 1);
	CHECK(nx2_phone_input_pad(&in, &zero, 16666667ULL) == 0);
	CHECK(count_ev(&c, 2, NX2_EV_KEY, NX2_BTN_SELECT, 1) == 0);

	/* X: all apps, Y: the last ones, no mouse button. */
	static const struct { uint32_t btn; uint16_t key; } alone[] = {
		{ NX2_PAD_BTN_X, NX2_KEY_ALL_APPS }, { NX2_PAD_BTN_Y, NX2_KEY_APPSELECT },
	};
	for (size_t i = 0; i < sizeof(alone) / sizeof(alone[0]); i++) {
		clear_evs(&c);
		struct nx2_pad_frame b = { .buttons = alone[i].btn };
		CHECK(nx2_phone_input_pad(&in, &b, 16666667ULL) == 0);
		CHECK(count_ev(&c, 2, NX2_EV_KEY, alone[i].key, 1) == 1);
		CHECK(nx2_phone_input_pad(&in, &zero, 16666667ULL) == 0);
		CHECK(count_ev(&c, 2, NX2_EV_KEY, alone[i].key, 0) == 1);
		CHECK(count_ev(&c, 1, NX2_EV_KEY, NX2_BTN_MIDDLE, 1) == 0 && c.n_evs == 4);
	}

	/* A chord whose MINUS is let go first: the other button means nothing. */
	clear_evs(&c);
	struct nx2_pad_frame chord_x = { .buttons = NX2_PAD_BTN_MINUS | NX2_PAD_BTN_X }, left_x = { .buttons = NX2_PAD_BTN_X };
	CHECK(nx2_phone_input_pad(&in, &chord_x, 16666667ULL) == 0);
	CHECK(count_ev(&c, 2, NX2_EV_KEY, NX2_KEY_APPSELECT, 1) == 1);
	CHECK(nx2_phone_input_pad(&in, &left_x, 16666667ULL) == 0);
	CHECK(nx2_phone_input_pad(&in, &zero, 16666667ULL) == 0);
	CHECK(count_ev(&c, 2, NX2_EV_KEY, NX2_KEY_APPSELECT, 0) == 1);
	CHECK(count_ev(&c, 2, NX2_EV_KEY, NX2_KEY_ALL_APPS, 1) == 0);

	/* Inside 12% deadzone: zero cursor motion. */
	clear_evs(&c);
	struct nx2_pad_frame dead = { .lx = 2000, .ly = -2000 };
	CHECK(nx2_phone_input_pad(&in, &dead, 50000000ULL) == 0);
	CHECK(sum_rel(&c, 1, NX2_REL_X) == 0 && sum_rel(&c, 1, NX2_REL_Y) == 0);

	/* Full stick deflection + right stick scroll up + A=left click + L=Back + R=Home. */
	clear_evs(&c);
	struct nx2_pad_frame cur = {
		.buttons = NX2_PAD_BTN_A | NX2_PAD_BTN_B | NX2_PAD_BTN_L | NX2_PAD_BTN_R,
		.lx = 32767, .ly = 0,
		.rx = 32767, .ry = -32767,
	};
	for (int step = 0; step < 5; step++)
		CHECK(nx2_phone_input_pad(&in, &cur, 50000000ULL) == 0);
	int total_dx = sum_rel(&c, 1, NX2_REL_X);
	int total_wv = sum_rel(&c, 1, NX2_REL_WHEEL);
	int total_wh = sum_rel(&c, 1, NX2_REL_HWHEEL);
	CHECK(total_dx > 150 && total_dx < 300); /* 900 px/s * 0.25 s = 225 px */
	CHECK(total_wv >= 2);
	CHECK(total_wh >= 2);
	CHECK(count_ev(&c, 1, NX2_EV_KEY, NX2_BTN_LEFT, 1) == 1);
	CHECK(count_ev(&c, 1, NX2_EV_KEY, NX2_BTN_RIGHT, 1) == 1);
	CHECK(count_ev(&c, 2, NX2_EV_KEY, NX2_KEY_BACK, 1) == 1);
	CHECK(count_ev(&c, 2, NX2_EV_KEY, NX2_KEY_HOMEPAGE, 1) == 1);

	/* Toggle back to NAV releases mouse BTN_LEFT and pad BACK/HOME. */
	clear_evs(&c);
	CHECK(nx2_phone_input_pad(&in, &toggle, 16666667ULL) == 0);
	CHECK(nx2_phone_input_get_mode(&in) == NX2_PAD_MODE_NAV);
	CHECK(count_ev(&c, 1, NX2_EV_KEY, NX2_BTN_LEFT, 0) == 1);
	CHECK(count_ev(&c, 2, NX2_EV_KEY, NX2_KEY_BACK, 0) == 1);
	CHECK(count_ev(&c, 2, NX2_EV_KEY, NX2_KEY_HOMEPAGE, 0) == 1);

	struct nx2_phone_input_stats st;
	nx2_phone_input_stats(&in, &st);
	CHECK(st.mode_switches == 2 && st.write_errors == 0 && st.syn_reports > 20);
	nx2_phone_input_close(&in);
}

/* the pointer goes where the stick points on the panel, however the picture stands, in a game or not */
static void test_pointer_turned(void)
{
	struct rec_ctx c = {0};
	struct nx2_phone_input_ops ops = make_ops(&c);
	struct nx2_phone_input in;
	CHECK(!nx2_phone_input_open(&in, &ops));
	CHECK(!nx2_phone_input_set_mode(&in, NX2_PAD_MODE_CURSOR));
	static const struct { int x, y; } want[4] = { { 1, 0 }, { 0, -1 }, { -1, 0 }, { 0, 1 } };
	for (int r = 0; r < 8; r++) {
		CHECK(!nx2_phone_input_game(&in, r > 3, r & 3));
		clear_evs(&c);
		const struct nx2_pad_frame f = { .lx = NX2_ABS_STICK_MAX };
		for (int i = 0; i < 30; i++)
			CHECK(!nx2_phone_input_pad(&in, &f, 8000000));
		int x = 0, y = 0;
		for (size_t j = 0; j < c.n_evs; j++) {
			x += c.evs[j].ev.type == NX2_EV_REL && c.evs[j].ev.code == NX2_REL_X ? c.evs[j].ev.value : 0;
			y += c.evs[j].ev.type == NX2_EV_REL && c.evs[j].ev.code == NX2_REL_Y ? c.evs[j].ev.value : 0;
		}
		CHECK((x > 100) - (x < -100) == want[r & 3].x && (y > 100) - (y < -100) == want[r & 3].y);
		CHECK(!x || !y);
	}
	nx2_phone_input_close(&in);
}

/* stage/control.h: Plus held for three seconds ends the phone, however often it is pressed for less,
 * and with Minus it never does */
static void test_game(void)
{
	struct rec_ctx c = {0};
	struct nx2_phone_input_ops ops = make_ops(&c);
	struct nx2_phone_input in;
	CHECK(!nx2_phone_input_open(&in, &ops));
	CHECK(!nx2_phone_input_set_mode(&in, NX2_PAD_MODE_CURSOR));
	const int t = NX2_PINP_DEV_TOUCH;
	CHECK(bit_has(c.devs[t].key_bits, 12, NX2_BTN_TOUCH));
	CHECK(c.devs[t].abs_info[NX2_ABS_X].maximum == 1279);
	CHECK(c.devs[t].abs_info[NX2_ABS_Y].maximum == 719);
	uint64_t now = 0;
	for (int r = 0; r < 4; r++) {
		CHECK(!nx2_phone_input_game(&in, 1, r));
		clear_evs(&c);
		struct nx2_pad_frame f = { .buttons = NX2_PAD_BTN_UP | NX2_PAD_BTN_R | NX2_PAD_BTN_X };
		for (int i = 0; i < 30; i++) {
			CHECK(!nx2_phone_input_pad(&in, &f, 8000000));
			CHECK(!nx2_phone_input_touch_tick(&in, now += 8000000));
		}
		CHECK(count_ev(&c, t, NX2_EV_KEY, NX2_BTN_TOUCH, 1) == 1);
		CHECK(count_ev(&c, t, NX2_EV_KEY, NX2_BTN_TOUCH, 0) == 1);
		int end[] = {120, 880, 600, 400};
		CHECK(count_ev(&c, t, NX2_EV_ABS, (r & 1) ? NX2_ABS_X : NX2_ABS_Y, end[r]) == 1);
		for (size_t j = 0; j < c.n_evs; j++) CHECK(c.evs[j].fd == t);
		f.buttons = NX2_PAD_BTN_Y;
		CHECK(!nx2_phone_input_pad(&in, &f, 8000000));
		for (int i = 0; i < 40; i++) CHECK(!nx2_phone_input_touch_tick(&in, now += 8000000));
		CHECK(count_ev(&c, t, NX2_EV_KEY, NX2_BTN_TOUCH, 1) == 3);
		CHECK(count_ev(&c, t, NX2_EV_KEY, NX2_BTN_TOUCH, 0) == 3);
		CHECK(!count_ev(&c, NX2_PINP_DEV_PAD, NX2_EV_KEY, NX2_KEY_APPSELECT, 1));
		f.buttons = NX2_PAD_BTN_LEFT;
		CHECK(!nx2_phone_input_pad(&in, &f, 8000000));
		CHECK(!nx2_phone_input_touch_tick(&in, now += 8000000));
		CHECK(in.finger);
		CHECK(!nx2_phone_input_game(&in, 0, 0));
		CHECK(!in.finger && !in.pending && !in.gesture);
	}
	nx2_phone_input_close(&in);
}

static void test_plus_leaves(void)
{
	const uint64_t ms = 1000000ULL;
	struct control_plus s = { 0 };
	int left = 0;
	for (uint64_t t = 5000; t < 5000 + 2900; t += 16)
		left |= control_leaves(&s, t * ms, 1, 0);
	for (uint64_t t = 7900; t < 12000; t += 16)   /* let go in between, again and again */
		left |= control_leaves(&s, t * ms, (t / 200) & 1, 0);
	left |= control_leaves(&s, 12000 * ms, 0, 0);
	CHECK(!left);
	CHECK(!control_leaves(&s, 13000 * ms, 1, 0) && !control_leaves(&s, 15990 * ms, 1, 0) && control_leaves(&s, 16000 * ms, 1, 0) == 1);
	s = (struct control_plus){ 0 };
	for (uint64_t t = 1000; t < 9000; t += 16)
		left |= control_leaves(&s, t * ms, 1, 1);
	CHECK(!left);
}

/* stage/control.h: the picture follows the console, but not while it lies flat, is shaken or only passes by */
static void test_side(void)
{
	const uint64_t ms = 1000000ULL;
	struct control_side s = { -1, -1, 0 };
	uint64_t t = 1000;
#define HELD(for_ms, x, y, z) ({ int r_ = 0; for (uint64_t e_ = t + (for_ms); t < e_; t += 60) r_ = control_side(&s, t * ms, x, y, z); r_; })
	CHECK(HELD(1000, 0.0f, 0.0f, -1.0f) == -1);
	CHECK(HELD(1000, 0.05f, -0.7f, -0.7f) == 0);
	CHECK(HELD(90, 0.95f, -0.1f, -0.2f) == 0);
	CHECK(HELD(120, 0.95f, -0.1f, -0.2f) == 3);
	CHECK(HELD(1000, 0.0f, 0.1f, -1.0f) == 3);
	CHECK(HELD(1000, -0.9f, -0.1f, -0.3f) == 1);
	CHECK(HELD(1000, -0.65f, -0.65f, -0.3f) == 1);
	CHECK(HELD(1000, 0.0f, -2.5f, 0.0f) == 1);
	CHECK(HELD(1000, 0.0f, 0.95f, -0.1f) == 2);
	CHECK(HELD(1000, 0.0f, -0.95f, -0.1f) == 0);
#undef HELD
}

static void verify_file_has(const char *path, const char *needle)
{
	FILE *f = fopen(path, "rb");
	CHECK(f != NULL);
	char buf[8192];
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = '\0';
	CHECK(strstr(buf, needle) != NULL);
}

static void test_guest_config_files(const char *dir)
{
	char p[512];
	snprintf(p, sizeof(p), "%s/idc/Vendor_057e_Product_2011.idc", dir);
	verify_file_has(p, "device.internal = 0");
	verify_file_has(p, "keyboard.layout = Vendor_057e_Product_2011");

	snprintf(p, sizeof(p), "%s/idc/Vendor_057e_Product_2012.idc", dir);
	verify_file_has(p, "device.internal = 0");
	verify_file_has(p, "cursor.mode = pointer");

	snprintf(p, sizeof(p), "%s/idc/Vendor_057e_Product_2013.idc", dir);
	verify_file_has(p, "device.internal = 0");
	verify_file_has(p, "keyboard.layout = Vendor_057e_Product_2013");

	snprintf(p, sizeof(p), "%s/keylayout/Vendor_057e_Product_2011.kl", dir);
	verify_file_has(p, "key 16    Q");
	verify_file_has(p, "key 158   BACK");
	verify_file_has(p, "key 172   HOME");
	verify_file_has(p, "key 580   APP_SWITCH");

	snprintf(p, sizeof(p), "%s/keylayout/Vendor_057e_Product_2013.kl", dir);
	verify_file_has(p, "key 0x130 BUTTON_A");
	verify_file_has(p, "key 0x131 BUTTON_B");
	verify_file_has(p, "key 158   BACK");
	verify_file_has(p, "key 172   HOME");
	verify_file_has(p, "key 580   APP_SWITCH");
	verify_file_has(p, "axis 0x00 X flat 4096");
	verify_file_has(p, "axis 0x10 HAT_X");
}

static void test_input_modes_and_multitouch(void)
{
	struct rec_ctx c = {0};
	struct nx2_phone_input_ops ops = make_ops(&c);
	struct nx2_phone_input in;
	CHECK(!nx2_phone_input_open(&in, &ops));
	CHECK(nx2_phone_input_get_input_mode(&in) == NX2_INPUT_MODE_CONTROLLER);

	const int t = NX2_PINP_DEV_TOUCH;
	CHECK(c.devs[t].abs_seen[NX2_ABS_MT_SLOT] && c.devs[t].abs_info[NX2_ABS_MT_SLOT].maximum == NX2_TOUCH_SLOTS - 1);
	CHECK(c.devs[t].abs_seen[NX2_ABS_MT_POSITION_X] && c.devs[t].abs_info[NX2_ABS_MT_POSITION_X].maximum == 1279);
	CHECK(c.devs[t].abs_seen[NX2_ABS_MT_POSITION_Y] && c.devs[t].abs_info[NX2_ABS_MT_POSITION_Y].maximum == 719);

	/* Controller-only mode: real touchscreen must be ignored. */
	clear_evs(&c);
	struct nx2_touch_point p2[2] = { { 10, 100, 200 }, { 20, 500, 300 } };
	CHECK(!nx2_phone_input_touch_frame(&in, p2, 2));
	CHECK(c.n_evs == 0);

	/* Hold a pad button, then switch to Touch-only -> pad button released, further pad ignored. */
	struct nx2_pad_frame hold_a = { .buttons = NX2_PAD_BTN_A };
	CHECK(!nx2_phone_input_pad(&in, &hold_a, 8000000));
	CHECK(count_ev(&c, NX2_PINP_DEV_PAD, NX2_EV_KEY, NX2_BTN_SOUTH, 1) == 1);
	clear_evs(&c);
	CHECK(!nx2_phone_input_set_input_mode(&in, NX2_INPUT_MODE_TOUCH));
	CHECK(count_ev(&c, NX2_PINP_DEV_PAD, NX2_EV_KEY, NX2_BTN_SOUTH, 0) == 1);
	clear_evs(&c);
	struct nx2_pad_frame hold_b = { .buttons = NX2_PAD_BTN_B };
	CHECK(!nx2_phone_input_pad(&in, &hold_b, 8000000));
	CHECK(c.n_evs == 0);

	/* In Touch-only mode, 2-finger multitouch works cleanly. */
	CHECK(!nx2_phone_input_touch_frame(&in, p2, 2));
	CHECK(count_ev(&c, t, NX2_EV_KEY, NX2_BTN_TOUCH, 1) == 1);
	CHECK(count_ev(&c, t, NX2_EV_ABS, NX2_ABS_MT_POSITION_X, 100) == 1);
	CHECK(count_ev(&c, t, NX2_EV_ABS, NX2_ABS_MT_POSITION_X, 500) == 1);
	assert_all_batches_terminated_with_syn(&c);

	/* Identical frame emits zero redundant events. */
	clear_evs(&c);
	CHECK(!nx2_phone_input_touch_frame(&in, p2, 2));
	CHECK(c.n_evs == 0);

	/* Lift first finger, move second -> BTN_TOUCH stays 1, slot 0 gets tracking_id -1. */
	struct nx2_touch_point p1 = { 20, 600, 350 };
	CHECK(!nx2_phone_input_touch_frame(&in, &p1, 1));
	CHECK(count_ev(&c, t, NX2_EV_ABS, NX2_ABS_MT_TRACKING_ID, -1) == 1);
	CHECK(count_ev(&c, t, NX2_EV_ABS, NX2_ABS_MT_POSITION_X, 600) == 1);
	CHECK(count_ev(&c, t, NX2_EV_KEY, NX2_BTN_TOUCH, 0) == 0);

	/* Switch to BOTH: touch stays live and controller works simultaneously. */
	clear_evs(&c);
	CHECK(!nx2_phone_input_set_input_mode(&in, NX2_INPUT_MODE_BOTH));
	CHECK(!nx2_phone_input_pad(&in, &hold_b, 8000000));
	CHECK(count_ev(&c, NX2_PINP_DEV_PAD, NX2_EV_KEY, NX2_BTN_EAST, 1) == 1);

	/* Switch back to CONTROLLER: active real finger is cleanly lifted. */
	clear_evs(&c);
	CHECK(!nx2_phone_input_set_input_mode(&in, NX2_INPUT_MODE_CONTROLLER));
	CHECK(count_ev(&c, t, NX2_EV_ABS, NX2_ABS_MT_TRACKING_ID, -1) == 1);
	CHECK(count_ev(&c, t, NX2_EV_KEY, NX2_BTN_TOUCH, 0) == 1);
	CHECK(nx2_phone_input_set_input_mode(&in, (enum nx2_input_mode)9) == -EINVAL);
	nx2_phone_input_close(&in);
}

int main(int argc, char **argv)
{
	test_open_rollback_and_descriptors();
	test_keyboard_and_hid_bitmap();
	test_mouse_speed_scroll_and_arbitration();
	test_controller_nav_chords_and_cursor_mode();
	test_game();
	test_pointer_turned();
	test_input_modes_and_multitouch();
	test_plus_leaves();
	test_side();
	if (argc >= 2)
		test_guest_config_files(argv[1]);
	printf("test_input_phone_unit: PASS\n");
	return 0;
}
