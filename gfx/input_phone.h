/* SPDX-License-Identifier: GPL-2.0-or-later
 * Virtual uinput devices (keyboard, mouse, controller) for docked phone input without a touchscreen.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_GFX_INPUT_PHONE_H_
#define NX2_GFX_INPUT_PHONE_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Virtual device identity: Nintendo vendor ID with private NX2Phone product IDs
 * matching /vendor/usr/idc/Vendor_057e_Product_201{1,2,3}.idc and keylayout/.kl. */
#define NX2_PINP_BUS_VIRTUAL    0x0006u
#define NX2_PINP_VENDOR_ID      0x057eu
#define NX2_PINP_PROD_KEYBOARD  0x2011u
#define NX2_PINP_PROD_MOUSE     0x2012u
#define NX2_PINP_PROD_TOUCH     0x2014u
#define NX2_PINP_NAME_TOUCH     "NX2Phone Touch"
#define NX2_BTN_TOUCH           330u
#define NX2_PINP_PROD_PAD       0x2013u
#define NX2_PINP_VERSION        0x0001u

#define NX2_PINP_NAME_KEYBOARD  "NX2Phone Keyboard"
#define NX2_PINP_NAME_MOUSE     "NX2Phone Mouse"
#define NX2_PINP_NAME_PAD       "NX2Phone Controller"

/* Linux input event types and codes used across the bridge and tests. */
#define NX2_EV_SYN              0x00u
#define NX2_EV_KEY              0x01u
#define NX2_EV_REL              0x02u
#define NX2_EV_ABS              0x03u

#define NX2_SYN_REPORT          0x00u

#define NX2_REL_X               0x00u
#define NX2_REL_Y               0x01u
#define NX2_REL_HWHEEL          0x06u
#define NX2_REL_WHEEL           0x08u

#define NX2_ABS_X               0x00u
#define NX2_ABS_Y               0x01u
#define NX2_ABS_RX              0x03u
#define NX2_ABS_RY              0x04u
#define NX2_ABS_HAT0X           0x10u
#define NX2_ABS_HAT0Y           0x11u
#define NX2_ABS_MT_SLOT         0x2fu
#define NX2_ABS_MT_POSITION_X   0x35u
#define NX2_ABS_MT_POSITION_Y   0x36u
#define NX2_ABS_MT_TRACKING_ID  0x39u

#define NX2_TOUCH_REAL_SLOTS    9
#define NX2_TOUCH_GESTURE_SLOT  9
#define NX2_TOUCH_SLOTS         10

#define NX2_ABS_STICK_MIN       (-32767)
#define NX2_ABS_STICK_MAX       32767
#define NX2_ABS_STICK_FLAT      4096
#define NX2_ABS_STICK_FUZZ      128

#define NX2_KEY_ESC             1u
#define NX2_KEY_ENTER           28u
#define NX2_KEY_UP              103u
#define NX2_KEY_LEFT            105u
#define NX2_KEY_RIGHT           106u
#define NX2_KEY_DOWN            108u
#define NX2_KEY_MUTE            113u
#define NX2_KEY_VOLUMEDOWN      114u
#define NX2_KEY_VOLUMEUP        115u
#define NX2_KEY_POWER           116u
#define NX2_KEY_MENU            139u
#define NX2_KEY_BACK            158u
#define NX2_KEY_HOMEPAGE        172u
#define NX2_KEY_ALL_APPS        204u   /* KEY_ALL_APPLICATIONS */
#define NX2_KEY_NOTIFICATIONS   444u   /* KEY_NOTIFICATION_CENTER */
#define NX2_KEY_SELECT          353u   /* Linux KEY_SELECT (0x161) -> DPAD_CENTER */
#define NX2_KEY_APPSELECT       580u
#define NX2_KEY_MAX_TRACKED     640u

#define NX2_BTN_LEFT            0x110u
#define NX2_BTN_RIGHT           0x111u
#define NX2_BTN_MIDDLE          0x112u
#define NX2_BTN_SIDE            0x113u
#define NX2_BTN_EXTRA           0x114u

