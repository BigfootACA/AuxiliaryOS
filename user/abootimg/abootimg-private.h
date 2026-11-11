/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_ABOOTIMG_PRIVATE_H
#define AUXILIARYOS_USER_ABOOTIMG_PRIVATE_H

#include"abootimg-image.h"
#include<gui/lvgl-material.h>
#include<lvgl.h>
#include<sys/window.h>

typedef struct abootimg_ui abootimg_ui;

struct abootimg_ui{
	const char*title;
	const char*initial_path;
	lv_obj_t*screen;
	lv_obj_t*status;
	lv_obj_t*dialog;
	lv_obj_t*dialog_error;
	lv_obj_t*image_path;
	lv_obj_t*name;
	lv_obj_t*cmdline;
	lv_obj_t*kernel_path;
	lv_obj_t*initrd_path;
	lv_obj_t*second_path;
	lv_obj_t*dtbo_path;
	lv_obj_t*dtb_path;
	lv_obj_t*version;
	lv_obj_t*page_size;
	abootimg_image image;
	bool loaded;
};

extern void abootimg_ui_init(abootimg_ui*ui);
extern void abootimg_ui_destroy(abootimg_ui*ui);
extern void abootimg_ui_build(lv_obj_t*screen,void*opaque);
extern int abootimg_ui_event(const struct window_event*event,void*opaque);

#endif
