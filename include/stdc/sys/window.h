/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * AuxiliaryOS versioned userspace window ABI.
 */

#ifndef _SYS_WINDOW_H
#define _SYS_WINDOW_H

#include<linux/types.h>
#include<sys/ioctl.h>

#define WINDOW_ABI_VERSION 2U
#define WINDOW_OUTPUT_INDEX_MAX UINT32_C(0xfffffffe)
#define WINDOW_TITLE_MAX 64U
#define WINDOW_EVENT_TITLE_MAX 48U
#define WINDOW_CLIPBOARD_MAX_SIZE UINT32_C(1048576)
#define WINDOW_ACCESSIBILITY_NODE_MAX UINT32_C(1024)
#define WINDOW_ACCESSIBILITY_TEXT_MAX UINT32_C(262144)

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

#define WINDOW_CREATE_VISIBLE           UINT32_C(0x00000001)
#define WINDOW_CREATE_NO_INPUT          UINT32_C(0x00000002)
#define WINDOW_CREATE_NO_KEYBOARD_FOCUS UINT32_C(0x00000004)
#define WINDOW_CREATE_FLAGS \
	(WINDOW_CREATE_VISIBLE|WINDOW_CREATE_NO_INPUT|WINDOW_CREATE_NO_KEYBOARD_FOCUS)

#define WINDOW_RESTACK_RAISE 1U
#define WINDOW_RESTACK_LOWER 2U

#define WINDOW_DAMAGE_FULL UINT32_C(0x00000001)
#define WINDOW_PRESENT_UPLOAD_FULL UINT32_C(0x00000001)

#define WINDOW_EVENT_CONFIGURE 1U
#define WINDOW_EVENT_FRAME     2U
#define WINDOW_EVENT_DESTROYED 3U

#define WINDOW_EVENT_KEYBOARD_FOCUS_IN  0x10U
#define WINDOW_EVENT_KEYBOARD_FOCUS_OUT 0x11U
#define WINDOW_EVENT_KEYBOARD_KEY       0x12U
#define WINDOW_EVENT_KEYBOARD_RESET     0x13U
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
#define WINDOW_EVENT_MANAGER_ADDED       0x40U
#define WINDOW_EVENT_MANAGER_REMOVED     0x41U
#define WINDOW_EVENT_MANAGER_CHANGED     0x42U
#define WINDOW_EVENT_CLIPBOARD_CHANGED   0x43U
#define WINDOW_EVENT_ACCESSIBILITY_CHANGED 0x44U
#define WINDOW_EVENT_ACCESSIBILITY_ACTION  0x45U

/* Keyboard lock state the seat keeps for all windows (window_event_input.locks). */
#define WINDOW_LOCK_CAPS   UINT32_C(0x00000001)
#define WINDOW_LOCK_NUM    UINT32_C(0x00000002)
#define WINDOW_LOCK_SCROLL UINT32_C(0x00000004)

#define WINDOW_EVENT_OVERFLOW   UINT32_C(0x00000001)
#define WINDOW_EVENT_HAS_SOURCE UINT32_C(0x00000002)
#define WINDOW_EVENT_HAS_TARGET UINT32_C(0x00000004)
#define WINDOW_EVENT_GLOBAL     UINT32_C(0x00000008)
#define WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED UINT32_C(0x00000010)

#define WINDOW_MANAGER_CLAIMED UINT32_C(0x00000001)
#define WINDOW_MANAGER_POINTER UINT32_C(0x00000002)
/* A pointing device moved the pointer last; touch moves it without a cursor. */
#define WINDOW_MANAGER_POINTER_VISIBLE UINT32_C(0x00000004)

#define WINDOW_QUERY_BY_ID UINT32_C(0x00000001)

#define WINDOW_DESKTOP_QUERY_BY_INDEX UINT32_C(0x00000001)

#define WINDOW_STATE_VISIBLE UINT32_C(0x00000001)
#define WINDOW_STATE_FOCUSED UINT32_C(0x00000002)
#define WINDOW_STATE_MANAGER UINT32_C(0x00000004)

