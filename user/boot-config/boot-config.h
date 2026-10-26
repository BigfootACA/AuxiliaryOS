/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_BOOT_CONFIG_H
#define AUXILIARYOS_USER_BOOT_CONFIG_H

#include<bcdedit.h>
#include<gui/lvgl-app-host.h>
#include<lvgl.h>

#define BOOT_CONFIG_PATH_MAX 1024U
#define BOOT_CONFIG_TEXT_MAX 512U

typedef enum boot_config_dialog_kind{
	BOOT_CONFIG_DIALOG_NONE,
	BOOT_CONFIG_DIALOG_CREATE,
	BOOT_CONFIG_DIALOG_COPY,
	BOOT_CONFIG_DIALOG_DESCRIPTION,
	BOOT_CONFIG_DIALOG_PATH,
	BOOT_CONFIG_DIALOG_DEVICE,
	BOOT_CONFIG_DIALOG_TIMEOUT,
	BOOT_CONFIG_DIALOG_OPEN,
}boot_config_dialog_kind;

typedef struct boot_config_app{
	bcd_store*store;
	bool open;
	char path[BOOT_CONFIG_PATH_MAX];
	char selected[40];
	char status[256];
	bcd_object**order;
	size_t order_count;
	lv_obj_t*screen;
	lv_obj_t*list;
	lv_obj_t*detail;
	lv_obj_t*dialog;
	lv_obj_t*input;
	boot_config_dialog_kind dialog_kind;
	bcd_object*edit_object;
	bool pending;
}boot_config_app;

extern int boot_config_init(boot_config_app*app,const char*path);
extern int boot_config_open(boot_config_app*app,const char*path);
extern void boot_config_destroy(boot_config_app*app);
extern void boot_config_build(lv_obj_t*screen,void*opaque);

#endif
