/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * AuxiliaryOS versioned userspace window ABI.
 */

#ifndef _SYS_WINDOW_H
#define _SYS_WINDOW_H

#include<linux/types.h>
#include<stdbool.h>
#include<stdint.h>

#define WINDOW_ABI_VERSION 3U
#define WINDOW_EVENT_HAS_SOURCE_IDENTITY 1
#define WINDOW_OUTPUT_INDEX_MAX UINT32_C(0xfffffffe)
#define WINDOW_TITLE_MAX 64U
#define WINDOW_APPLICATION_ID_MAX 96U
#define WINDOW_EVENT_TITLE_MAX 48U
#define WINDOW_CLIPBOARD_MAX_SIZE UINT32_C(1048576)
#define WINDOW_CLIPBOARD_BLOB_MAX_SIZE UINT32_C(4096)
#define WINDOW_ACCESSIBILITY_NODE_MAX UINT32_C(1024)
#define WINDOW_ACCESSIBILITY_TEXT_MAX UINT32_C(262144)
/* Kernel-granted supplementary group for supervised application windows. */
#define WINDOW_GUI_CLIENT_GID UINT32_C(989)
/* The session's own components hold this group, and no application does. */
#define WINDOW_SESSION_GID UINT32_C(950)
#define WINDOW_GESTURE_EXCLUSION_MAX 8U
#define WINDOW_NAVIGATION_MODE_BUTTONS 0U
#define WINDOW_NAVIGATION_MODE_GESTURES 1U

typedef struct window_gesture_exclusion{
	int64_t x;
	int64_t y;
	uint64_t width;
	uint64_t height;
}window_gesture_exclusion;
#define WINDOW_SESSION_APP_UID 989U

#define WINDOW_UAPI_ID_AUTO         UINT32_C(0xffffffff)
#define WINDOW_UAPI_DESKTOP_ACTIVE  UINT32_C(0xffffffff)
#define WINDOW_UAPI_DESKTOP_DEFAULT 0U

enum window_pixel_format{
	WINDOW_FORMAT_NONE=0,
	WINDOW_FORMAT_RGB565=1,
	WINDOW_FORMAT_BGR565=2,
	WINDOW_FORMAT_RGB888=3,
	WINDOW_FORMAT_BGR888=4,
	WINDOW_FORMAT_ARGB8888=5,
	WINDOW_FORMAT_ABGR8888=6,
	WINDOW_FORMAT_BGRA8888=7,
	WINDOW_FORMAT_RGBA8888=8,
};

#define WINDOW_FORMAT_BIT(_format) (UINT32_C(1)<<(_format))

#define WINDOW_FEATURE_MMAP       UINT32_C(0x00000001)
#define WINDOW_FEATURE_DAMAGE     UINT32_C(0x00000002)
#define WINDOW_FEATURE_EVENTS     UINT32_C(0x00000004)
#define WINDOW_FEATURE_BORDER     UINT32_C(0x00000008)
#define WINDOW_FEATURE_OPACITY    UINT32_C(0x00000010)
#define WINDOW_FEATURE_RESTACK    UINT32_C(0x00000020)
#define WINDOW_FEATURE_DESKTOPS   UINT32_C(0x00000040)
#define WINDOW_FEATURE_INPUT      UINT32_C(0x00000080)
#define WINDOW_FEATURE_TITLE      UINT32_C(0x00000100)
#define WINDOW_FEATURE_MANAGER    UINT32_C(0x00000200)
#define WINDOW_FEATURE_CLIPBOARD  UINT32_C(0x00000400)
#define WINDOW_FEATURE_ACCESSIBILITY UINT32_C(0x00000800)
#define WINDOW_FEATURE_BLIT2D        UINT32_C(0x00001000)
#define WINDOW_FEATURE_MANAGER_SNAPSHOT UINT32_C(0x00002000)
#define WINDOW_FEATURE_NO_KEYBOARD_FOCUS UINT32_C(0x00004000)
#define WINDOW_FEATURE_CONFIGURE_BUFFER_EVENTS UINT32_C(0x00008000)
#define WINDOW_FEATURE_PHYSICAL_SIZE UINT32_C(0x00010000)
#define WINDOW_FEATURE_MANAGER_CAPTURE UINT32_C(0x00020000)
#define WINDOW_FEATURE_SAFE_AREA UINT32_C(0x00040000)
#define WINDOW_FEATURE_EINK          UINT32_C(0x00080000)
#define WINDOW_FEATURE_INPUT_MODES UINT32_C(0x00100000)
#define WINDOW_FEATURE_TOUCH_INPUT    UINT32_C(0x00200000)
#define WINDOW_FEATURE_STYLUS_INPUT  UINT32_C(0x00400000)
#define WINDOW_FEATURE_EXTERNAL_OUTPUT UINT32_C(0x00800000)
#define WINDOW_FEATURE_TV_SINK         UINT32_C(0x01000000)
/* A keyboard docks the chassis of this output, which is not an external one. */
#define WINDOW_FEATURE_KEYBOARD_DOCK   UINT32_C(0x02000000)
/* A typing keyboard, and a mouse or a touchpad, are attached; not reported on an external output. */
#define WINDOW_FEATURE_KEYBOARD_INPUT  UINT32_C(0x04000000)
#define WINDOW_FEATURE_POINTER_INPUT   UINT32_C(0x08000000)

