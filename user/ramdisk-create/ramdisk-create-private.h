/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_RAMDISK_CREATE_PRIVATE_H
#define AUXILIARYOS_USER_RAMDISK_CREATE_PRIVATE_H

#include"ramdisk-create.h"
#include<gui/lvgl-material.h>
#include<lvgl.h>
#include<sys/window.h>

typedef struct ramdisk_create_ui ramdisk_create_ui;

extern bool ramdisk_create_test_fail_fsync;
extern bool ramdisk_create_test_fail_dirsync;
extern int ramdisk_create_test_gate_read;
extern int ramdisk_create_test_gate_write;

struct ramdisk_create_ui{
	const char*title;
	const char*initial_image;
	lv_obj_t*screen;
	lv_obj_t*status;
	lv_obj_t*image;
	lv_obj_t*output;
	lv_obj_t*size;
	lv_obj_t*use_image;
	ramdisk_create_config config;
};

extern void ramdisk_create_ui_init(ramdisk_create_ui*ui);
extern void ramdisk_create_ui_build(lv_obj_t*screen,void*opaque);
extern int ramdisk_create_ui_collect(
	ramdisk_create_ui*ui,ramdisk_create_config*config,
	char*error,size_t length
);
extern int ramdisk_create_ui_event(const struct window_event*event,void*opaque);

#endif