#define WINDOW_MANAGER_ACTIVATE    1U
#define WINDOW_MANAGER_MOVE        2U
#define WINDOW_MANAGER_RESIZE      3U
#define WINDOW_MANAGER_SET_DESKTOP 4U
#define WINDOW_MANAGER_RAISE       5U
#define WINDOW_MANAGER_LOWER       6U
#define WINDOW_MANAGER_SET_VISIBLE 7U
#define WINDOW_MANAGER_CLOSE       8U
#define WINDOW_MANAGER_INJECT_KEY  9U
#define WINDOW_MANAGER_SET_BORDER 10U

/*
 * Hold this move's damage back so the paired move of a framed window composes
 * both rectangles at once instead of showing the titlebar ahead of the client.
 */
#define WINDOW_MANAGER_MOVE_DEFER UINT32_C(0x00000001)

#define WINDOW_MANAGER_ACTIVATE_DESKTOP UINT32_C(0x00000001)

#define WINDOW_MANAGER_SNAPSHOT_MAX_WIDTH  512U
#define WINDOW_MANAGER_SNAPSHOT_MAX_HEIGHT 512U
#define WINDOW_MANAGER_SNAPSHOT_MAX_PIXELS UINT32_C(262144)

#define WINDOW_SELECTION_CLIPBOARD 1U

#define WINDOW_CLIPBOARD_FORMAT_NONE 0U
#define WINDOW_CLIPBOARD_FORMAT_UTF8 1U

#define WINDOW_CLIPBOARD_STATUS_OWNED UINT32_C(0x00000001)
#define WINDOW_CLIPBOARD_READ_TRUNCATE UINT32_C(0x00000001)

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

#define WINDOW_INPUT_REGION_CLIENT        UINT32_C(0x00000001)
#define WINDOW_INPUT_REGION_BORDER_LEFT   UINT32_C(0x00000002)
#define WINDOW_INPUT_REGION_BORDER_RIGHT  UINT32_C(0x00000004)
#define WINDOW_INPUT_REGION_BORDER_TOP    UINT32_C(0x00000008)
#define WINDOW_INPUT_REGION_BORDER_BOTTOM UINT32_C(0x00000010)

struct window_ioctl_caps{
	__u32 version;
	__u32 features;
	__u32 output_index;
	__u32 supported_formats;
	__u32 width;
	__u32 height;
	__u32 preferred_format;
	__u32 reserved0;
	__aligned_u64 output_generation;
	/* Valid with WINDOW_FEATURE_PHYSICAL_SIZE: active area and pixel density. */
	__u32 width_mm;
	__u32 height_mm;
	__u32 dpi_x;
	__u32 dpi_y;
	__u64 reserved[1];
};

struct window_ioctl_create{
	__u32 version;
	__u32 flags;
	__u32 id;
	__u32 desktop_id;
	__aligned_s64 x;
	__aligned_s64 y;
	__u32 width;
	__u32 height;
	__u32 border_width;
	__u32 format;
	__u32 border_argb;
	__u32 opacity;
	__aligned_u64 cookie;
};

struct window_ioctl_info{
	__u32 version;
	__u32 flags;
	__u32 id;
	__u32 desktop_id;
	__aligned_s64 x;
	__aligned_s64 y;
	__u32 width;
	__u32 height;
	__u32 frame_width;
	__u32 frame_height;
	__u32 border_width;
	__u32 format;
	__u32 border_argb;
	__u32 opacity;
	__s32 z;
	__u32 reserved0;
	__aligned_u64 stride;
	__aligned_u64 buffer_size;
	__aligned_u64 map_size;
	__aligned_u64 generation;
	__aligned_u64 frame;
};

struct window_ioctl_position{
	__u32 version;
	__u32 reserved0;
	__aligned_s64 x;
	__aligned_s64 y;
	__aligned_u64 cookie;
};

struct window_ioctl_resize{
	__u32 version;
	__u32 flags;
	__u32 width;
	__u32 height;
	__aligned_u64 cookie;
	__u64 reserved0;
};

struct window_ioctl_border{
	__u32 version;
	__u32 width;
	__u32 argb;
	__u32 reserved0;
	__aligned_u64 cookie;
};