/* Firmware form-factor policy supplied by the output device tree. */
#define WINDOW_FORM_FACTOR_UNKNOWN 0U
#define WINDOW_FORM_FACTOR_DESKTOP 1U
#define WINDOW_FORM_FACTOR_HANDHELD 2U
#define WINDOW_FORM_FACTOR_TABLET 3U

#define WINDOW_CREATE_VISIBLE           UINT32_C(0x00000001)
#define WINDOW_CREATE_NO_INPUT          UINT32_C(0x00000002)
#define WINDOW_CREATE_NO_KEYBOARD_FOCUS UINT32_C(0x00000004)
#define WINDOW_CREATE_UNCACHED          UINT32_C(0x00000008)
#define WINDOW_CREATE_SECURE_INPUT      UINT32_C(0x00000010)
#define WINDOW_CREATE_ACTIVITY          UINT32_C(0x00000020)
#define WINDOW_CREATE_FLAGS \
	(WINDOW_CREATE_VISIBLE|WINDOW_CREATE_NO_INPUT|WINDOW_CREATE_NO_KEYBOARD_FOCUS| \
	 WINDOW_CREATE_UNCACHED|WINDOW_CREATE_SECURE_INPUT|WINDOW_CREATE_ACTIVITY)

#define WINDOW_ROLE_NONE  0U
#define WINDOW_ROLE_SHELL 1U
#define WINDOW_ROLE_IME   2U

#define WINDOW_RESTACK_RAISE 1U
#define WINDOW_RESTACK_LOWER 2U

#define WINDOW_EVENT_CONFIGURE 1U
#define WINDOW_EVENT_FRAME     2U
#define WINDOW_EVENT_DESTROYED 3U
#define WINDOW_EVENT_ACTIVITY  4U
#define WINDOW_EVENT_FRAME_OPPORTUNITY 5U

enum window_activity_state{
	WINDOW_ACTIVITY_CREATED=1,
	WINDOW_ACTIVITY_STARTED,
	WINDOW_ACTIVITY_RESUMED,
	WINDOW_ACTIVITY_PAUSED,
	WINDOW_ACTIVITY_STOPPED,
	WINDOW_ACTIVITY_DESTROYED,
};

#define WINDOW_ACTIVITY_PATH "%s/clients/%u"
#define WINDOW_ACTIVITY_PROPERTY "Activity"
#define WINDOW_ACTIVITY_HISTORY 512U

static inline bool window_activity_can_transition(enum window_activity_state from,enum window_activity_state to){
	if(!from)return to==WINDOW_ACTIVITY_CREATED;
	switch(from){
	case WINDOW_ACTIVITY_CREATED:case WINDOW_ACTIVITY_STOPPED:
		return to==WINDOW_ACTIVITY_STARTED||to==WINDOW_ACTIVITY_DESTROYED;
	case WINDOW_ACTIVITY_STARTED:case WINDOW_ACTIVITY_PAUSED:
		return to==WINDOW_ACTIVITY_RESUMED||to==WINDOW_ACTIVITY_STOPPED;
	case WINDOW_ACTIVITY_RESUMED:return to==WINDOW_ACTIVITY_PAUSED;
	default:return false;
	}
}