#define NX2_BTN_SOUTH           0x130u
#define NX2_BTN_EAST            0x131u
#define NX2_BTN_NORTH           0x133u
#define NX2_BTN_WEST            0x134u
#define NX2_BTN_TL              0x136u
#define NX2_BTN_TR              0x137u
#define NX2_BTN_TL2             0x138u
#define NX2_BTN_TR2             0x139u
#define NX2_BTN_SELECT          0x13au
#define NX2_BTN_START           0x13bu
#define NX2_BTN_MODE            0x13cu
#define NX2_BTN_THUMBL          0x13du
#define NX2_BTN_THUMBR          0x13eu

/* Platform-independent controller button bits (matching HidNpadButton layout for bits 0..15). */
#define NX2_PAD_BTN_A           (1u << 0)
#define NX2_PAD_BTN_B           (1u << 1)
#define NX2_PAD_BTN_X           (1u << 2)
#define NX2_PAD_BTN_Y           (1u << 3)
#define NX2_PAD_BTN_STICK_L     (1u << 4)
#define NX2_PAD_BTN_STICK_R     (1u << 5)
#define NX2_PAD_BTN_L           (1u << 6)
#define NX2_PAD_BTN_R           (1u << 7)
#define NX2_PAD_BTN_ZL          (1u << 8)
#define NX2_PAD_BTN_ZR          (1u << 9)
#define NX2_PAD_BTN_PLUS        (1u << 10)
#define NX2_PAD_BTN_MINUS       (1u << 11)
#define NX2_PAD_BTN_LEFT        (1u << 12)
#define NX2_PAD_BTN_UP          (1u << 13)
#define NX2_PAD_BTN_RIGHT       (1u << 14)
#define NX2_PAD_BTN_DOWN        (1u << 15)
#define NX2_PAD_BTN_HOME        (1u << 16)

/* Mouse button bitmask (bits 0..4). */
#define NX2_MOUSE_BTN_LEFT      (1u << 0)
#define NX2_MOUSE_BTN_RIGHT     (1u << 1)
#define NX2_MOUSE_BTN_MIDDLE    (1u << 2)
#define NX2_MOUSE_BTN_BACK      (1u << 3)
#define NX2_MOUSE_BTN_FORWARD   (1u << 4)
#define NX2_MOUSE_BTN_MASK      0x1fu

enum nx2_pinp_dev {
	NX2_PINP_DEV_KBD = 0,
	NX2_PINP_DEV_MOUSE = 1,
	NX2_PINP_DEV_PAD = 2,
	NX2_PINP_DEV_TOUCH = 3,
	NX2_PINP_DEV_COUNT = 4
};

enum nx2_pad_mode {
	NX2_PAD_MODE_NAV = 0,     /* D-Pad + gamepad buttons + MINUS chords for system keys */
	NX2_PAD_MODE_CURSOR = 1   /* Left stick moves mouse cursor, A/B click, right stick scrolls */
};

enum nx2_input_mode {
	NX2_INPUT_MODE_CONTROLLER = 0, /* Controller active (default), real touchscreen ignored */
	NX2_INPUT_MODE_TOUCH      = 1, /* Real touchscreen active, controller suppressed */
	NX2_INPUT_MODE_BOTH       = 2  /* Both real touchscreen and controller active */
};

struct nx2_touch_point {
	uint32_t finger_id;
	int32_t x;
	int32_t y;
};

enum nx2_pinp_mouse_src {
	NX2_PINP_SRC_MOUSE = 0,
	NX2_PINP_SRC_PAD_CURSOR = 1,
	NX2_PINP_SRC_COUNT = 2
};

/* Binary ABI matching Linux uapi uinput/input structures on 64-bit little-endian guests. */
struct nx2_uinput_id {
	uint16_t bustype;
	uint16_t vendor;
	uint16_t product;
	uint16_t version;
};

struct nx2_uinput_setup {
	struct nx2_uinput_id id;
	char name[80];
	uint32_t ff_effects_max;
};

struct nx2_uinput_absinfo {
	int32_t value;
	int32_t minimum;
	int32_t maximum;
	int32_t fuzz;
	int32_t flat;
	int32_t resolution;
};

struct nx2_uinput_abs_setup {
	uint16_t code;
	uint16_t pad;
	struct nx2_uinput_absinfo absinfo;
};

