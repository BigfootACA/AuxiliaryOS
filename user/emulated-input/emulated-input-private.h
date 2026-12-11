/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_EMULATED_INPUT_PRIVATE_H
#define AUXILIARYOS_USER_EMULATED_INPUT_PRIVATE_H

#include"emulated-input.h"
#include<lvgl.h>
#include<stdbool.h>
#include<stddef.h>
#include<sys/window.h>

#define EMULATED_INPUT_UI_KEY_MAX 64
#define EMULATED_INPUT_UI_MODIFIER_MAX 4
#define EMULATED_INPUT_UI_EXIT_API 1

typedef struct emulated_input_ui emulated_input_ui;

typedef struct emulated_input_ui_button{
	emulated_input_ui*ui;
	lv_obj_t*object;
	const char*label;
	uint32_t modifier;
	uint16_t code;
	bool is_modifier;
}emulated_input_ui_button;

struct emulated_input_ui{
	emulated_input_model*model;
	lv_obj_t*screen;
	lv_obj_t*device;
	lv_obj_t*hint;
	lv_obj_t*status;
	lv_obj_t*release;
	lv_obj_t*exit;
	emulated_input_ui_button keys[EMULATED_INPUT_UI_KEY_MAX];
	emulated_input_ui_button modifiers[EMULATED_INPUT_UI_MODIFIER_MAX];
	char device_name[EMULATED_INPUT_NAME_MAX];
	size_t key_count;
	size_t modifier_count;
	bool ready;
	bool exit_requested;
	int error;
};

extern void emulated_input_ui_init(emulated_input_ui*ui,
	emulated_input_model*model,bool ready,const char*device,int error);
extern void emulated_input_ui_destroy(emulated_input_ui*ui);
extern void emulated_input_ui_build(lv_obj_t*screen,void*opaque);
extern int emulated_input_ui_event(const struct window_event*event,void*opaque);
extern int emulated_input_ui_activate_key(emulated_input_ui*ui,uint16_t code);
extern int emulated_input_ui_activate_modifier(emulated_input_ui*ui,
	uint32_t modifier,bool pressed);
extern int emulated_input_ui_release_modifiers(emulated_input_ui*ui);
extern bool emulated_input_ui_has_exit(
	const emulated_input_ui*ui
)__attribute__((weak));

#endif