static inline bool window_activity_draws(enum window_activity_state state){
	return state==WINDOW_ACTIVITY_STARTED||state==WINDOW_ACTIVITY_RESUMED||state==WINDOW_ACTIVITY_PAUSED;
}

static inline bool window_activity_accepts_input(enum window_activity_state state){
	return state==WINDOW_ACTIVITY_RESUMED;
}

#define WINDOW_EVENT_KEYBOARD_FOCUS_IN  0x10U
#define WINDOW_EVENT_KEYBOARD_FOCUS_OUT 0x11U
#define WINDOW_EVENT_KEYBOARD_KEY       0x12U
#define WINDOW_EVENT_KEYBOARD_RESET     0x13U
#define WINDOW_EVENT_GAMEPAD             0x14U
#define WINDOW_EVENT_GAMEPAD_RESET       0x15U
#define WINDOW_EVENT_DEVICE_INPUT       0x17U
/* EV_REL/REL_DIAL detents delivered to the window with keyboard focus. */
#define WINDOW_EVENT_ROTARY             0x16U
#define WINDOW_EVENT_POINTER_ENTER      0x20U
#define WINDOW_EVENT_POINTER_LEAVE      0x21U
#define WINDOW_EVENT_POINTER_MOTION     0x22U
#define WINDOW_EVENT_POINTER_BUTTON     0x23U
#define WINDOW_EVENT_POINTER_AXIS       0x24U
#define WINDOW_EVENT_POINTER_CANCEL     0x25U
#define WINDOW_EVENT_TOUCH_DOWN         0x30U
#define WINDOW_EVENT_TOUCH_MOTION       0x31U
#define WINDOW_EVENT_TOUCH_UP           0x32U
#define WINDOW_EVENT_TOUCH_CANCEL       0x33U
#define WINDOW_EVENT_STYLUS_DOWN        0x34U
#define WINDOW_EVENT_STYLUS_MOTION      0x35U
#define WINDOW_EVENT_STYLUS_UP          0x36U
#define WINDOW_EVENT_STYLUS_CANCEL      0x37U

#define WINDOW_EVENT_IS_TOUCH(type) \
	((type)>=WINDOW_EVENT_TOUCH_DOWN&&(type)<=WINDOW_EVENT_TOUCH_CANCEL)
#define WINDOW_EVENT_IS_STYLUS(type) \
	((type)>=WINDOW_EVENT_STYLUS_DOWN&&(type)<=WINDOW_EVENT_STYLUS_CANCEL)
#define WINDOW_EVENT_MANAGER_ADDED       0x40U
#define WINDOW_EVENT_MANAGER_REMOVED     0x41U
#define WINDOW_EVENT_MANAGER_CHANGED     0x42U
#define WINDOW_EVENT_CLIPBOARD_CHANGED   0x43U
#define WINDOW_EVENT_ACCESSIBILITY_CHANGED 0x44U
#define WINDOW_EVENT_ACCESSIBILITY_ACTION  0x45U
/* The number of plugged-in typing keyboards changed (window_event_keyboards). */
#define WINDOW_EVENT_KEYBOARDS_CHANGED     0x46U
#define WINDOW_EVENT_UI_PROBE              0x0eU
#define WINDOW_EVENT_MANAGER_UI_PROGRESS   0x4bU

#define WINDOW_UI_PROBE_IDLE       0U
#define WINDOW_UI_PROBE_PENDING    1U
#define WINDOW_UI_PROBE_ACKED      2U
#define WINDOW_UI_PROBE_CANCELLED  3U
#define WINDOW_EVENT_MANAGER_CLAIM_RELEASED 0x47U
#define WINDOW_EVENT_INPUT_CAPABILITIES_CHANGED 0x4dU
#define WINDOW_EVENT_COMMIT_DONE            0x48U
#define WINDOW_EVENT_FIRMWARE_RETIRED       0x49U
#define WINDOW_EVENT_MANAGER_ACTIVITY_ACK   0x4aU
#define WINDOW_EVENT_GESTURE                 0x4cU
#define WINDOW_EVENT_IME_KEY                 0x4dU
/* The user closes a window created with WINDOW_WINDOW_CAPABILITY_CLOSE_REQUEST. */
#define WINDOW_EVENT_CLOSE_REQUEST           0x4eU

