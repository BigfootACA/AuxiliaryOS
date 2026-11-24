/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_REGISTRY_EDITOR_H
#define AUXILIARYOS_USER_REGISTRY_EDITOR_H

#include"../regedit/regedit.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-dialog.h>
#include<lvgl.h>
#include<stdint.h>

#define REGISTRY_PATH_MAX 1024U
#define REGISTRY_NAME_MAX 256U

typedef struct registry_key_ref{
	char*path;
	char*name;
	unsigned depth;
	uint64_t key;
}registry_key_ref;

typedef struct registry_value_ref{
	char*name;
	hive_type type;
	hive_value_h value;
	char summary[192];
	bool summary_loaded;
	uint64_t key;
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

typedef enum registry_number_base{
	REGISTRY_BASE_OCTAL,
	REGISTRY_BASE_DECIMAL,
	REGISTRY_BASE_HEXADECIMAL,
}registry_number_base;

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
	lv_obj_t*status_label;
	aux_m3_recycler*tree_recycler;
	aux_m3_recycler*value_recycler;
	aux_lv_dialog*dialog;
	void*dialog_context;
	lv_obj_t*input;
	lv_obj_t*second_input;
	lv_obj_t*edit_base;
	lv_obj_t*edit_button;
	registry_dialog_kind dialog_kind;
	char*edit_name;
	hive_type edit_type;
	registry_number_base edit_base_value;
	bool pending;
	bool lists_pending;
	uint64_t epoch;
	uint64_t revision;
	lv_obj_t*tree_press_holder;
	uint64_t tree_press_key,tree_press_ticket;
	lv_obj_t*value_press_holder;
	uint64_t value_press_key,value_press_ticket;
}registry_editor_app;

extern int registry_editor_init(registry_editor_app*app,const char*path);
extern int registry_editor_open(registry_editor_app*app,const char*path);
extern int registry_editor_reload(registry_editor_app*app);
extern void registry_editor_destroy(registry_editor_app*app);
extern void registry_editor_build(lv_obj_t*screen,void*opaque);

#endif
