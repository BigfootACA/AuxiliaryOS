/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_LVGL_EVDEV_H
#define AUXILIARYOS_GUI_LVGL_EVDEV_H

#include<gui/lvgl-window.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#include<linux/input.h>

struct aux_lv_evdev{
	int fd;
	uint32_t width;
	uint32_t height;
	int32_t abs_x_min;
	int32_t abs_x_max;
	int32_t abs_y_min;
	int32_t abs_y_max;
	bool has_abs;
	bool has_rel;
	bool gamepad;
	int32_t gamepad_minimum[ABS_MAX+1];
	int32_t gamepad_maximum[ABS_MAX+1];
	bool gamepad_abs_valid[ABS_MAX+1];
	int32_t pending_x;
	int32_t pending_y;
	bool pending_pressed;
	bool pending;
	int64_t pending_wheel;
	int64_t pending_wheel_hi_res;
	int64_t pending_hwheel;
	int64_t pending_hwheel_hi_res;
	bool touch_active;
	uint32_t touch_slot;
	uint32_t current_slot;
	uint8_t partial[sizeof(struct input_event)];
	size_t partial_size;
	int(*key_handler)(void*opaque,uint16_t code,int32_t value);
	void*key_handler_opaque;
	int(*event_handler)(void*opaque,uint16_t type,uint16_t code,int32_t value);
	void*event_handler_opaque;
};

typedef struct aux_lv_evdev aux_lv_evdev;

extern int aux_lv_evdev_open(
	aux_lv_evdev*input,const char*path,uint32_t width,uint32_t height
);
extern void aux_lv_evdev_set_key_handler(
	aux_lv_evdev*input,int(*handler)(void*opaque,uint16_t code,int32_t value),void*opaque
);
extern void aux_lv_evdev_set_event_handler(
	aux_lv_evdev*input,
	int(*handler)(void*opaque,uint16_t type,uint16_t code,int32_t value),
	void*opaque
);
extern void aux_lv_evdev_close(aux_lv_evdev*input);
extern int aux_lv_evdev_poll(aux_lv_evdev*input,aux_lv_window*window);

#endif
