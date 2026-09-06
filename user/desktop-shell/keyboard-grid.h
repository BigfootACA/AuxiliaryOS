/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_KEYBOARD_GRID_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_KEYBOARD_GRID_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define DESKTOP_SHELL_KEYBOARD_NO_INDEX ((size_t)-1)

typedef enum desktop_shell_keyboard_grid_order desktop_shell_keyboard_grid_order;
typedef enum desktop_shell_keyboard_grid_direction desktop_shell_keyboard_grid_direction;

enum desktop_shell_keyboard_grid_order{
	DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,
	DESKTOP_SHELL_KEYBOARD_GRID_COLUMN_MAJOR,
};

enum desktop_shell_keyboard_grid_direction{
	DESKTOP_SHELL_KEYBOARD_GRID_LEFT,
	DESKTOP_SHELL_KEYBOARD_GRID_RIGHT,
	DESKTOP_SHELL_KEYBOARD_GRID_UP,
	DESKTOP_SHELL_KEYBOARD_GRID_DOWN,
};

extern size_t desktop_shell_keyboard_grid_move(
	size_t selection,size_t count,size_t stride,
	desktop_shell_keyboard_grid_order order,
	desktop_shell_keyboard_grid_direction direction
);
extern bool desktop_shell_keyboard_key_for_char(
	char value,uint32_t*keycode,bool*shift
);
extern bool desktop_shell_keyboard_char_for_key(
	uint32_t keycode,bool shift,char*value
);
extern bool desktop_shell_keyboard_key_for_label(
	const char*label,uint32_t*keycode,bool*shift
);

#endif
