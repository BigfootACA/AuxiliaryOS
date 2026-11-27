/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_LVGL_EVDEV_H
#define AUXILIARYOS_GUI_LVGL_EVDEV_H

#include<gui/lvgl-window.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#include<linux/input.h>

typedef struct aux_lv_evdev aux_lv_evdev;
typedef int(*aux_lv_evdev_event_handler_fn)(
	void*opaque,aux_lv_evdev*input,const struct input_event*event
);

struct aux_lv_evdev{
	int fd;
	char*path;
	uint32_t width;
	uint32_t height;
	struct input_id device_id;
	int32_t abs_x_min;
	int32_t abs_x_max;
	int32_t abs_y_min;
	int32_t abs_y_max;
	bool has_abs;
	bool has_rel;
	int32_t gamepad_minimum[ABS_MAX+1];
	int32_t gamepad_maximum[ABS_MAX+1];
	bool gamepad_abs_valid[ABS_MAX+1];
	bool is_gamepad;
	bool is_touchscreen;
	bool touch_frame_active;
	int32_t pending_x;
	int32_t pending_y;
	/* Relative movement is scaled by this percentage (100 = raw delta). */
	uint32_t pointer_scale;
	int64_t pointer_remainder_x;
	int64_t pointer_remainder_y;
	bool pending_pressed;
	bool pending;
	int64_t pending_wheel;
	int64_t pending_wheel_hi_res;
	int64_t pending_hwheel;
	int64_t pending_hwheel_hi_res;
	int64_t pending_dial;
	bool touch_active;
	uint32_t touch_slot;
	uint32_t current_slot;
	uint8_t partial[sizeof(struct input_event)];
	size_t partial_size;
	uint64_t event_sequence;
	uint64_t retry_after_ms;
	uint32_t forwarded_gamepad_window_id;
	uint32_t forwarded_touch_window_id;
	uint8_t gamepad_keys[(KEY_MAX+8U)/8U];
	uint8_t gamepad_axes[(ABS_MAX+8U)/8U];
	int32_t gamepad_axis_values[ABS_MAX+1U];
	int32_t gamepad_axis_neutral[ABS_MAX+1U];
	int(*key_handler)(void*opaque,uint16_t code,int32_t value);
	void*key_handler_opaque;
	int(*axis_handler)(void*opaque,uint16_t code,int32_t value);
	void*axis_handler_opaque;
	aux_lv_evdev_event_handler_fn event_handler;
	void*event_handler_opaque;
};

extern int aux_lv_evdev_open(
	aux_lv_evdev*input,const char*path,uint32_t width,uint32_t height
);
/* Scale relative pointer deltas; 100 leaves them unchanged. Out-of-range values clamp. */
extern void aux_lv_evdev_set_pointer_scale(aux_lv_evdev*input,uint32_t percent);
extern void aux_lv_evdev_set_key_handler(
	aux_lv_evdev*input,int(*handler)(void*opaque,uint16_t code,int32_t value),void*opaque
);
extern void aux_lv_evdev_set_event_handler(
	aux_lv_evdev*input,
	aux_lv_evdev_event_handler_fn handler,
	void*opaque
);
extern void aux_lv_evdev_disconnect(aux_lv_evdev*input);
extern int aux_lv_evdev_reopen(aux_lv_evdev*input);
extern void aux_lv_evdev_close(aux_lv_evdev*input);
extern int aux_lv_evdev_poll(aux_lv_evdev*input,aux_lv_window*window);

#endif
