/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_REGISTRY_EDITOR_H
#define AUXILIARYOS_USER_REGISTRY_EDITOR_H

#include"../regedit/regedit.h"
#include<gui/lvgl-app-host.h>
#include<lvgl.h>

#define REGISTRY_PATH_MAX 1024U
#define REGISTRY_NAME_MAX 256U

typedef struct registry_key_ref{
	char*path;
	char*name;
	unsigned depth;
}registry_key_ref;

typedef struct registry_value_ref{
	char*name;
	hive_type type;
	char summary[192];
}registry_value_ref;

typedef enum registry_dialog_kind{
	REGISTRY_DIALOG_NONE,
	REGISTRY_DIALOG_EDIT_VALUE,
	REGISTRY_DIALOG_NEW_KEY,
	REGISTRY_DIALOG_NEW_VALUE,
	REGISTRY_DIALOG_IMPORT,
	REGISTRY_DIALOG_EXPORT,
	REGISTRY_DIALOG_OPEN,
}registry_dialog_kind;

typedef struct registry_editor_app{
	regedit_hive hive;
	bool open;
	char*path;
	char*selected;
	char status[256];
	registry_key_ref*keys;
	size_t key_count;
	size_t child_page;
	size_t child_count;
	registry_value_ref*values;
	size_t value_count;
	size_t selected_value;
	lv_obj_t*screen;
	lv_obj_t*tree;
	lv_obj_t*value_list;
	lv_obj_t*dialog;
	lv_obj_t*input;
	lv_obj_t*second_input;
	registry_dialog_kind dialog_kind;
	char*edit_name;
	hive_type edit_type;
	bool pending;
}registry_editor_app;

extern int registry_editor_init(registry_editor_app*app,const char*path);
extern int registry_editor_open(registry_editor_app*app,const char*path);
extern void registry_editor_destroy(registry_editor_app*app);
extern void registry_editor_build(lv_obj_t*screen,void*opaque);

#endif
