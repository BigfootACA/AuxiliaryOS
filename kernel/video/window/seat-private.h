/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_VIDEO_WINDOW_SEAT_PRIVATE_H
#define KERNEL_VIDEO_WINDOW_SEAT_PRIVATE_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/interaction/input/input.h>
#include<kernel/task/ktimer.h>
#include<kernel/video/seat.h>
#include"window-private.h"

#define WINDOW_SEAT_INITIAL_INPUTS 16U
#define WINDOW_SEAT_MAX_TOUCH_SLOTS INPUT_MT_MAX_SLOTS
#define WINDOW_SEAT_MAX_BUTTON_EVENTS 16U
#define WINDOW_SEAT_MAX_QUEUED_EVENTS 640U
#define WINDOW_SEAT_GESTURE_MAX_EVENTS 32U

typedef struct window_seat_touch window_seat_touch;
typedef struct window_seat_source window_seat_source;
typedef struct window_seat_batch window_seat_batch;
typedef struct window_seat_axis window_seat_axis;
typedef struct window_seat_touchpad_motion window_seat_touchpad_motion;
typedef struct window_seat_touchpad_contact window_seat_touchpad_contact;
typedef struct window_seat_touchpad_handoff window_seat_touchpad_handoff;
typedef struct window_seat_ime window_seat_ime;
struct window_client;

struct window_seat_ime{
	window*target;
	window*overlay;
	struct window_client*manager;
	struct window_client*target_client;
	struct window_client*overlay_client;
	uint64_t field;
	uint64_t generation;
};

typedef struct window_seat_ime_source window_seat_ime_source;

struct window_seat_ime_source{
	input_dev*device;
	uint64_t id;
	input_ime_role role;
};
typedef struct window_seat_gesture window_seat_gesture;

struct window_seat_axis{
	input_event_data legacy_change;
	input_event_data high_resolution_change;
	int64_t legacy;
	int64_t high_resolution;
	bool legacy_seen;
	bool high_resolution_seen;
};

struct window_seat_touchpad_motion{
	input_event_data pointer;
	input_event_data vertical;
	input_event_data horizontal;
	/* A tap: the press of the button it clicks, code 0 when there was none. */
	input_event_data tap;
	int64_t dx;
	int64_t dy;
};

struct window_seat_touchpad_contact{
	int64_t x;
	int64_t y;
	int tracking_id;
	uint64_t contact_generation;
	int tool_type;
	bool active;
	bool x_valid;
	bool y_valid;
};

struct window_seat_touchpad_handoff{
	window_seat_touchpad_contact contacts[WINDOW_SEAT_MAX_TOUCH_SLOTS];
	input_event_data input;
	int64_t x;
	int64_t y;
	unsigned current_slot;
};

struct window_seat_touch{
	window_info target_info;
	input_event_data change;
	int64_t global_x;
	int64_t global_y;
	/* Last position on the scanout, as the device reports it before the output rotation. */
	int64_t panel_x;
	int64_t panel_y;
	bool panel_x_valid;
	bool panel_y_valid;
	int tracking_id;
	uint64_t contact_generation;
	int tool_type;
	uint32_t target_id;
	uint32_t region;
	bool active;
	bool delivered;
	bool target_valid;
	bool x_valid;
	bool y_valid;
	bool position_changed;
	bool down_pending;
	bool up_pending;
	bool cancel_pending;
	bool terminal_pending;
	uint64_t delivered_gesture;
	input_dev*delivered_gesture_source;
};

struct window_seat_gesture{
	window_seat_source*source;
	/* Contact slots are keyed globally so one gesture can span touch devices. */
	window_seat_source*contact_source[WINDOW_SEAT_MAX_TOUCH_SLOTS];
	uint32_t contact_slot[WINDOW_SEAT_MAX_TOUCH_SLOTS];
	window_seat_gesture_owner owner;
	window_seat_gesture_owner stream_owner;
	window_seat_event prefix[WINDOW_SEAT_GESTURE_MAX_EVENTS];
	window_seat_gesture_region regions[WINDOW_SEAT_GESTURE_MAX_REGIONS];
	uint64_t stream;
	uint64_t generation;
	uint64_t deadline_ms;
	uint64_t claimed_deadline_ms;
	uint64_t focus_generation;
	uint64_t contact_generation[WINDOW_SEAT_MAX_TOUCH_SLOTS];
	uint64_t target_frame;
	uint64_t target_generation;
	uint32_t target_id;
	window_info target_info;
	uint32_t focus_id;
	uint32_t locks;
	uint32_t slots;
	uint32_t delivered_slots;
	uint32_t quarantine_slots;
	unsigned prefix_count;
	size_t region_count;
	bool active;
	bool claimed;
	/* Configuration survives stream clear; this is copied into provisional. */
	bool provisional_mode;
	bool provisional;
};

