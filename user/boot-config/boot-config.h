/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_BOOT_CONFIG_H
#define AUXILIARYOS_USER_BOOT_CONFIG_H

#include"../bootmenu/boot-item.h"
#include"store.h"
#include<bcdedit.h>
#include<gui/lvgl-app-host.h>
#include<lvgl.h>

typedef enum boot_config_dialog_kind{
	BOOT_CONFIG_DIALOG_NONE,
	BOOT_CONFIG_DIALOG_CREATE,
	BOOT_CONFIG_DIALOG_COPY,
	BOOT_CONFIG_DIALOG_DESCRIPTION,
	BOOT_CONFIG_DIALOG_PATH,
	BOOT_CONFIG_DIALOG_DEVICE,
	BOOT_CONFIG_DIALOG_LOCALE,
	BOOT_CONFIG_DIALOG_TIMEOUT,
	BOOT_CONFIG_DIALOG_OPEN,
	BOOT_CONFIG_DIALOG_APP_ITEM,
	BOOT_CONFIG_DIALOG_INFO,
	BOOT_CONFIG_DIALOG_BOOT_DATA,
}boot_config_dialog_kind;

typedef struct boot_config_app{
	bcd_store*store;
	bool open;
	char path[BOOT_CONFIG_PATH_MAX];
	char selected[40];
	/* Which appearance of it in the order is selected. */
	size_t occurrence;
	char status[256];
	bcd_object**order;
	size_t order_count;
	lv_obj_t*screen;
	lv_obj_t*list;
	lv_obj_t*detail;
	lv_obj_t*dialog;
	lv_obj_t*input;
	lv_obj_t*dialog_error;
	lv_obj_t*app_item_select;
	lv_obj_t*app_item_title;
	lv_obj_t*app_item_path;
	lv_obj_t*app_item_root;
	lv_obj_t*app_item_language;
	lv_obj_t*app_item_inherited;
	lv_obj_t*app_item_pass_count;
	lv_obj_t*app_item_failure_count;
	lv_obj_t*app_item_resume_custom;
	lv_obj_t*app_item_resume_debug;
	lv_obj_t*info_description;
	lv_obj_t*info_timeout;
	lv_obj_t*info_language;
	lv_obj_t*info_boot_menu;
	lv_obj_t*info_integrity;
	lv_obj_t*info_no_error;
	lv_obj_t*info_attempt_resume;
	lv_obj_t*info_process_actions;
	lv_obj_t*info_persist_sequence;
	lv_obj_t*info_advanced_options;
	lv_obj_t*info_options_edit;
	lv_obj_t*info_default;
	lv_obj_t*info_resume;
	lv_obj_t*info_display_order;
	lv_obj_t*info_boot_sequence;
	lv_obj_t*info_tools_order;
	lv_obj_t*data_element;
	lv_obj_t*data_type;
	lv_obj_t*data_disk;
	lv_obj_t*data_partition;
	lv_obj_t*data_signature;
	lv_obj_t*data_offset;
	lv_obj_t*data_container;
	lv_obj_t*data_path;
	lv_obj_t*data_options;
	boot_config_dialog_kind dialog_kind;
	bcd_object*edit_object;
	bcd_object**app_items;
	size_t app_item_count;
	bcd_object*app_item;
	uint32_t data_element_type;
	bool pending;
}boot_config_app;

extern int boot_config_init(boot_config_app*app,const char*path);
extern int boot_config_open(boot_config_app*app,const char*path);
extern void boot_config_destroy(boot_config_app*app);
extern void boot_config_build(lv_obj_t*screen,void*opaque);

#endif
