/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_CONTROLLER_KEYBOARD_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_CONTROLLER_KEYBOARD_H

#include<linux/input-event-codes.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define DESKTOP_SHELL_CONTROLLER_MAX_ITEMS 64U

typedef enum desktop_shell_controller_action desktop_shell_controller_action;
typedef enum desktop_shell_controller_item_action desktop_shell_controller_item_action;

typedef struct desktop_shell_controller_binding desktop_shell_controller_binding;
typedef struct desktop_shell_controller_item desktop_shell_controller_item;
typedef struct desktop_shell_controller_profile desktop_shell_controller_profile;
typedef struct desktop_shell_controller_session desktop_shell_controller_session;
typedef bool (*desktop_shell_controller_emit_fn)(
	void*opaque,const desktop_shell_controller_item*item,size_t index
);

enum desktop_shell_controller_action{
	DESKTOP_SHELL_CONTROLLER_NONE,
	DESKTOP_SHELL_CONTROLLER_UP,
	DESKTOP_SHELL_CONTROLLER_DOWN,
	DESKTOP_SHELL_CONTROLLER_LEFT,
	DESKTOP_SHELL_CONTROLLER_RIGHT,
	DESKTOP_SHELL_CONTROLLER_ACTIVATE,
	DESKTOP_SHELL_CONTROLLER_BACKSPACE,
	DESKTOP_SHELL_CONTROLLER_CANCEL,
};

enum desktop_shell_controller_item_action{
	DESKTOP_SHELL_CONTROLLER_ITEM_KEY,
	DESKTOP_SHELL_CONTROLLER_ITEM_SHIFT,
	DESKTOP_SHELL_CONTROLLER_ITEM_SYMBOLS,
	DESKTOP_SHELL_CONTROLLER_ITEM_SPACE,
	DESKTOP_SHELL_CONTROLLER_ITEM_LEFT,
	DESKTOP_SHELL_CONTROLLER_ITEM_RIGHT,
	DESKTOP_SHELL_CONTROLLER_ITEM_DELETE,
	DESKTOP_SHELL_CONTROLLER_ITEM_ENTER,
	DESKTOP_SHELL_CONTROLLER_ITEM_DONE,
	DESKTOP_SHELL_CONTROLLER_ITEM_CANCEL,
};

struct desktop_shell_controller_binding{
	uint16_t code;
	desktop_shell_controller_action action;
};

struct desktop_shell_controller_item{
	const char*label;
	const char*alternate;
	desktop_shell_controller_item_action action;
};

struct desktop_shell_controller_profile{
	const char*name;
	unsigned columns;
	const desktop_shell_controller_item*items;
	size_t item_count;
	const desktop_shell_controller_binding*bindings;
	size_t binding_count;
};

struct desktop_shell_controller_session{
	const desktop_shell_controller_profile*profile;
	uint32_t target_window;
	size_t selected;
	unsigned columns;
	bool visible;
	unsigned char held[KEY_MAX+1U];
};

extern const desktop_shell_controller_profile*
desktop_shell_controller_profile_default(void);
extern bool desktop_shell_controller_profile_validate(
	const desktop_shell_controller_profile*profile
);
extern unsigned desktop_shell_controller_columns(
	const desktop_shell_controller_profile*profile,uint32_t width,uint32_t dpi
);
extern bool desktop_shell_controller_action_for_profile_key(
	const desktop_shell_controller_profile*profile,uint16_t code,
	desktop_shell_controller_action*action
);
extern void desktop_shell_controller_session_init(
	desktop_shell_controller_session*session,
	const desktop_shell_controller_profile*profile
);
extern bool desktop_shell_controller_session_show(
	desktop_shell_controller_session*session,uint32_t target_window
);
extern void desktop_shell_controller_session_hide(
	desktop_shell_controller_session*session
);
extern void desktop_shell_controller_session_neutralize(
	desktop_shell_controller_session*session
);
extern bool desktop_shell_controller_session_set_columns(
	desktop_shell_controller_session*session,unsigned columns
);
extern bool desktop_shell_controller_session_key_event(
	desktop_shell_controller_session*session,uint16_t code,bool pressed,
	desktop_shell_controller_emit_fn emit,void*opaque
);
extern bool desktop_shell_controller_session_event(
	desktop_shell_controller_session*session,
	desktop_shell_controller_action action,bool pressed,
	desktop_shell_controller_emit_fn emit,void*opaque
);

extern bool desktop_shell_controller_action_for_key(
	uint16_t code,desktop_shell_controller_action*action
);

#endif