struct window_seat_source{
	input_dev*device;
	uint64_t source_instance;
	window_seat_touch touches[WINDOW_SEAT_MAX_TOUCH_SLOTS];
	window_info stylus_target_info;
	input_event_data buttons[WINDOW_SEAT_MAX_BUTTON_EVENTS];
	input_event_data pointer_change;
	input_event_data touchpad_change;
	input_event_data stylus_change;
	input_event_data dial_change;
	int64_t dial_steps;
	int absolute_dial_value;
	bool absolute_dial_seen;
	window_seat_axis vertical_axis;
	window_seat_axis horizontal_axis;
	int64_t relative_x;
	int64_t relative_y;
	int64_t touchpad_sum_x;
	int64_t touchpad_sum_y;
	int64_t touchpad_remainder_x;
	int64_t touchpad_remainder_y;
	int64_t touchpad_pointer_x;
	int64_t touchpad_pointer_y;
	int64_t touchpad_boundary_x;
	int64_t touchpad_boundary_y;
	/* Where each contact of the current tap candidate came down. */
	int64_t touchpad_tap_x[WINDOW_SEAT_MAX_TOUCH_SLOTS];
	int64_t touchpad_tap_y[WINDOW_SEAT_MAX_TOUCH_SLOTS];
	uint64_t touchpad_tap_start_ms;
	uint64_t next_contact_generation;
	uint64_t source_generation;
	int absolute_x;
	int absolute_y;
	int64_t stylus_x;
	int64_t stylus_y;
	uint32_t pressed_buttons;
	uint32_t stylus_pressure;
	uint32_t stylus_target_id;
	uint32_t stylus_region;
	int32_t stylus_tilt_x;
	int32_t stylus_tilt_y;
	uint32_t gesture_quarantine_slots;
	uint32_t gesture_replay_slots;
	uint32_t touchpad_scroll_mask;
	uint32_t touchpad_pointer_mask;
	uint32_t touchpad_tap_seen;
	int gamepad_x_direction;
	int gamepad_y_direction;
	int32_t gamepad_hat_x;
	int32_t gamepad_hat_y;
	unsigned char ime_consumed[KEY_MAX+1U];
	unsigned touchpad_tap_fingers;
	unsigned button_count;
	unsigned current_slot;
	bool absolute_x_changed;
	bool absolute_y_changed;
	bool stylus_x_valid;
	bool stylus_y_valid;
	bool pointer_changed;
	bool direct;
	bool trusted_direct;
	bool multitouch;
	bool touchpad_multitouch;
	bool touchpad_pointer_active;
	bool touchpad_scroll_active;
	bool touchpad_boundary_valid;
	bool touchpad_tap_tracking;
	bool touchpad_tap_possible;
	bool gamepad;
	bool stylus;
	bool stylus_in_range;
	bool stylus_tip;
	bool stylus_eraser;
	bool stylus_barrel;
	bool stylus_changed;
	bool stylus_down_pending;
	bool stylus_up_pending;
	bool stylus_cancel_pending;
	bool stylus_target_valid;
	bool stylus_delivered;
	bool used;
	uint32_t ime_roles;
	uint64_t ime_id;
};

struct window_seat{
	window_compositor*compositor;
	window_desktop*desktop;
	window_seat_event_fn event;
	void*data;
	window_seat_event events[WINDOW_SEAT_MAX_QUEUED_EVENTS];
	window_seat_source*sources;
	window_seat_gesture gesture;
	window_seat_ime ime;
	ktimer gesture_timer;
#ifdef CONFIG_FULL_SELFTEST
	uint64_t gesture_test_clock_ms;
#endif
	size_t source_capacity;
	window_info keyboard_focus_info;
	window_info pointer_focus_info;
	window_info pointer_grab_info;
	int64_t pointer_x;
	int64_t pointer_y;
	uint32_t keyboard_focus_id;
	uint32_t pointer_focus_id;
	uint32_t pointer_grab_id;
	uint32_t pointer_focus_region;
	uint32_t pointer_grab_region;
	unsigned pointer_button_count;
	unsigned active_touches;
	unsigned input_count;
	unsigned event_tail;
	unsigned event_count;
	uint64_t next_serial;
	uint64_t next_source_instance;
	uint64_t next_gesture;
	uint64_t next_source_generation;
	uint64_t focus_generation;
	uint64_t attach_generation;
	uint64_t input_revision;
	uint32_t seat_id;
	window_seat_ime_source ime_sources[WINDOW_SEAT_INPUT_MODE_MAX];
	unsigned ime_source_count;
	/* WINDOW_LOCK_*, toggled by lock keys from any keyboard of the seat. */
	uint32_t locks;
	/* The keyboard LEDs still have to show locks; done outside the compositor lock. */
	bool leds_pending;
	bool keyboard_focus_valid;
	bool pointer_focus_valid;
	bool pointer_grab_valid;
	bool pointer_placed;
	/* A pointing device, not touch, moved the pointer last. */
	bool pointer_visible;
	bool dispatching;
	bool stopping;
	bool registered;
	/* Stable virtual pointer source used by trusted seat brokers. */
	input_dev injected_pointer;
	bool injected_pointer_ready;
};