struct window_ioctl_value{
	__u32 version;
	__u32 value;
	__aligned_u64 cookie;
};

struct window_ioctl_damage{
	__u32 version;
	__u32 flags;
	__u32 x;
	__u32 y;
	__u32 width;
	__u32 height;
	__aligned_u64 cookie;
};

struct window_ioctl_present{
	__u32 version;
	__u32 flags;
	__aligned_u64 cookie;
	__aligned_u64 frame;
};

#define WINDOW_BLIT2D_FILL_FULL UINT32_C(0x00000001)
#define WINDOW_BLIT2D_ENGINE_NAME_MAX 32U
#define WINDOW_BLIT2D_ENGINE_AVAILABLE UINT32_C(0x00000001)

struct window_ioctl_blit2d{
	__u32 version;
	__u32 flags;
	__u32 x;
	__u32 y;
	__u32 width;
	__u32 height;
	__u32 argb;
	__u32 reserved0;
	__aligned_u64 cookie;
	__u32 reserved1;
	__u32 reserved2;
};

struct window_ioctl_blit2d_status{
	__u32 version;
	__u32 flags;
	char engine[WINDOW_BLIT2D_ENGINE_NAME_MAX];
	__u32 reserved0;
	__u32 reserved1;
};

struct window_ioctl_desktop{
	__u32 version;
	__u32 flags;
	__u32 id;
	__u32 window_count;
	__aligned_u64 generation;
	__u32 active;
	__u32 reserved0;
};

struct window_ioctl_title{
	__u32 version;
	__u32 flags;
	char title[WINDOW_TITLE_MAX];
};

struct window_ioctl_manager{
	__u32 version;
	__u32 flags;
	__aligned_u64 generation;
	__u32 window_count;
	__u32 focused_id;
	__u64 reserved0;
	__aligned_s64 pointer_x;
	__aligned_s64 pointer_y;
};

struct window_ioctl_window{
	__u32 version;
	__u32 flags;
	__u32 index;
	__u32 id;
	__u32 desktop_id;
	__s32 owner_pid;
	__u32 width;
	__u32 height;
	__aligned_s64 x;
	__aligned_s64 y;
	__s32 z;
	__u32 border_width;
	__u32 format;
	__u32 opacity;
	__aligned_u64 generation;
	__aligned_u64 frame;
	char title[WINDOW_TITLE_MAX];
};

struct window_ioctl_manager_action{
	__u32 version;
	__u32 action;
	__u32 id;
	__u32 value;
	__aligned_s64 x;
	__aligned_s64 y;
	__u32 width;
	__u32 height;
	__aligned_u64 cookie;
	__u64 reserved[2];
};

struct window_ioctl_manager_snapshot{
	__u32 version;
	__u32 flags;
	__u32 id;
	__u32 format;
	__u32 width;
	__u32 height;
	__u32 stride;
	__u32 reserved0;
	__aligned_u64 data;
	__aligned_u64 capacity;
	__aligned_u64 copied;
	__aligned_u64 frame;
	__aligned_u64 generation;
	__aligned_u64 reserved[3];
};

/*
 * The whole output as it is shown, at its own size. With data 0 only width,
 * height and stride are filled in so the caller can size its buffer; when the
 * mode changes before the copy the call fails with ESTALE.
 */
struct window_ioctl_manager_capture{
	__u32 version;
	__u32 flags;
	__u32 format;
	__u32 width;
	__u32 height;
	__u32 stride;
	__aligned_u64 data;
	__aligned_u64 capacity;
	__aligned_u64 copied;
	__aligned_u64 reserved[4];
};

struct window_ioctl_clipboard_set{
	__u32 version;
	__u32 flags;
	__u32 selection;
	__u32 format;
	__aligned_u64 data;
	__aligned_u64 length;
	__aligned_u64 generation;
	__aligned_u64 reserved[3];
};

struct window_ioctl_clipboard_status{
	__u32 version;
	__u32 flags;
	__u32 selection;
	__u32 format;
	__aligned_u64 generation;
	__aligned_u64 length;
	__u32 owner_window_id;
	__s32 owner_pid;
	__aligned_u64 reserved[3];
};

