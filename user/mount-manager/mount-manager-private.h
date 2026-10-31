/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_MOUNT_MANAGER_PRIVATE_H
#define AUXILIARYOS_USER_MOUNT_MANAGER_PRIVATE_H

#include"../toolbox/mount_table.h"
#include<gui/lvgl-material.h>
#include<lvgl.h>
#include<stdbool.h>
#include<stddef.h>
#include<sys/window.h>

#define MOUNT_MANAGER_FILESYSTEM_MAX 64U
#define MOUNT_MANAGER_SELECTED_NONE SIZE_MAX

typedef struct mount_manager_model mount_manager_model;
typedef struct mount_manager_ui mount_manager_ui;

struct mount_manager_model{
	struct toolbox_mount_info*entries;
	size_t count;
	bool show_all;
};

struct mount_manager_ui{
	lv_obj_t*screen;
	lv_obj_t*list;
	lv_obj_t*status;
	lv_obj_t*show_all;
	lv_obj_t*dialog;
	lv_obj_t*dialog_error;
	lv_obj_t*source;
	lv_obj_t*target;
	lv_obj_t*type;
	lv_obj_t*options;
	lv_obj_t**items;
	size_t item_count;
	size_t item_capacity;
	size_t selected;
	mount_manager_model model;
};

extern int mount_manager_model_load(mount_manager_model*model,bool show_all);
extern void mount_manager_model_clear(mount_manager_model*model);
extern bool mount_manager_entry_visible(
	const struct toolbox_mount_info*entry,bool show_all
);
extern size_t mount_manager_visible_count(const mount_manager_model*model);
extern int mount_manager_parse_options(
	unsigned long*flags,char*data,size_t size,const char*text
);
extern int mount_manager_validate(
	const char*source,const char*target,const char*type
);
extern int mount_manager_filesystems(
	const char*path,char names[][MOUNT_MANAGER_FILESYSTEM_MAX],size_t capacity
);
extern int mount_manager_mount(
	const char*source,const char*target,const char*type,const char*options
);
extern int mount_manager_unmount(const char*target);

extern void mount_manager_ui_init(mount_manager_ui*ui);
extern void mount_manager_ui_destroy(mount_manager_ui*ui);
extern void mount_manager_ui_build(lv_obj_t*screen,void*opaque);
extern int mount_manager_ui_event(const struct window_event*event,void*opaque);

#endif