#define WINDOW_GESTURE_CONTACT_NONE    0U
#define WINDOW_GESTURE_CONTACT_DOWN    1U
#define WINDOW_GESTURE_CONTACT_MOTION  2U
#define WINDOW_GESTURE_CONTACT_UP      3U
#define WINDOW_GESTURE_CONTACT_CANCEL  4U
#define WINDOW_GESTURE_ACTION_NONE     0U
#define WINDOW_GESTURE_ACTION_BACK_BEGIN 1U
#define WINDOW_GESTURE_ACTION_BACK_PROGRESS 2U
#define WINDOW_GESTURE_ACTION_BACK_CANCEL 3U
#define WINDOW_GESTURE_ACTION_BACK_COMMIT 4U
#define WINDOW_GESTURE_ACTION_COMPLETE 5U
#define WINDOW_GESTURE_EDGE_LEFT       1U
#define WINDOW_GESTURE_EDGE_RIGHT      2U
#define WINDOW_GESTURE_EDGE_TOP        3U
#define WINDOW_GESTURE_EDGE_BOTTOM     4U

/* Keyboard lock state the seat keeps for all windows (window_event_input.locks). */
#define WINDOW_LOCK_CAPS   UINT32_C(0x00000001)
#define WINDOW_LOCK_NUM    UINT32_C(0x00000002)
#define WINDOW_LOCK_SCROLL UINT32_C(0x00000004)

#define WINDOW_STYLUS_TIP      UINT32_C(0x00000001)
#define WINDOW_STYLUS_ERASER   UINT32_C(0x00000002)
#define WINDOW_STYLUS_BARREL   UINT32_C(0x00000004)
#define WINDOW_STYLUS_IN_RANGE UINT32_C(0x00000008)

#define WINDOW_EVENT_OVERFLOW   UINT32_C(0x00000001)
#define WINDOW_EVENT_HAS_SOURCE UINT32_C(0x00000002)
#define WINDOW_EVENT_HAS_TARGET UINT32_C(0x00000004)
#define WINDOW_EVENT_GLOBAL     UINT32_C(0x00000008)
#define WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED UINT32_C(0x00000010)
/* Event delivery lost a frame opportunity, or an unknown part of the stream. */
#define WINDOW_EVENT_FRAME_LOST UINT32_C(0x00000020)
/* A frame opportunity reports a new clock generation instead of a grant. */
#define WINDOW_EVENT_FRAME_CLOCK_CHANGED UINT32_C(0x00000040)
/* A retained candidate was passed to the application after the manager deadline. */
#define WINDOW_EVENT_GESTURE_REPLAY UINT32_C(0x00000200)

/* Capabilities used by the window manager's layout chooser. */
#define WINDOW_WINDOW_CAPABILITY_RESIZE UINT32_C(0x00000001)
#define WINDOW_WINDOW_CAPABILITY_SPLIT  UINT32_C(0x00000002)
#define WINDOW_WINDOW_CAPABILITY_FLOAT  UINT32_C(0x00000004)
/* The owner is asked before a user closes the window; without an answer in time, closing again ends it. */
#define WINDOW_WINDOW_CAPABILITY_CLOSE_REQUEST UINT32_C(0x00000008)
/* A commit requests an output-wide full refresh. */
#define WINDOW_EVENT_COMMIT_FULL UINT32_C(0x00000080)
#define WINDOW_EVENT_COMMIT_FAILED UINT32_C(0x00000100)
/* An event came from a trusted synthetic input source. */
#define WINDOW_EVENT_SYNTHETIC UINT32_C(0x00000400)
static_assert(
	(WINDOW_EVENT_OVERFLOW|WINDOW_EVENT_HAS_SOURCE|WINDOW_EVENT_HAS_TARGET|
		WINDOW_EVENT_GLOBAL|WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED|
		WINDOW_EVENT_FRAME_LOST|WINDOW_EVENT_FRAME_CLOCK_CHANGED|
		WINDOW_EVENT_COMMIT_FULL|WINDOW_EVENT_COMMIT_FAILED|
		WINDOW_EVENT_GESTURE_REPLAY|WINDOW_EVENT_SYNTHETIC) == UINT32_C(0x000007ff),
	"window event flag bits must be distinct"
);

