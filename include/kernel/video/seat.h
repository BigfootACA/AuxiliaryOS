/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel window input-seat and event-routing interfaces.
 */

#ifndef _KERNEL_VIDEO_SEAT_H
#define _KERNEL_VIDEO_SEAT_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/interaction/input/input.h>
#include<kernel/video/window.h>

#define WINDOW_SEAT_TARGET_NONE UINT32_MAX

typedef struct window_seat window_seat;
typedef struct window_seat_event window_seat_event;
typedef struct window_seat_state window_seat_state;
typedef struct window_seat_gesture_region window_seat_gesture_region;
typedef struct window_seat_gesture_owner window_seat_gesture_owner;
typedef struct window_seat_input_mode window_seat_input_mode;
typedef struct window_seat_input_modes window_seat_input_modes;
typedef enum window_seat_event_type window_seat_event_type;

#define WINDOW_SEAT_INPUT_MODE_MAX 64U

enum window_seat_event_type{
	WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_IN,
	WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_OUT,
	WINDOW_SEAT_EVENT_KEYBOARD_KEY,
	WINDOW_SEAT_EVENT_KEYBOARD_RESET,
	WINDOW_SEAT_EVENT_GAMEPAD,
	WINDOW_SEAT_EVENT_POINTER_ENTER,
	WINDOW_SEAT_EVENT_POINTER_LEAVE,
	WINDOW_SEAT_EVENT_POINTER_MOTION,
	WINDOW_SEAT_EVENT_POINTER_BUTTON,
	WINDOW_SEAT_EVENT_POINTER_AXIS,
	WINDOW_SEAT_EVENT_POINTER_CANCEL,
	WINDOW_SEAT_EVENT_TOUCH_DOWN,
	WINDOW_SEAT_EVENT_TOUCH_MOTION,
	WINDOW_SEAT_EVENT_TOUCH_UP,
	WINDOW_SEAT_EVENT_TOUCH_CANCEL,
	WINDOW_SEAT_EVENT_STYLUS_DOWN,
	WINDOW_SEAT_EVENT_STYLUS_MOTION,
	WINDOW_SEAT_EVENT_STYLUS_UP,
	WINDOW_SEAT_EVENT_STYLUS_CANCEL,
	WINDOW_SEAT_EVENT_ROTARY,
	WINDOW_SEAT_EVENT_DEVICE_INPUT,
	/* A private manager stream; never translated to an application event. */
	WINDOW_SEAT_EVENT_GESTURE,
};

enum window_seat_gesture_kind{
	WINDOW_SEAT_GESTURE_BEGIN,
	WINDOW_SEAT_GESTURE_UPDATE,
	WINDOW_SEAT_GESTURE_END,
	WINDOW_SEAT_GESTURE_RESET,
};

#define WINDOW_SEAT_GESTURE_MAX_REGIONS 32U

struct window_seat_gesture_region{
	int64_t x;
	int64_t y;
	uint64_t width;
	uint64_t height;
};

/* G1-private owner stamp; G3 is the only stage allowed to publish a caller. */
struct window_seat_gesture_owner{
	const void*identity;
	uint64_t generation;
};

struct window_seat_event{
	uint64_t serial;
	window_seat_event_type type;
	input_event_data input;
	input_id source_id;
	uint64_t source_instance;
	window_info target;
	uint32_t source_kind;
	int64_t global_x;
	int64_t global_y;
	int64_t local_x;
	int64_t local_y;
	uint32_t region;
	uint32_t slot;
	/* WINDOW_LOCK_* of the seat when the event was made. */
	uint32_t locks;
	uint32_t stylus_flags;
	uint32_t stylus_pressure;
	int32_t stylus_tilt_x;
	int32_t stylus_tilt_y;
	uint64_t gesture;
	uint64_t gesture_generation;
	uint64_t gesture_revision;
	uint64_t contact_generation;
	uint64_t source_generation;
	const void*gesture_owner;
	/* Private source identity used to fail closed after a client queue error. */
	input_dev*gesture_source;
	bool gesture_target;
	/* This contact was passed to the app after the manager deadline. */
	bool gesture_replay;
	uint32_t gesture_kind;
	uint32_t gesture_contact_type;
	bool has_source;
	bool has_target;
	bool target_only;
};

struct window_seat_state{
	int64_t pointer_x;
	int64_t pointer_y;
	uint64_t focus_serial;
	uint32_t keyboard_focus_id;
	uint32_t pointer_focus_id;
	uint32_t pointer_grab_id;
	unsigned pointer_button_count;
	unsigned active_touches;
	unsigned input_count;
	bool pointer_placed;
	bool pointer_visible;
};

struct window_seat_input_mode{
	uint64_t id;
	input_ime_role role;
};

struct window_seat_input_modes{
	uint64_t attach_generation;
	uint64_t input_revision;
	uint32_t seat;
	unsigned count;
	window_seat_input_mode sources[WINDOW_SEAT_INPUT_MODE_MAX];
};

/*
 * Event callbacks run synchronously and may reenter the seat. The seat does
 * not hold the compositor lock while invoking them, but routing may originate
 * in IRQ context, so callbacks must remain nonblocking. The event pointer is
 * valid only for the duration of the callback; its contents are a snapshot.
 */