struct window_ioctl_clipboard_read{
	__u32 version;
	__u32 flags;
	__u32 selection;
	__u32 format;
	__aligned_u64 generation;
	__aligned_u64 data;
	__aligned_u64 capacity;
	__aligned_u64 length;
	__aligned_u64 copied;
	__aligned_u64 reserved[2];
};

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

struct window_ioctl_accessibility_set{
	__u32 version;
	__u32 flags;
	__aligned_u64 nodes;
	__u32 node_count;
	__u32 reserved0;
	__aligned_u64 text;
	__aligned_u64 text_length;
	__aligned_u64 generation;
	__aligned_u64 reserved[2];
};

struct window_ioctl_accessibility_owner{
	__u32 version;
	__u32 flags;
	__aligned_u64 generation;
	__u32 window_count;
	__u32 reserved0;
	__aligned_u64 reserved[3];
};

struct window_ioctl_accessibility_window{
	__u32 version;
	__u32 flags;
	__u32 index;
	__u32 id;
	__s32 owner_pid;
	__u32 reserved0;
	__aligned_u64 generation;
	__aligned_u64 snapshot_generation;
	__aligned_u64 node_count;
	__aligned_u64 text_length;
	__aligned_u64 reserved1;
};

struct window_ioctl_accessibility_read{
	__u32 version;
	__u32 flags;
	__u32 id;
	__u32 reserved0;
	__aligned_u64 generation;
	__aligned_u64 nodes;
	__aligned_u64 node_capacity;
	__aligned_u64 node_count;
	__aligned_u64 text;
	__aligned_u64 text_capacity;
	__aligned_u64 text_length;
	__aligned_u64 reserved[3];
};