#define WINDOW_MANAGER_CLAIMED UINT32_C(0x00000001)
#define WINDOW_MANAGER_POINTER UINT32_C(0x00000002)
/* A pointing device moved the pointer last; touch moves it without a cursor. */
#define WINDOW_MANAGER_POINTER_VISIBLE UINT32_C(0x00000004)
/* The output is locked, with a lock screen up or without. */
#define WINDOW_MANAGER_LOCKED UINT32_C(0x00000008)

#define WINDOW_QUERY_BY_ID UINT32_C(0x00000001)

#define WINDOW_STATE_VISIBLE UINT32_C(0x00000001)
#define WINDOW_STATE_FOCUSED UINT32_C(0x00000002)
#define WINDOW_STATE_MANAGER UINT32_C(0x00000004)
#define WINDOW_STATE_OPAQUE  UINT32_C(0x00000008)
#define WINDOW_STATE_NO_INPUT UINT32_C(0x00000010)

#define WINDOW_MANAGER_SNAPSHOT_MAX_WIDTH  1280U
#define WINDOW_MANAGER_SNAPSHOT_MAX_HEIGHT 1600U
#define WINDOW_MANAGER_SNAPSHOT_MAX_PIXELS UINT32_C(1572864)

#define WINDOW_SELECTION_CLIPBOARD 1U

#define WINDOW_CLIPBOARD_FORMAT_NONE 0U
#define WINDOW_CLIPBOARD_FORMAT_UTF8 1U

#define WINDOW_CLIPBOARD_STATUS_OWNED UINT32_C(0x00000001)

#define WINDOW_ACCESSIBILITY_OWNER_CLAIMED UINT32_C(0x00000001)
#define WINDOW_ACCESSIBILITY_QUERY_BY_ID   UINT32_C(0x00000001)
#define WINDOW_ACCESSIBILITY_NODE_NUMERIC  UINT32_C(0x00000001)

#define WINDOW_ACCESSIBILITY_STATE_DISABLED  UINT32_C(0x00000001)
#define WINDOW_ACCESSIBILITY_STATE_FOCUSED   UINT32_C(0x00000002)
#define WINDOW_ACCESSIBILITY_STATE_SELECTED  UINT32_C(0x00000004)
#define WINDOW_ACCESSIBILITY_STATE_CHECKED   UINT32_C(0x00000008)
#define WINDOW_ACCESSIBILITY_STATE_EXPANDED  UINT32_C(0x00000010)
#define WINDOW_ACCESSIBILITY_STATE_BUSY      UINT32_C(0x00000020)
#define WINDOW_ACCESSIBILITY_STATE_READ_ONLY UINT32_C(0x00000040)
#define WINDOW_ACCESSIBILITY_STATE_MULTILINE UINT32_C(0x00000080)
#define WINDOW_ACCESSIBILITY_STATE_HIDDEN    UINT32_C(0x00000100)
#define WINDOW_ACCESSIBILITY_STATE_PROTECTED UINT32_C(0x00000200)

#define WINDOW_ACCESSIBILITY_ACTION_BIT(_action) (UINT32_C(1)<<(_action))

#define WINDOW_ACCESSIBILITY_CHANGE_ADDED   1U
#define WINDOW_ACCESSIBILITY_CHANGE_REMOVED 2U
#define WINDOW_ACCESSIBILITY_CHANGE_UPDATED 3U

enum window_accessibility_role{
	WINDOW_ACCESSIBILITY_ROLE_APPLICATION,
	WINDOW_ACCESSIBILITY_ROLE_WINDOW,
	WINDOW_ACCESSIBILITY_ROLE_GROUP,
	WINDOW_ACCESSIBILITY_ROLE_LABEL,
	WINDOW_ACCESSIBILITY_ROLE_BUTTON,
	WINDOW_ACCESSIBILITY_ROLE_CHECKBOX,
	WINDOW_ACCESSIBILITY_ROLE_SLIDER,
	WINDOW_ACCESSIBILITY_ROLE_PROGRESS,
	WINDOW_ACCESSIBILITY_ROLE_TEXT_FIELD,
	WINDOW_ACCESSIBILITY_ROLE_LIST,
	WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM,
	WINDOW_ACCESSIBILITY_ROLE_MENU,
	WINDOW_ACCESSIBILITY_ROLE_MENU_ITEM,
	WINDOW_ACCESSIBILITY_ROLE_DIALOG,
	WINDOW_ACCESSIBILITY_ROLE_TERMINAL,
	WINDOW_ACCESSIBILITY_ROLE_IMAGE,
	WINDOW_ACCESSIBILITY_ROLE_COUNT,
};

