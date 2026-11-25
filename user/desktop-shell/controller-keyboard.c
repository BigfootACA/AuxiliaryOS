/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"controller-keyboard.h"

bool desktop_shell_controller_action_for_key(
	uint16_t code,desktop_shell_controller_action*action
){
	desktop_shell_controller_action result;
	if(!action)return false;
	switch(code){
	case BTN_DPAD_UP:result=DESKTOP_SHELL_CONTROLLER_UP;break;
	case BTN_DPAD_DOWN:result=DESKTOP_SHELL_CONTROLLER_DOWN;break;
	case BTN_DPAD_LEFT:result=DESKTOP_SHELL_CONTROLLER_LEFT;break;
	case BTN_DPAD_RIGHT:result=DESKTOP_SHELL_CONTROLLER_RIGHT;break;
	case BTN_SOUTH:result=DESKTOP_SHELL_CONTROLLER_ACTIVATE;break;
	case BTN_EAST:result=DESKTOP_SHELL_CONTROLLER_BACKSPACE;break;
	case BTN_WEST:case BTN_START:result=DESKTOP_SHELL_CONTROLLER_CANCEL;break;
	case BTN_NORTH:result=DESKTOP_SHELL_CONTROLLER_ACTIVATE;break;
	default:result=DESKTOP_SHELL_CONTROLLER_NONE;break;
	}
	*action=result;
	return result!=DESKTOP_SHELL_CONTROLLER_NONE;
}