struct window_ioctl_accessibility_action{
	__u32 version;
	__u32 flags;
	__u32 id;
	__u32 action;
	__aligned_u64 generation;
	__aligned_u64 node_id;
	__aligned_s64 value;
	__aligned_u64 cookie;
	__aligned_u64 reserved[2];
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
	__aligned_u64 target_frame;
	__aligned_u64 seat_serial;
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

struct window_ioctl_boot_logo{
	__u32 version;
	__u32 flags;
	__aligned_s64 x;
	__aligned_s64 y;
	__u32 size;
	__u32 reserved;
};

#define WINDOW_IOC_MAGIC 'W'

#define WINDOW_IOC_GET_CAPS        _IOR(WINDOW_IOC_MAGIC,0x00,struct window_ioctl_caps)
#define WINDOW_IOC_CREATE          _IOWR(WINDOW_IOC_MAGIC,0x01,struct window_ioctl_create)
#define WINDOW_IOC_DESTROY         _IO(WINDOW_IOC_MAGIC,0x02)
#define WINDOW_IOC_GET_INFO        _IOR(WINDOW_IOC_MAGIC,0x03,struct window_ioctl_info)
#define WINDOW_IOC_MOVE            _IOW(WINDOW_IOC_MAGIC,0x04,struct window_ioctl_position)
#define WINDOW_IOC_RESIZE          _IOWR(WINDOW_IOC_MAGIC,0x05,struct window_ioctl_resize)
#define WINDOW_IOC_SET_BORDER      _IOW(WINDOW_IOC_MAGIC,0x06,struct window_ioctl_border)
#define WINDOW_IOC_SET_VISIBLE     _IOW(WINDOW_IOC_MAGIC,0x07,struct window_ioctl_value)
#define WINDOW_IOC_SET_OPACITY     _IOW(WINDOW_IOC_MAGIC,0x08,struct window_ioctl_value)
#define WINDOW_IOC_RESTACK         _IOW(WINDOW_IOC_MAGIC,0x09,struct window_ioctl_value)
#define WINDOW_IOC_DAMAGE          _IOW(WINDOW_IOC_MAGIC,0x0a,struct window_ioctl_damage)
#define WINDOW_IOC_PRESENT         _IOWR(WINDOW_IOC_MAGIC,0x0b,struct window_ioctl_present)
#define WINDOW_IOC_DESKTOP_CREATE  _IOWR(WINDOW_IOC_MAGIC,0x10,struct window_ioctl_desktop)
#define WINDOW_IOC_DESKTOP_DESTROY _IOW(WINDOW_IOC_MAGIC,0x11,struct window_ioctl_desktop)
#define WINDOW_IOC_DESKTOP_GET     _IOWR(WINDOW_IOC_MAGIC,0x12,struct window_ioctl_desktop)
#define WINDOW_IOC_DESKTOP_ACTIVATE _IOW(WINDOW_IOC_MAGIC,0x13,struct window_ioctl_desktop)
#define WINDOW_IOC_SET_DESKTOP     _IOW(WINDOW_IOC_MAGIC,0x14,struct window_ioctl_desktop)
#define WINDOW_IOC_SET_TITLE       _IOW(WINDOW_IOC_MAGIC,0x15,struct window_ioctl_title)
#define WINDOW_IOC_MANAGER_CLAIM   _IOWR(WINDOW_IOC_MAGIC,0x20,struct window_ioctl_manager)
#define WINDOW_IOC_MANAGER_RELEASE _IOW(WINDOW_IOC_MAGIC,0x21,struct window_ioctl_manager)
#define WINDOW_IOC_MANAGER_STATUS  _IOR(WINDOW_IOC_MAGIC,0x22,struct window_ioctl_manager)
#define WINDOW_IOC_MANAGER_WINDOW  _IOWR(WINDOW_IOC_MAGIC,0x23,struct window_ioctl_window)
#define WINDOW_IOC_MANAGER_ACTION  _IOW(WINDOW_IOC_MAGIC,0x24,struct window_ioctl_manager_action)
#define WINDOW_IOC_MANAGER_SNAPSHOT _IOWR(WINDOW_IOC_MAGIC,0x25,struct window_ioctl_manager_snapshot)
#define WINDOW_IOC_MANAGER_CAPTURE _IOWR(WINDOW_IOC_MAGIC,0x26,struct window_ioctl_manager_capture)
#define WINDOW_IOC_CLIPBOARD_SET   _IOWR(WINDOW_IOC_MAGIC,0x30,struct window_ioctl_clipboard_set)
#define WINDOW_IOC_CLIPBOARD_QUERY _IOWR(WINDOW_IOC_MAGIC,0x31,struct window_ioctl_clipboard_status)
#define WINDOW_IOC_CLIPBOARD_READ  _IOWR(WINDOW_IOC_MAGIC,0x32,struct window_ioctl_clipboard_read)
#define WINDOW_IOC_ACCESSIBILITY_SET _IOWR(WINDOW_IOC_MAGIC,0x40,struct window_ioctl_accessibility_set)
#define WINDOW_IOC_ACCESSIBILITY_CLAIM _IOWR(WINDOW_IOC_MAGIC,0x41,struct window_ioctl_accessibility_owner)
#define WINDOW_IOC_ACCESSIBILITY_RELEASE _IOW(WINDOW_IOC_MAGIC,0x42,struct window_ioctl_accessibility_owner)
#define WINDOW_IOC_ACCESSIBILITY_STATUS _IOR(WINDOW_IOC_MAGIC,0x43,struct window_ioctl_accessibility_owner)
#define WINDOW_IOC_ACCESSIBILITY_WINDOW _IOWR(WINDOW_IOC_MAGIC,0x44,struct window_ioctl_accessibility_window)
#define WINDOW_IOC_ACCESSIBILITY_READ _IOWR(WINDOW_IOC_MAGIC,0x45,struct window_ioctl_accessibility_read)
#define WINDOW_IOC_ACCESSIBILITY_ACTION _IOW(WINDOW_IOC_MAGIC,0x46,struct window_ioctl_accessibility_action)
#define WINDOW_IOC_BLIT2D_FILL          _IOW(WINDOW_IOC_MAGIC,0x50,struct window_ioctl_blit2d)
#define WINDOW_IOC_BLIT2D_STATUS        _IOR(WINDOW_IOC_MAGIC,0x51,struct window_ioctl_blit2d_status)
#define WINDOW_IOC_BOOT_LOGO            _IOW(WINDOW_IOC_MAGIC,0x60,struct window_ioctl_boot_logo)

#endif