enum window_accessibility_action{
	WINDOW_ACCESSIBILITY_ACTION_FOCUS,
	WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,
	WINDOW_ACCESSIBILITY_ACTION_TOGGLE,
	WINDOW_ACCESSIBILITY_ACTION_INCREMENT,
	WINDOW_ACCESSIBILITY_ACTION_DECREMENT,
	WINDOW_ACCESSIBILITY_ACTION_SET_VALUE,
	WINDOW_ACCESSIBILITY_ACTION_COUNT,
};

#define WINDOW_INPUT_SOURCE_GENERIC        0U
#define WINDOW_INPUT_SOURCE_KEYBOARD       1U
#define WINDOW_INPUT_SOURCE_MOUSE          2U
#define WINDOW_INPUT_SOURCE_TOUCHPAD       3U
#define WINDOW_INPUT_SOURCE_TOUCHSCREEN    4U
#define WINDOW_INPUT_SOURCE_TABLET         5U
#define WINDOW_INPUT_SOURCE_BUTTONS        6U
#define WINDOW_INPUT_SOURCE_REMOTE_CONTROL 7U
#define WINDOW_INPUT_SOURCE_GAMEPAD        8U

#define WINDOW_INPUT_REGION_CLIENT        UINT32_C(0x00000001)
#define WINDOW_INPUT_REGION_BORDER_LEFT   UINT32_C(0x00000002)
#define WINDOW_INPUT_REGION_BORDER_RIGHT  UINT32_C(0x00000004)
#define WINDOW_INPUT_REGION_BORDER_TOP    UINT32_C(0x00000008)
#define WINDOW_INPUT_REGION_BORDER_BOTTOM UINT32_C(0x00000010)

#define WINDOW_BLIT2D_ENGINE_NAME_MAX 32U

/* An element of an accessibility tree as the output keeps it; its strings are spans of the tree's text. */
struct window_accessibility_node{
	__aligned_u64 id;
	__aligned_u64 parent_id;
	__u32 role;
	__u32 state;
	__u32 actions;
	__u32 flags;
	__aligned_s64 x;
	__aligned_s64 y;
	__aligned_u64 width;
	__aligned_u64 height;
	__aligned_s64 value_now;
	__aligned_s64 value_minimum;
	__aligned_s64 value_maximum;
	__aligned_s64 value_step;
	__u32 name_offset;
	__u32 name_length;
	__u32 value_offset;
	__u32 value_length;
	__u32 description_offset;
	__u32 description_length;
	__u32 reserved[2];
};

struct window_event_input{
	__aligned_u64 timestamp_ms;
	__aligned_u64 sequence;
	__aligned_s64 local_x;
	__aligned_s64 local_y;
	__aligned_s64 global_x;
	__aligned_s64 global_y;
	__u32 region;
	__u32 slot;
	__u32 source_kind;
	__u16 source_bustype;
	__u16 source_vendor;
	__u16 source_product;
	__u16 source_version;
	__u16 input_type;
	__u16 input_code;
	__s32 input_value;
	/* WINDOW_LOCK_* in force for the seat when the event was made. */
	__u32 locks;
	union{
		__aligned_u64 target_frame;
		struct{
			__s32 input_minimum;
			__s32 input_maximum;
		};
	};
	__aligned_u64 seat_serial;
	/* Seat-local identity; the model tuple is not unique. */
	__aligned_u64 source_instance;
	__aligned_u64 source_generation;
	/* Nonzero only for input that arms the bound UI checkpoint. */
	__aligned_u64 ui_expires_ns;
};

struct window_event_ui{
	__aligned_u64 attachment;
	__aligned_u64 serial;
	__aligned_u64 revision;
};