struct nx2_input_event {
	int64_t sec;
	int64_t usec;
	uint16_t type;
	uint16_t code;
	int32_t value;
};

/* Pluggable low-level transport: NULL uses LKL /dev/uinput on sim/switch2;
 * host unit tests pass a recording backend to verify every ioctl and event. */
struct nx2_phone_input_ops {
	void *user;
	int (*open_uinput)(void *user);
	long (*ioctl_val)(void *user, int fd, unsigned long req, unsigned long val);
	long (*ioctl_ptr)(void *user, int fd, unsigned long req, const void *ptr);
	long (*write_ev)(void *user, int fd, const struct nx2_input_event *ev, size_t count);
	int (*close_uinput)(void *user, int fd);
	void (*find_node)(void *user, const char *name, char *node, size_t nsize);
};

struct nx2_pad_frame {
	uint32_t buttons;  /* NX2_PAD_BTN_* */
	int32_t lx;        /* -32767..32767, +right */
	int32_t ly;        /* -32767..32767, +down */
	int32_t rx;        /* -32767..32767, +right */
	int32_t ry;        /* -32767..32767, +down */
};

struct nx2_phone_input_stats {
	uint64_t kbd_events;
	uint64_t mouse_events;
	uint64_t pad_events, touch_events;
	uint64_t syn_reports;
	uint64_t write_errors;
	uint32_t mode_switches;
};

struct nx2_phone_input {
	int open_ok;
	int fds[NX2_PINP_DEV_COUNT];
	char nodes[NX2_PINP_DEV_COUNT][64];
	const struct nx2_phone_input_ops *ops;

	enum nx2_pad_mode pad_mode;
	enum nx2_input_mode input_mode;
	int speed_level;                /* 0..4, default 2 (1.0x) */

	/* Tracked states to emit only genuine transitions and release cleanly on close. */
	uint64_t kbd_held[(NX2_KEY_MAX_TRACKED + 63u) / 64u];
	uint64_t hid_prev[4];
	uint32_t mouse_held[NX2_PINP_SRC_COUNT];
	uint32_t mouse_sent;
	float mouse_rem_x;
	float mouse_rem_y;

	uint32_t pad_prev_raw;
	int game, rotation, finger, step;
	uint32_t gesture, pending;
	uint64_t next_touch;
	int touch_btn_down;
	int touch_slot_active[NX2_TOUCH_SLOTS];
	uint32_t touch_slot_fid[NX2_TOUCH_REAL_SLOTS];
	int32_t touch_slot_x[NX2_TOUCH_SLOTS];
	int32_t touch_slot_y[NX2_TOUCH_SLOTS];
	int32_t touch_cur_slot;
	int32_t touch_next_tid;
	int emergency_combo_held;
	int emergency_unlocked;
	uint32_t pad_alone;        /* pressed while MINUS was not held, and still down */
	uint32_t pad_chord_active;      /* 1 if a MINUS+X chord consumed this MINUS hold */
	uint32_t pad_chord_keys;        /* active system shortcut bitmask */
	uint64_t pad_held[(NX2_KEY_MAX_TRACKED + 63u) / 64u];
	int32_t pad_axis[6];            /* ABS_X, ABS_Y, ABS_Z, ABS_RZ, HAT0X, HAT0Y */
	float pad_cursor_rem_x;
	float pad_cursor_rem_y;
	float pad_scroll_rem_v;
	float pad_scroll_rem_h;

	uint64_t horizon_mouse_seen;
	uint32_t horizon_mouse_btns;
	uint64_t horizon_last_poll_ns;

	struct nx2_phone_input_stats stats;
};

/* USB HID usage (0x04..0xe7) -> Linux keycode (0 if unmapped). */
uint16_t nx2_phone_hid_to_linux(int usage);

/* Open all four virtual uinput devices. ops == NULL uses LKL /dev/uinput (sim/switch2).
 * Returns 0 on success or a negative errno on failure (leaving no partial devices open). */
int nx2_phone_input_open(struct nx2_phone_input *in, const struct nx2_phone_input_ops *ops);
void nx2_phone_turn(void);                  /* the user wants the picture turned on */
uint32_t nx2_phone_turns(void);             /* how often that was so far */

