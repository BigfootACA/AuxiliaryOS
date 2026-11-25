/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_CONTROLLER_KEYBOARD_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_CONTROLLER_KEYBOARD_H

#include<linux/input-event-codes.h>
#include<stdbool.h>
#include<stdint.h>

typedef enum desktop_shell_controller_action desktop_shell_controller_action;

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

extern bool desktop_shell_controller_action_for_key(
	uint16_t code,desktop_shell_controller_action*action
);

#endif