struct window_seat_batch{
	window_seat*seat;
	size_t count;
	bool overflow;
	bool dispatch;
};

extern bool window_seat_valid_locked(window_seat*seat);
extern void window_seat_reset_absolute_dials_locked(window_seat*seat);
extern void window_seat_reset_absolute_dials(window_seat*seat);
extern void window_seat_axis_accumulate(
	window_seat_axis*axis,const input_event_data*input
);
extern bool window_seat_axis_resolve(
	const window_seat_axis*axis,int64_t*value,input_event_data*change
);
extern void window_seat_axis_reset(window_seat_axis*axis);
extern int64_t window_seat_map_axis(
	input_dev*device,unsigned code,int value,size_t extent
);
extern void window_seat_touchpad_reset(window_seat_source*source);
extern int window_seat_touchpad_route_abs(
	window_seat_source*source,const input_event_data*input
);
extern bool window_seat_touchpad_frame(
	window_seat_source*source,size_t width,size_t height,
	window_seat_touchpad_motion*motion
);
extern bool window_seat_take_touchpad_handoff(
	window_seat*seat,input_dev*device,window_seat_touchpad_handoff*handoff
);
extern int window_seat_accept_touchpad_handoff(
	window_seat*seat,input_dev*device,const window_seat_touchpad_handoff*handoff
);
extern int window_seat_add_input(window_seat*seat,input_dev*device);
extern int window_seat_assign_input_role_locked(
	window_seat*seat,input_dev*device,input_ime_role role
);
extern int window_seat_unassign_input_role_locked(
	window_seat*seat,input_dev*device,input_ime_role role
);
extern int window_seat_assign_input_locked(window_seat*seat,input_dev*device);
extern int window_seat_unassign_input_locked(window_seat*seat,input_dev*device);
extern bool window_input_device_targets_output(
	input_dev*device,unsigned output_index,unsigned default_index
);
extern int window_seat_window_info_locked(
	window_seat*seat,uint32_t id,window_info*info
);
extern int window_seat_visible_info_locked(window_seat*seat,window*win,window_info*info);
extern bool window_seat_batch_add(
	window_seat_batch*batch,const window_seat_event*event
);
extern void window_seat_gesture_reset_locked(
	window_seat*seat,window_seat_batch*batch
);
extern void window_seat_gesture_expire_locked(
	window_seat*seat,window_seat_batch*batch
);
extern void window_seat_gesture_timer_fn(ktimer*timer);
extern int window_seat_gesture_target_overflow(
	window_seat*seat,const window_seat_event*event
);
extern window_seat_event window_seat_event_create(
	window_seat*seat,window_seat_event_type type,input_dev*source,
	const input_event_data*input
);
extern void window_seat_fill_target(
	window_seat_event*event,const window_info*target,
	int64_t global_x,int64_t global_y,uint32_t region
);
extern void window_seat_batch_arm_locked(
	window_seat*seat,window_seat_batch*batch
);
extern void window_seat_dispatch(window_seat*seat,window_seat_batch*batch);
extern void window_seat_focus_locked(
	window_seat*seat,const window_info*target,
	input_dev*source,const input_event_data*input,window_seat_batch*batch
);
extern void window_seat_validate_targets_locked(
	window_seat*seat,input_dev*source,
	const input_event_data*input,window_seat_batch*batch
);
extern int window_seat_refresh_locked(
	window_seat*seat,window_seat_batch*batch
);
extern void window_seat_pointer_update_locked(
	window_seat*seat,int64_t x,int64_t y,
	input_dev*source,const input_event_data*input,
	bool motion,window_seat_batch*batch
);
extern void window_seat_pointer_cancel_locked(
	window_seat*seat,input_dev*source,
	const input_event_data*input,window_seat_batch*batch
);
extern void window_seat_pointer_leave_locked(
	window_seat*seat,input_dev*source,
	const input_event_data*input,window_seat_batch*batch
);
extern void window_seat_validate_stylus_locked(
	window_seat*seat,bool desktop_changed,
	const input_event_data*input,window_seat_batch*batch
);
extern void window_seat_cancel_touch_locked(
	window_seat*seat,window_seat_source*source,unsigned slot,
	const input_event_data*input,window_seat_batch*batch
);
extern int window_seat_route_pointer_position(
	window_seat*seat,int64_t x,int64_t y,input_dev*source,
	const input_event_data*input,bool motion
);
extern int window_seat_depart_pointer(
	window_seat*seat,input_dev*source,const input_event_data*input
);
extern int window_seat_shutdown(window_seat*seat);

#endif
