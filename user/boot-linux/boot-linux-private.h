/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_BOOT_LINUX_PRIVATE_H
#define AUXILIARYOS_USER_BOOT_LINUX_PRIVATE_H

#include"boot-linux.h"
#include<gui/lvgl-material.h>
#include<lvgl.h>
#include<sys/window.h>

typedef struct boot_linux_ui boot_linux_ui;

struct boot_linux_ui{
	const char*title;
	lv_obj_t*screen;
	lv_obj_t*status;
	lv_obj_t*kernel;
	lv_obj_t*initrd;
	lv_obj_t*dtb;
	lv_obj_t*cmdline;
	lv_obj_t*use_initrd;
	lv_obj_t*use_dtb;
	lv_obj_t*dialog;
	lv_obj_t*dialog_error;
	linux_boot_config config;
};

extern void boot_linux_ui_init(boot_linux_ui*ui);
extern void boot_linux_ui_destroy(boot_linux_ui*ui);
extern void boot_linux_ui_build(lv_obj_t*screen,void*opaque);
extern int boot_linux_ui_event(const struct window_event*event,void*opaque);

#endif