/* Release all held keys/buttons/axes and destroy all uinput devices. */
void nx2_phone_input_close(struct nx2_phone_input *in);

/* Return /dev/input/eventN path for dev, or "" if unknown/closed. */
const char *nx2_phone_input_node(const struct nx2_phone_input *in, enum nx2_pinp_dev dev);

/* Pointer speed level: 0 (0.5x) .. 4 (2.0x), default 2 (1.0x). */
void nx2_phone_input_set_speed(struct nx2_phone_input *in, int level);
int nx2_phone_input_get_speed(const struct nx2_phone_input *in);

/* Controller mode: NX2_PAD_MODE_NAV (default) or NX2_PAD_MODE_CURSOR.
 * Releases any held buttons/axes of the previous mode before switching. */
int nx2_phone_input_set_mode(struct nx2_phone_input *in, enum nx2_pad_mode mode);
enum nx2_pad_mode nx2_phone_input_get_mode(const struct nx2_phone_input *in);

/* Global input source mode: Controller only, Touch only, or Both.
 * Releases any outputs belonging to a source that becomes disabled. */
int nx2_phone_input_set_input_mode(struct nx2_phone_input *in, enum nx2_input_mode mode);
enum nx2_input_mode nx2_phone_input_get_input_mode(const struct nx2_phone_input *in);

/* Feed one real multi-touch frame (up to NX2_TOUCH_REAL_SLOTS fingers, 0..1279 x 0..719). */
int nx2_phone_input_touch_frame(struct nx2_phone_input *in, const struct nx2_touch_point *pts, size_t count);

/* Direct keyboard key transition (Linux keycode 1..639) + SYN_REPORT. */
int nx2_phone_input_key(struct nx2_phone_input *in, uint16_t linux_code, int down);

/* Feed a 256-bit USB HID keyboard bitmap (e.g. Horizon HidKeyboardState.keys). */
int nx2_phone_input_hid_keyboard(struct nx2_phone_input *in, const uint64_t keys[4]);

/* Feed relative mouse motion, scroll wheel, and button bitmask (NX2_MOUSE_BTN_*). */
int nx2_phone_input_mouse_rel(struct nx2_phone_input *in, int dx, int dy,
			      int wheel_v, int wheel_h, uint32_t btn_mask);

/* Feed one controller sample. dt_ns is elapsed time since the previous sample (used for
 * stick-as-mouse cursor movement and scroll repeat in NX2_PAD_MODE_CURSOR). */
int nx2_phone_input_pad(struct nx2_phone_input *in, const struct nx2_pad_frame *frame,
			uint64_t dt_ns);

/* Helper converting Horizon +Y-up stick axes to Linux +Y-down nx2_pad_frame. */
struct nx2_pad_frame nx2_phone_pad_from_horizon(uint32_t buttons, int32_t lx, int32_t ly,
						int32_t rx, int32_t ry);

/* Apply foreground state (rotation: Display.getRotation(), with or without a game), then advance any pending
 * gesture on each poll. */
int nx2_phone_input_game(struct nx2_phone_input *in, int active, int rotation);
int nx2_phone_input_touch_tick(struct nx2_phone_input *in, uint64_t now_ns);
/* Release all held keys, mouse buttons, controller buttons, and recenter all axes. */
int nx2_phone_input_release_all(struct nx2_phone_input *in);

/* Copy live counters. */
void nx2_phone_input_stats(const struct nx2_phone_input *in, struct nx2_phone_input_stats *out);

#ifdef NX2_SWITCH2
/* Poll Switch 2 Horizon HID (PadState + USB keyboard + USB mouse) once and inject events.
 * pad_state must point to an initialized libounce PadState (may be NULL to poll kbd/mouse only). */
int nx2_phone_input_poll_horizon(struct nx2_phone_input *in, void *pad_state, uint64_t now_ns);
void nx2_phone_pad_seen(uint64_t buttons);   /* from any thread */
#endif

#ifdef __cplusplus
}
#endif

#endif /* NX2_GFX_INPUT_PHONE_H_ */
