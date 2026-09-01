/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"keyboard-grid.h"
#include<stdbool.h>

static size_t desktop_shell_keyboard_grid_step(
	size_t selection,size_t count,bool forward
){
	if(forward)return selection+1U<count?selection+1U:0;
	return selection?selection-1U:count-1U;
}

static size_t desktop_shell_keyboard_grid_stride(
	size_t selection,size_t count,size_t stride,bool forward
){
	size_t candidate,offset;
	if(!stride)stride=1;
	offset=selection%stride;
	if(forward){
		if(selection<=DESKTOP_SHELL_KEYBOARD_NO_INDEX-stride){
			candidate=selection+stride;
			if(candidate<count)return candidate;
		}
		return offset<count?offset:count-1U;
	}
	if(selection>=stride)return selection-stride;
	candidate=offset;
	while(candidate<=DESKTOP_SHELL_KEYBOARD_NO_INDEX-stride&&
		candidate+stride<count)candidate+=stride;
	return candidate;
}

size_t desktop_shell_keyboard_grid_move(
	size_t selection,size_t count,size_t stride,
	desktop_shell_keyboard_grid_order order,
	desktop_shell_keyboard_grid_direction direction
){
	bool forward,primary;
	if(!count)return DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	forward=direction==DESKTOP_SHELL_KEYBOARD_GRID_RIGHT||
		direction==DESKTOP_SHELL_KEYBOARD_GRID_DOWN;
	if(selection>=count)return forward?0:count-1U;
	primary=order==DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR?
		(direction==DESKTOP_SHELL_KEYBOARD_GRID_LEFT||
		 direction==DESKTOP_SHELL_KEYBOARD_GRID_RIGHT):
		(direction==DESKTOP_SHELL_KEYBOARD_GRID_UP||
		 direction==DESKTOP_SHELL_KEYBOARD_GRID_DOWN);
	if(primary)return desktop_shell_keyboard_grid_step(selection,count,forward);
	return desktop_shell_keyboard_grid_stride(selection,count,stride,forward);
}