struct window_ui_probe{
	__aligned_u64 attachment;
	__aligned_u64 revision;
	__aligned_u64 serial;
	__aligned_u64 due_ns;
	__u32 state;
	__u32 reserved;
};

struct window_event_manager{
	__aligned_u64 generation;
	__aligned_s64 x;
	__aligned_s64 y;
	__u32 desktop_id;
	__s32 owner_pid;
	__u32 width;
	__u32 height;
	__s32 z;
	__u32 window_flags;
	char title[WINDOW_EVENT_TITLE_MAX];
};

struct window_event_clipboard{
	__aligned_u64 generation;
	__aligned_u64 length;
	__u32 selection;
	__u32 format;
	__u32 owner_window_id;
	__s32 owner_pid;
	__aligned_u64 reserved[8];
};

struct window_event_accessibility{
	__aligned_u64 generation;
	__aligned_u64 snapshot_generation;
	__aligned_u64 node_id;
	__aligned_s64 value;
	__u32 action;
	__u32 change;
	__u32 node_count;
	__u32 reserved0;
	__aligned_u64 text_length;
	__aligned_u64 reserved[5];
};

struct window_event_keyboards{
	__aligned_u64 generation;
	__u32 count;
	__u32 reserved0;
	__aligned_u64 reserved[6];
};

struct window_event_ime_key{
	__aligned_u64 field;
	__u32 code;
	__u32 shift;
};

struct window_event_activity{
	__aligned_u64 revision;
	__u32 state;
	__u32 client;
};

struct window_event_gesture{
	__aligned_u64 gesture;
	__u32 schema;
	__u32 edge;
	__aligned_u64 revision;
	__aligned_u64 timestamp_ms;
	__aligned_s64 global_x;
	__aligned_s64 global_y;
	__u32 kind;
	__u32 slot;
	__u32 source_kind;
	__u16 source_bustype;
	__u16 source_vendor;
	__u16 source_product;
	__u16 source_version;
	__u32 action;
	__u32 contact_type;
	__u32 consumed;
	__u32 progress_milli;
	__aligned_u64 target_frame;
	/* Seat-local identity; the model tuple is not unique. */
	__aligned_u64 source_instance;
	__aligned_u64 source_generation;
};

struct window_event_stylus{
	__aligned_u64 timestamp_ms;
	__aligned_u64 sequence;
	__aligned_s64 local_x;
	__aligned_s64 local_y;
	__aligned_s64 global_x;
	__aligned_s64 global_y;
	__aligned_u64 target_frame;
	__aligned_u64 seat_serial;
	__u32 region;
	__u32 slot;
	__u32 flags;
	__u32 pressure;
	__s32 tilt_x;
	__s32 tilt_y;
	__u32 source_kind;
	__u32 reserved;
};

struct window_event{
	__u32 version;
	__u32 type;
	__u32 flags;
	__u32 window_id;
	__aligned_u64 serial;
	__aligned_u64 cookie;
	union{
		struct{
			__aligned_s64 x;
			__aligned_s64 y;
			__u32 width;
			__u32 height;
			__aligned_u64 frame;
			__aligned_u64 reserved1[8];
		};
		struct window_event_input input;
		struct window_event_manager manager;
		struct window_event_clipboard clipboard;
		struct window_event_accessibility accessibility;
		struct window_event_keyboards keyboards;
		struct window_event_ui ui;
		struct window_event_activity activity;
		struct window_event_gesture gesture;
		struct window_event_ime_key ime_key;
		struct window_event_stylus stylus;
		__aligned_u64 payload[12];
	};
};

/*
 * The kernel's boot logo, handed over by the first interface on screen.
 * REVEAL, sent as the interface starts, stops the logo turning and shows the
 * wordmark beside it; it returns at once. EXIT, once the interface is
 * painted, fades the wordmark and moves the logo onto the size x size square
 * at (x,y), where the interface draws the same logo, or with size 0 shrinks
 * them away; it returns once done. DONE tells the kernel the interface now
 * covers it.
 */
#define WINDOW_BOOT_LOGO_EXIT 0x1U
#define WINDOW_BOOT_LOGO_DONE 0x2U
#define WINDOW_BOOT_LOGO_REVEAL 0x4U

#endif
