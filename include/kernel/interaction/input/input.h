/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Generic input device and event interfaces
 */

#ifndef _KERNEL_INPUT_H
#define _KERNEL_INPUT_H
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#ifdef __cplusplus
extern "C"{
#endif

#define EV_SYN 0x00
#define EV_KEY 0x01
#define EV_REL 0x02
#define EV_ABS 0x03
#define EV_MSC 0x04
#define EV_SW  0x05
#define EV_LED 0x11
#define EV_SND 0x12
#define EV_REP 0x14
#define EV_FF  0x15
#define EV_PWR 0x16
#define EV_FF_STATUS 0x17
#define EV_MAX 0x1f
#define EV_CNT (EV_MAX+1U)

#define SYN_REPORT  0
#define SYN_DROPPED 3

#define KEY_RESERVED   0
#define KEY_ESC        1
#define KEY_1          2
#define KEY_0          11
#define KEY_MINUS      12
#define KEY_EQUAL      13
#define KEY_BACKSPACE  14
#define KEY_Q          16
#define KEY_P          25
#define KEY_LEFTBRACE  26
#define KEY_RIGHTBRACE 27
#define KEY_A          30
#define KEY_L          38
#define KEY_SEMICOLON  39
#define KEY_APOSTROPHE 40
#define KEY_GRAVE      41
#define KEY_BACKSLASH  43
#define KEY_Z          44
#define KEY_M          50
#define KEY_COMMA      51
#define KEY_DOT        52
#define KEY_SLASH      53
#define KEY_ENTER      28
#define KEY_KPENTER    96
#define KEY_LEFTCTRL   29
#define KEY_LEFTSHIFT  42
#define KEY_RIGHTSHIFT 54
#define KEY_LEFTALT    56
#define KEY_SPACE      57
#define KEY_CAPSLOCK   58
#define KEY_NUMLOCK    69
#define KEY_SCROLLLOCK 70
#define KEY_KPMINUS    74
#define KEY_KPPLUS     78
#define KEY_RIGHTCTRL  97
#define KEY_RIGHTALT   100
#define KEY_LEFTMETA   125
#define KEY_RIGHTMETA  126
#define KEY_UP         103
#define KEY_LEFT       105
#define KEY_RIGHT      106
#define KEY_DOWN       108
#define KEY_HOME       102
#define KEY_INSERT     110
#define KEY_DELETE     111
#define KEY_PAUSE      119
#define KEY_SCALE      120
#define KEY_STOP       128
#define KEY_PROPS      130
#define KEY_UNDO       131
#define KEY_COPY       133
#define KEY_OPEN       134
#define KEY_PASTE      135
#define KEY_FIND       136
#define KEY_CUT        137
#define KEY_HELP       138
#define KEY_MENU       139
#define KEY_CALC       140
#define KEY_POWER      116
#define KEY_VOLUMEUP   115
#define KEY_VOLUMEDOWN 114
#define KEY_SLEEP      142
#define KEY_WAKEUP     143
#define KEY_WWW        150
#define KEY_COFFEE     152
#define KEY_FILE       144
#define KEY_MAIL       155
#define KEY_BOOKMARKS  156
#define KEY_BACK       158
#define KEY_FORWARD    159
#define KEY_EJECTCD    161
#define KEY_NEXTSONG   163
#define KEY_PLAYPAUSE  164
#define KEY_PREVIOUSSONG 165
#define KEY_STOPCD     166
#define KEY_RECORD     167
#define KEY_REWIND     168
#define KEY_PHONE      169
#define KEY_CONFIG     171
#define KEY_HOMEPAGE   172
#define KEY_REFRESH    173
#define KEY_EXIT       174
#define KEY_EDIT       176
#define KEY_SCROLLUP   177
#define KEY_SCROLLDOWN 178
#define KEY_NEW        181
#define KEY_REDO       182
#define KEY_ALL_APPLICATIONS 204
#define KEY_CLOSE      206
#define KEY_PLAY       207
#define KEY_FASTFORWARD 208
#define KEY_BASSBOOST  209
#define KEY_PRINT      210
#define KEY_CAMERA     212
#define KEY_CHAT       216
#define KEY_SEARCH     217
#define KEY_FINANCE    219
#define KEY_CANCEL     223
#define KEY_BRIGHTNESSDOWN 224
#define KEY_MICMUTE    248
#define KEY_BRIGHTNESSUP 225
#define KEY_SEND       231
#define KEY_REPLY      232
#define KEY_FORWARDMAIL 233
#define KEY_SAVE       234
#define KEY_DOCUMENTS  235
#define KEY_KBDILLUMTOGGLE 228
#define KEY_KBDILLUMDOWN 229
#define KEY_KBDILLUMUP 230
#define KEY_MUTE       113
#define KEY_UNKNOWN    240
#define KEY_VIDEO_NEXT 241
#define KEY_BRIGHTNESS_AUTO 244
#define KEY_SELECT     0x161
#define KEY_OK         0x160
#define KEY_GOTO       0x162
#define KEY_INFO       0x166
#define KEY_PROGRAM    0x16a
#define KEY_PVR        0x16e
#define KEY_SUBTITLE   0x172
#define KEY_FULL_SCREEN 0x174
#define KEY_KEYBOARD   0x176
#define KEY_ASPECT_RATIO 0x177
#define KEY_PC         0x178
#define KEY_TV         0x179
#define KEY_TV2        0x17a
#define KEY_VCR        0x17b
#define KEY_VCR2       0x17c
#define KEY_SAT        0x17d
#define KEY_CD         0x17f
#define KEY_TAPE       0x180
#define KEY_TUNER      0x182
#define KEY_PLAYER     0x183
#define KEY_DVD        0x185
#define KEY_AUDIO      0x188
#define KEY_VIDEO      0x189
#define KEY_MEMO       0x18c
#define KEY_CALENDAR   0x18d
#define KEY_RED        0x18e
#define KEY_GREEN      0x18f
#define KEY_YELLOW     0x190
#define KEY_BLUE       0x191
#define KEY_CHANNELUP  0x192
#define KEY_CHANNELDOWN 0x193
#define KEY_LAST       0x195
#define KEY_NEXT       0x197
#define KEY_RESTART    0x198
#define KEY_SLOW       0x199
#define KEY_SHUFFLE    0x19a
#define KEY_PREVIOUS   0x19c
#define KEY_VIDEOPHONE 0x1a0
#define KEY_GAMES      0x1a1
#define KEY_ZOOMIN     0x1a2
#define KEY_ZOOMOUT    0x1a3
#define KEY_ZOOMRESET  0x1a4
#define KEY_WORDPROCESSOR 0x1a5
#define KEY_EDITOR     0x1a6
#define KEY_SPREADSHEET 0x1a7
#define KEY_GRAPHICSEDITOR 0x1a8
#define KEY_PRESENTATION 0x1a9
#define KEY_DATABASE   0x1aa
#define KEY_NEWS       0x1ab
#define KEY_VOICEMAIL  0x1ac
#define KEY_ADDRESSBOOK 0x1ad
#define KEY_MESSENGER  0x1ae
#define KEY_BRIGHTNESS_TOGGLE 0x1af
#define KEY_SPELLCHECK 0x1b0
#define KEY_LOGOFF     0x1b1
#define KEY_MEDIA_REPEAT 0x1b7
#define KEY_IMAGES     0x1ba
#define KEY_BUTTONCONFIG 0x240
#define KEY_TASKMANAGER 0x241
#define KEY_JOURNAL    0x242
#define KEY_CONTROLPANEL 0x243
#define KEY_APPSELECT  0x244
#define KEY_SCREENSAVER 0x245
#define KEY_VOICECOMMAND 0x246
#define KEY_ASSISTANT  0x247
#define KEY_KBD_LAYOUT_NEXT 0x248
#define KEY_EMOJI_PICKER 0x249
#define KEY_DICTATE    0x24a
#define KEY_CAMERA_ACCESS_ENABLE 0x24b
#define KEY_CAMERA_ACCESS_DISABLE 0x24c
#define KEY_CAMERA_ACCESS_TOGGLE 0x24d
#define KEY_BRIGHTNESS_MIN 0x250
#define KEY_BRIGHTNESS_MAX 0x251
#define KEY_ACTION_ON_SELECTION 0x254
#define KEY_CONTEXTUAL_INSERT 0x255
#define KEY_CONTEXTUAL_QUERY 0x256
#define KEY_KBDINPUTASSIST_PREV 0x260
#define KEY_KBDINPUTASSIST_NEXT 0x261
#define KEY_KBDINPUTASSIST_PREVGROUP 0x262
#define KEY_KBDINPUTASSIST_NEXTGROUP 0x263
#define KEY_KBDINPUTASSIST_ACCEPT 0x264
#define KEY_KBDINPUTASSIST_CANCEL 0x265
#define KEY_MAX        0x2ff

#define BTN_MISC        0x100
#define BTN_JOYSTICK    0x120
#define BTN_GAMEPAD     0x130
#define BTN_SOUTH       0x130
#define BTN_EAST        0x131
#define BTN_C           0x132
#define BTN_NORTH       0x133
#define BTN_WEST        0x134
#define BTN_X           BTN_NORTH
#define BTN_Y           BTN_WEST
#define BTN_Z           0x135
#define BTN_TL          0x136
#define BTN_TR          0x137
#define BTN_TL2         0x138
#define BTN_TR2         0x139
#define BTN_SELECT      0x13a
#define BTN_START       0x13b
#define BTN_MODE        0x13c
#define BTN_THUMBL      0x13d
#define BTN_THUMBR      0x13e
#define BTN_TRIGGER_HAPPY 0x2c0
#define BTN_DPAD_UP     0x220
#define BTN_DPAD_DOWN   0x221
#define BTN_DPAD_LEFT   0x222
#define BTN_DPAD_RIGHT  0x223
#define BTN_LEFT        0x110
#define BTN_RIGHT       0x111
#define BTN_MIDDLE      0x112
#define BTN_SIDE        0x113
#define BTN_EXTRA       0x114
#define BTN_FORWARD     0x115
#define BTN_BACK        0x116
#define BTN_TASK        0x117
#define BTN_GAMEPAD     0x130
#define BTN_SOUTH       0x130
#define BTN_EAST        0x131
#define BTN_C           0x132
#define BTN_NORTH       0x133
#define BTN_WEST        0x134
#define BTN_Z           0x135
#define BTN_TL          0x136
#define BTN_TR          0x137
#define BTN_TL2         0x138
#define BTN_TR2         0x139
#define BTN_SELECT      0x13a
#define BTN_START       0x13b
#define BTN_MODE        0x13c
#define BTN_THUMBL      0x13d
#define BTN_THUMBR      0x13e
#define BTN_TOOL_PEN    0x140
#define BTN_TOOL_RUBBER 0x141
#define BTN_TOOL_FINGER 0x145
#define BTN_TOUCH       0x14a
#define BTN_STYLUS      0x14b
#define BTN_DPAD_UP     0x220
#define BTN_DPAD_DOWN   0x221
#define BTN_DPAD_LEFT   0x222
#define BTN_DPAD_RIGHT  0x223

#define REL_X      0x00
#define REL_Y      0x01
#define REL_DIAL   0x07
#define REL_WHEEL  0x08
#define REL_HWHEEL 0x06
#define REL_WHEEL_HI_RES  0x0b
#define REL_HWHEEL_HI_RES 0x0c
#define REL_MAX    0x0f

#define ABS_X              0x00
#define ABS_Y              0x01
#define ABS_Z              0x02
#define ABS_RX             0x03
#define ABS_RY             0x04
#define ABS_RZ             0x05
#define ABS_THROTTLE       0x06
#define ABS_RUDDER         0x07
#define ABS_WHEEL          0x08
#define ABS_GAS            0x09
#define ABS_BRAKE          0x0a
#define ABS_HAT0X          0x10
#define ABS_HAT0Y          0x11
#define ABS_PRESSURE       0x18
#define ABS_DISTANCE       0x19
#define ABS_TILT_X         0x1a
#define ABS_TILT_Y         0x1b
#define ABS_TOOL_WIDTH     0x1c
#define ABS_VOLUME         0x20
#define ABS_MISC           0x28
#define ABS_MT_SLOT        0x2f
#define ABS_MT_TOUCH_MAJOR 0x30
#define ABS_MT_TOUCH_MINOR 0x31
#define ABS_MT_ORIENTATION 0x34
#define ABS_MT_POSITION_X  0x35
#define ABS_MT_POSITION_Y  0x36
#define ABS_MT_TOOL_TYPE   0x37
#define ABS_MT_BLOB_ID     0x38
#define ABS_MT_TRACKING_ID 0x39
#define ABS_MT_PRESSURE    0x3a
#define ABS_MT_DISTANCE    0x3b
#define ABS_MT_TOOL_X      0x3c
#define ABS_MT_TOOL_Y      0x3d
#define ABS_MAX            0x3f

#define MT_TOOL_FINGER 0
#define MT_TOOL_PEN    1
#define MT_TOOL_PALM   2
#define MT_TOOL_DIAL   0x0a
#define MT_TOOL_MAX    0x0f

#define SW_LID    0x00
#define SW_TABLET_MODE 0x01
#define SW_DOCK   0x05
#define SW_FRONT_PROXIMITY 0x0b
#define SW_MACHINE_COVER 0x10
#define SW_MAX    0x11

#define MSC_SCAN 0x04
#define MSC_MAX  0x07

#define LED_NUML    0x00
#define LED_CAPSL   0x01
#define LED_SCROLLL 0x02
#define LED_MAX     0x0f

#define SND_MAX 0x07
#define REP_DELAY  0x00
#define REP_PERIOD 0x01
#define REP_MAX 0x01
#define FF_STATUS_STOPPED 0x00
#define FF_STATUS_PLAYING 0x01
#define FF_HAPTIC      0x4f
#define FF_RUMBLE      0x50
#define FF_PERIODIC    0x51
#define FF_CONSTANT    0x52
#define FF_SPRING      0x53
#define FF_FRICTION    0x54
#define FF_DAMPER      0x55
#define FF_INERTIA     0x56
#define FF_RAMP        0x57
#define FF_EFFECT_MIN  FF_HAPTIC
#define FF_EFFECT_MAX  FF_RAMP
#define FF_SQUARE      0x58
#define FF_TRIANGLE    0x59
#define FF_SINE        0x5a
#define FF_SAW_UP      0x5b
#define FF_SAW_DOWN    0x5c
#define FF_CUSTOM      0x5d
#define FF_WAVEFORM_MIN FF_SQUARE
#define FF_WAVEFORM_MAX FF_CUSTOM
#define FF_GAIN        0x60
#define FF_AUTOCENTER  0x61
#define FF_MAX_EFFECTS FF_GAIN
#define FF_MAX  0x7f

#define INPUT_PROP_POINTER  BIT(0)
#define INPUT_PROP_DIRECT   BIT(1)
#define INPUT_PROP_BUTTONPAD BIT(2)
#define INPUT_PROP_SEMI_MT  BIT(3)
#define INPUT_PROP_TOPBUTTONPAD BIT(4)
#define INPUT_PROP_POINTING_STICK BIT(5)
#define INPUT_PROP_ACCELEROMETER BIT(6)
#define INPUT_PROP_PRESSUREPAD BIT(7)

#define BUS_PCI     0x01
#define BUS_USB     0x03
#define BUS_BLUETOOTH 0x05
#define BUS_VIRTUAL 0x06
#define BUS_I2C     0x18
#define BUS_HOST    0x19
#define BUS_SPI     0x1c

#define INPUT_EVENT_QUEUE_LEN 128
#define INPUT_BITMAP_WORDS(max) (((max)+64U)/64U)
#define INPUT_MT_MAX_SLOTS 32U
#define INPUT_MT_VALUE_MIN ABS_MT_TOUCH_MAJOR
#define INPUT_MT_VALUE_MAX ABS_MT_TOOL_Y
#define INPUT_MT_VALUE_COUNT (INPUT_MT_VALUE_MAX-INPUT_MT_VALUE_MIN+1U)

#define INPUT_MT_POINTER     BIT(0)
#define INPUT_MT_DIRECT      BIT(1)
#define INPUT_MT_DROP_UNUSED BIT(2)

typedef struct input_dev input_dev;
typedef struct input_gamepad_axis input_gamepad_axis;
typedef struct input_gamepad_layout input_gamepad_layout;
struct input_endpoint;
typedef struct input_handler input_handler;
typedef struct input_id input_id;
typedef struct input_absinfo input_absinfo;
typedef struct input_keymap_entry input_keymap_entry;
typedef struct input_ff_trigger input_ff_trigger;
typedef struct input_ff_replay input_ff_replay;
typedef struct input_ff_envelope input_ff_envelope;
typedef struct input_ff_constant_effect input_ff_constant_effect;
typedef struct input_ff_ramp_effect input_ff_ramp_effect;
typedef struct input_ff_condition_effect input_ff_condition_effect;
typedef struct input_ff_periodic_effect input_ff_periodic_effect;
typedef struct input_ff_rumble_effect input_ff_rumble_effect;
typedef struct input_ff_haptic_effect input_ff_haptic_effect;
typedef struct input_ff_effect input_ff_effect;
typedef struct input_ff_device input_ff_device;
typedef struct input_event_data input_event_data;
typedef enum input_device_kind input_device_kind;
typedef enum input_ime_role input_ime_role;
typedef struct touchscreen_properties touchscreen_properties;
struct device;

enum input_device_kind{
	INPUT_DEVICE_GENERIC,
	INPUT_DEVICE_KEYBOARD,
	INPUT_DEVICE_MOUSE,
	INPUT_DEVICE_TOUCHPAD,
	INPUT_DEVICE_TOUCHSCREEN,
	INPUT_DEVICE_TABLET,
	INPUT_DEVICE_BUTTONS,
	INPUT_DEVICE_REMOTE_CONTROL,
	/* Buttons and sticks for play: a key source whose axes never drive a pointer. */
	INPUT_DEVICE_GAMEPAD,
};

/* Roles used by the desktop input-method selector. */
enum input_ime_role{
	INPUT_IME_ROLE_PHYSICAL,
	INPUT_IME_ROLE_TOUCH,
	INPUT_IME_ROLE_POINTER,
	INPUT_IME_ROLE_REMOTE,
	INPUT_IME_ROLE_CONTROLLER,
	INPUT_IME_ROLE_COUNT,
};

#define INPUT_IME_ROLE_BIT(_role) BIT(_role)
#define INPUT_IME_ROLE_MASK \
	((1U<<INPUT_IME_ROLE_COUNT)-1U)

struct input_id{
	uint16_t bustype;
	uint16_t vendor;
	uint16_t product;
	uint16_t version;
};

struct input_absinfo{
	int32_t value;
	int32_t minimum;
	int32_t maximum;
	int32_t fuzz;
	int32_t flat;
	int32_t resolution;
};

struct input_keymap_entry{
	uint8_t flags;
	uint8_t len;
	uint16_t index;
	uint32_t keycode;
	uint8_t scancode[32];
};

#define INPUT_KEYMAP_BY_INDEX BIT(0)

struct input_ff_trigger{
	uint16_t button;
	uint16_t interval;
};

struct input_ff_replay{
	uint16_t length;
	uint16_t delay;
};

struct input_ff_envelope{
	uint16_t attack_length;
	uint16_t attack_level;
	uint16_t fade_length;
	uint16_t fade_level;
};

struct input_ff_constant_effect{
	int16_t level;
	input_ff_envelope envelope;
};

struct input_ff_ramp_effect{
	int16_t start_level;
	int16_t end_level;
	input_ff_envelope envelope;
};

struct input_ff_condition_effect{
	uint16_t right_saturation;
	uint16_t left_saturation;
	int16_t right_coeff;
	int16_t left_coeff;
	uint16_t deadband;
	int16_t center;
};

struct input_ff_periodic_effect{
	uint16_t waveform;
	uint16_t period;
	int16_t magnitude;
	int16_t offset;
	uint16_t phase;
	input_ff_envelope envelope;
	uint32_t custom_len;
	int16_t*custom_data;
};

struct input_ff_rumble_effect{
	uint16_t strong_magnitude;
	uint16_t weak_magnitude;
};

struct input_ff_haptic_effect{
	uint16_t hid_usage;
	uint16_t vendor_id;
	uint8_t vendor_waveform_page;
	uint16_t intensity;
	uint16_t repeat_count;
	uint16_t retrigger_period;
};

struct input_ff_effect{
	uint16_t type;
	int16_t id;
	uint16_t direction;
	input_ff_trigger trigger;
	input_ff_replay replay;
	union{
		input_ff_constant_effect constant;
		input_ff_ramp_effect ramp;
		input_ff_periodic_effect periodic;
		input_ff_condition_effect condition[2];
		input_ff_rumble_effect rumble;
		input_ff_haptic_effect haptic;
	}u;
};

typedef int(*input_get_keycode_fn)(input_dev*dev,input_keymap_entry*entry);
typedef int(*input_set_keycode_fn)(input_dev*dev,const input_keymap_entry*entry,unsigned*old_keycode);
typedef int(*input_ff_upload_fn)(input_dev*dev,input_ff_effect*effect,const input_ff_effect*old_effect);
typedef int(*input_ff_erase_fn)(input_dev*dev,unsigned effect_id);
typedef int(*input_ff_playback_fn)(input_dev*dev,unsigned effect_id,int value);
typedef void(*input_ff_gain_fn)(input_dev*dev,uint16_t value);
typedef void(*input_ff_destroy_fn)(input_ff_device*ff);

struct input_ff_device{
	mutex lock;
	void*private;
	input_ff_effect*effects;
	void**owners;
	uint64_t ffbit[INPUT_BITMAP_WORDS(FF_MAX)];
	unsigned max_effects;
	input_ff_upload_fn upload;
	input_ff_erase_fn erase;
	input_ff_playback_fn playback;
	input_ff_gain_fn set_gain;
	input_ff_gain_fn set_autocenter;
	input_ff_destroy_fn destroy;
};

struct input_event_data{
	uint64_t timestamp_ms;
	uint64_t sequence;
	uint16_t type;
	uint16_t code;
	int value;
	int32_t minimum;
	int32_t maximum;
	bool synthetic;
};

struct touchscreen_properties{
	uint32_t max_x;
	uint32_t max_y;
	bool invert_x;
	bool invert_y;
	bool swap_x_y;
};

/* Grab edges waiting for their grab_changed callbacks (see input_handler). */
#define INPUT_GRAB_EDGES 8U
typedef struct input_grab_edge{
	uint64_t seq;
	bool grabbed;
}input_grab_edge;

/*
 * A gamepad protocol's own description of its axes (uart-gamepad-mcu section
 * 7): which word is which control, whether pressing makes it fall, and the
 * stick sign once measured. A protocol driver states its protocol, as a HID
 * driver states its report descriptor. The bus shows it as GamepadLayout, 0400.
 */
enum input_gamepad_role{
	INPUT_GAMEPAD_LEFT_X,INPUT_GAMEPAD_LEFT_Y,INPUT_GAMEPAD_RIGHT_X,INPUT_GAMEPAD_RIGHT_Y,
	INPUT_GAMEPAD_L2,INPUT_GAMEPAD_R2,
};
enum input_gamepad_pressing{INPUT_GAMEPAD_PRESSING_NONE,INPUT_GAMEPAD_PRESSING_DECREASES};
enum input_gamepad_sign{INPUT_GAMEPAD_SIGN_UNKNOWN,INPUT_GAMEPAD_SIGN_POSITIVE,INPUT_GAMEPAD_SIGN_NEGATIVE};
struct input_gamepad_axis{
	uint16_t code;
	uint8_t role,pressing,sign;
};
struct input_gamepad_layout{
	const char*protocol;
	unsigned axis_count;
	const input_gamepad_axis*axes;
};

struct input_dev{
	const char*name;
	const char*phys;
	const char*uniq;
	struct device*dev;
	void*driver_data;
	void*evdev_data;
	/* Zero keeps the evdev default; nonzero is the requested node mode. */
	uint32_t evdev_mode;
	struct input_endpoint*endpoint;
	/* An injector's own touch device, made through CreateVirtual. */
	bool virtual_touch;
	input_handler*grab;
	input_id id;
	input_device_kind kind;
	/* Immutable capabilities used for output-local IME assignment. */
	uint32_t ime_roles;
	uint32_t properties;
	/* A gamepad's protocol layout, or NULL. */
	const input_gamepad_layout*gamepad_layout;
	/*
	 * The DT panel the device lies on (a touchscreen), from its "panel"
	 * phandle; panel_fdt is NULL when none, else the panel's FDT blob (as
	 * of_node_get_fdt() returns it) and panel_node its offset. panel_resolved
	 * says registration read them from the node, so unregistering drops them.
	 */
	const void*panel_fdt;
	int panel_node;
	bool panel_resolved;
	uint64_t evbit[INPUT_BITMAP_WORDS(EV_MAX)];
	uint64_t keybit[INPUT_BITMAP_WORDS(KEY_MAX)];
	uint64_t relbit[INPUT_BITMAP_WORDS(REL_MAX)];
	uint64_t absbit[INPUT_BITMAP_WORDS(ABS_MAX)];
	uint64_t swbit[INPUT_BITMAP_WORDS(SW_MAX)];
	uint64_t mscbit[INPUT_BITMAP_WORDS(MSC_MAX)];
	uint64_t ledbit[INPUT_BITMAP_WORDS(LED_MAX)];
	uint64_t sndbit[INPUT_BITMAP_WORDS(SND_MAX)];
	uint64_t repbit[INPUT_BITMAP_WORDS(REP_MAX)];
	uint64_t ffbit[INPUT_BITMAP_WORDS(FF_MAX)];
	uint64_t keystate[INPUT_BITMAP_WORDS(KEY_MAX)];
	uint64_t swstate[INPUT_BITMAP_WORDS(SW_MAX)];
	uint64_t ledstate[INPUT_BITMAP_WORDS(LED_MAX)];
	uint64_t sndstate[INPUT_BITMAP_WORDS(SND_MAX)];
	input_absinfo absinfo[ABS_MAX+1];
	unsigned rep[REP_MAX+1];
	uint64_t repeat_deadline_ms;
	uint64_t repeat_generation;
	unsigned repeat_key;
	bool repeat_synthetic;
	bool softrepeat;
	bool repeat_active;
	void*keycode;
	unsigned keycodesize;
	unsigned keycodemax;
	bool keymap_owned;
	input_get_keycode_fn getkeycode;
	input_set_keycode_fn setkeycode;
	input_ff_device*ff;
	int(*output_event)(input_dev*dev,unsigned type,unsigned code,int value);
	spinlock event_lock;
	completion users_idle;
	unsigned users;
	unsigned mt_slot_count;
	unsigned mt_slot;
	unsigned mt_next_tracking_id;
	unsigned mt_flags;
	uint32_t mt_active;
	uint32_t mt_seen;
	int mt_tracking_id[INPUT_MT_MAX_SLOTS];
	int mt_values[INPUT_MT_MAX_SLOTS][INPUT_MT_VALUE_COUNT];
	input_event_data*events;
	unsigned event_head;
	unsigned event_count;
	uint64_t event_sequence;
	uint64_t dropped_events;
	/*
	 * Every change of grab increments grab_seq and records its edge, under
	 * input_lock and event_lock. One caller at a time (grab_notifying) then
	 * delivers the edges in order, with no core lock held.
	 */
	uint64_t grab_seq;
	input_grab_edge grab_edges[INPUT_GRAB_EDGES];
	unsigned grab_edge_head;
	unsigned grab_edge_count;
	uint32_t grab_edges_lost;
	bool grab_notifying;
	input_dev*next;
	bool registered;
	/* The hardware is unplugged while its driver stays bound, like a detached keyboard cover. */
	bool detached;
	/* A typing keyboard that docks the chassis, like a magnetic keyboard cover. */
	bool keyboard_dock;
};

typedef bool(*input_match_fn)(input_dev*dev,void*data);
typedef int(*input_connect_fn)(input_dev*dev,void*data);
typedef void(*input_disconnect_fn)(input_dev*dev,void*data);
typedef void(*input_attach_fn)(input_dev*dev,void*data);
typedef void(*input_event_fn)(
	input_dev*dev,unsigned type,unsigned code,
	int value,void*data
);
typedef void(*input_event_data_fn)(
	input_dev*dev,const input_event_data*event,void*data
);
typedef bool(*input_consume_fn)(
	input_dev*dev,unsigned type,unsigned code,
	int value,void*data
);
typedef void(*input_event_seq_fn)(
	input_dev*dev,const input_event_data*event,uint64_t grab_seq,void*data
);
typedef void(*input_grab_changed_fn)(
	input_dev*dev,uint64_t seq,bool grabbed,uint32_t lost,void*data
);

struct input_handler{
	input_match_fn match;
	input_connect_fn connect;
	input_disconnect_fn disconnect;
	/* Optional: a registered device was attached or detached, see input_set_attached(). */
	input_attach_fn attach;
	input_event_fn event;
	/* Optional: the event with the source it came from, instead of event. */
	input_event_data_fn event_data;
	/*
	 * Optional, replaces event and event_data: also receives the device's grab_seq
	 * sampled when the event was dispatched, with the grab owner it was routed by.
	 */
	input_event_seq_fn event_seq;
	/* Optional: take an event before grab delivery, queues and other handlers. */
	input_consume_fn consume;
	/*
	 * Optional: the device's grab changed. Called for every handler connected
	 * to the device, the grabber included, one edge at a time in seq order,
	 * with grabbed true when a handler now holds the grab. lost counts edges
	 * dropped before this one because too many were waiting. Called with no
	 * core lock held, but possibly under the caller's spinlocks: it must not
	 * sleep, and it must not grab or release a device.
	 */
	input_grab_changed_fn grab_changed;
	void*data;
	input_handler*next;
	completion callbacks_idle;
	unsigned callbacks;
	bool registered;
	bool unregistering;
};

extern int input_register_device(input_dev*dev);
extern int input_unregister_device(input_dev*dev);
extern int input_device_get(input_dev*dev);
extern void input_device_put(input_dev*dev);
extern input_dev*input_find_device(const char*name);
extern void input_set_attached(input_dev*dev,bool attached);
extern bool input_is_typing_keyboard(input_dev*dev);
extern unsigned input_count_typing_keyboards(void);
/* How many of the attached typing keyboards dock the chassis. */
extern unsigned input_count_keyboard_docks(void);
/* The attached mice and touchpads. */
extern unsigned input_count_pointers(void);
/* Static role facts, or zero while an attached source is unavailable. */
extern uint32_t input_get_ime_roles(input_dev*dev);
extern const char*input_ime_role_name(input_ime_role role);
extern int input_ime_role_from_name(const char*name,input_ime_role*role);
extern int input_register_handler(input_handler*handler);
extern int input_unregister_handler(input_handler*handler);
extern int input_grab_device(input_dev*dev,input_handler*handler);
extern int input_release_device(input_dev*dev,input_handler*handler);
extern void input_inject_event(input_dev*dev,input_handler*source,unsigned type,unsigned code,int value);
extern int input_inject_event_owned(input_dev*dev,input_handler*source,void*ff_owner,unsigned type,unsigned code,int value);
extern int input_set_capability(input_dev*dev,unsigned type,unsigned code);
extern bool input_test_capability(input_dev*dev,unsigned type,unsigned code);
extern int input_set_abs_params(
	input_dev*dev,unsigned code,int minimum,
	int maximum,int fuzz,int flat,int resolution
);
extern int input_get_keycode(input_dev*dev,input_keymap_entry*entry);
extern int input_set_keycode(input_dev*dev,const input_keymap_entry*entry);
extern int input_keymap_prepare(input_dev*dev);
extern void input_keymap_release(input_dev*dev);
extern void input_enable_softrepeat(input_dev*dev,unsigned delay,unsigned period);
extern int input_set_repeat(input_dev*dev,unsigned delay,unsigned period);
extern void input_event(input_dev*dev,unsigned type,unsigned code,int value);
extern void virtio_input_poll_pending(void);
extern void input_report_key(input_dev*dev,unsigned code,bool pressed);
extern void input_report_rel(input_dev*dev,unsigned code,int value);
extern void input_report_abs(input_dev*dev,unsigned code,int value);
extern void input_report_switch(input_dev*dev,unsigned code,bool enabled);
extern void input_report_msc(input_dev*dev,unsigned code,int value);
extern void input_sync(input_dev*dev);
extern int input_mt_init_slots(input_dev*dev,unsigned slots,unsigned flags);
extern void input_mt_slot(input_dev*dev,unsigned slot);
extern void input_mt_report_slot_state(input_dev*dev,unsigned tool,bool active);
extern void input_mt_report_slot_inactive(input_dev*dev);
extern void input_mt_sync_frame(input_dev*dev);
extern int input_mt_get_slots(
	input_dev*dev,unsigned code,int*values,unsigned count,
	unsigned*copied
);
extern int touchscreen_parse_properties(
	input_dev*dev,bool multitouch,
	touchscreen_properties*properties
);
extern void touchscreen_report_pos(
	input_dev*dev,
	const touchscreen_properties*properties,uint32_t x,uint32_t y,
	bool multitouch
);
extern int input_output_event(input_dev*dev,unsigned type,unsigned code,int value);
extern int input_ff_create(input_dev*dev,unsigned max_effects);
extern void input_ff_destroy(input_dev*dev);
extern int input_ff_upload(input_dev*dev,input_ff_effect*effect,void*owner);
extern int input_ff_erase(input_dev*dev,int effect_id,void*owner);
extern void input_ff_flush(input_dev*dev,void*owner);
extern int input_ff_event(input_dev*dev,unsigned type,unsigned code,int value);
extern int input_ff_event_owned(input_dev*dev,unsigned type,unsigned code,int value,void*owner);
extern int input_ff_play(input_dev*dev,int effect_id,int value,void*owner);
extern size_t input_fetch_events(input_dev*dev,input_event_data*events,size_t count);
extern void input_flush_events(input_dev*dev);
extern void*input_get_drvdata(input_dev*dev);
extern int input_power_policy_init(void);

#ifdef __cplusplus
}
#endif
#endif