typedef void(*window_seat_event_fn)(
	window_seat*seat,const window_seat_event*event,void*data
);

extern int window_seat_create(
	window_compositor*compositor,window_seat_event_fn event,
	void*data,window_seat**result
);
extern int window_seat_destroy(window_seat*seat);
extern int window_seat_get_state(window_seat*seat,window_seat_state*state);
/* Whether keys go to win now: it is shown, on the active desktop and past any modal window. */
extern bool window_seat_keyboard_focused(window_seat*seat,window*win);
/* Revalidate and retarget cached seat state after a committed scene change. */
extern int window_seat_refresh(window_seat*seat);
extern int window_seat_set_keyboard_focus(window_seat*seat,window*win);
extern int window_seat_clear_keyboard_focus(window_seat*seat);
extern int window_seat_set_keyboard_focusable(window_seat*seat,window*win,bool focusable,bool*changed);
/* Replace the kernel-stamped output manager owner and cancel its old stream. */
extern int window_seat_set_gesture_owner(
	window_seat*seat,const window_seat_gesture_owner*owner
);
/* Install the output-local candidate rectangles; an empty list disables the gate. */
extern int window_seat_set_gesture_regions(
	window_seat*seat,const window_seat_gesture_region*regions,size_t count,
	bool provisional,const window_seat_gesture_owner*owner
);
/* Resolve the one pending stream before its retained prefix is delivered. */
extern int window_seat_resolve_gesture(
	window_seat*seat,uint64_t gesture,bool claim,
	const window_seat_gesture_owner*owner
);
/* Fail closed when the directed manager queue cannot retain a gesture event. */
extern int window_seat_gesture_manager_overflow(
	window_seat*seat,const window_seat_gesture_owner*owner
);
extern int window_seat_inject_key(window_seat*seat,uint32_t keycode,bool pressed);
extern int window_seat_inject_device_input(
	window_seat*seat,window*target,const input_event_data*input,
	uint32_t source_kind, const input_id *source_id, bool allow_unfocused
);
/* Route a trusted relative touchpad event through the output seat. */
extern int window_seat_inject_pointer_input(
	window_seat*seat,window*target,const input_event_data*input
);
/* Inject a key to a visible target without changing the seat keyboard focus. */
extern int window_seat_inject_key_to_window(
	window_seat*seat,window*target,uint32_t keycode,bool pressed
);
/* Input capabilities for this display, used to select its shell policy. */
extern bool window_seat_has_touch(window_seat*seat,unsigned output_index);
extern bool window_seat_has_stylus(window_seat*seat,unsigned output_index);
/* TOUCH_CANCEL for every touch on win, whose rest then goes nowhere. */
extern int window_seat_cancel_touches(window_seat*seat,window*win);
extern int window_seat_cancel_stylus(window_seat*seat,window*win);
/* Takes what is held, and with keyboard the focus, away from every window but keep. */
extern void window_seat_revoke_input(window_seat*seat,const window*keep,bool keyboard);
extern int window_seat_set_pointer_position(window_seat*seat,int64_t x,int64_t y);
/* Assign only the source's classified IME roles; ordinary input is unchanged. */
extern int window_seat_assign_input_role(
	window_seat*seat,input_dev*source,input_ime_role role
);
extern int window_seat_unassign_input_role(
	window_seat*seat,input_dev*source,input_ime_role role
);
extern int window_seat_assign_input(window_seat*seat,input_dev*source);
extern int window_seat_unassign_input(window_seat*seat,input_dev*source);
extern int window_seat_get_input_modes(
	window_seat*seat,window_seat_input_modes*modes
);
/* A routed source must remain alive until window_seat_remove_input(). */
extern int window_seat_route_input(
	window_seat*seat,input_dev*source,const input_event_data*event
);
extern int window_seat_remove_input(window_seat*seat,input_dev*source);

/*
 * Bind an absolute or direct input source to a stable /kernel/window/N output.
 * Relative pointer sources use the binding as their initial output and may
 * subsequently cross the horizontally ordered output topology. Rebinding or
 * unbinding a direct source with active contacts returns EBUSY.
 */
extern int window_input_bind_output(input_dev*source,unsigned output_index);
extern int window_input_unbind_output(input_dev*source);
/* The output a source was explicitly bound to; ENOENT when it is not bound. */
extern int window_input_bound_output(input_dev*source,unsigned*output_index);
#define WINDOW_INPUT_NO_OUTPUT ((unsigned)-1)
/* Keep a touchpad in evdev while temporarily removing it from window seats. */
extern int window_input_set_touchpad_grab(
	const input_id*source_id,bool grabbed
);
/* The same, remembering who holds the grab. */
extern int window_input_set_touchpad_grab_owned(
	const input_id*source_id,bool grabbed,const void*owner
);
/* Gives every seat back what owner still holds, as it goes. */
extern void window_input_release_touchpads(const void*owner);
#ifdef CONFIG_FULL_SELFTEST
/* Selftest only: whether the window layer would take device as a pointer and as a key source. */
extern int window_input_test_classify(input_dev*device,bool*pointer,bool*keyboard);
#endif

#endif
