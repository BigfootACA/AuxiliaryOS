/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"car-dispatch.h"
#include"car-layout.h"

bool desktop_shell_car_input_allowed(
	bool car_mode,bool mobile_home,desktop_shell_car_input_kind kind,
	bool ctrl,bool alt,bool meta
){
	if(kind==DESKTOP_SHELL_CAR_INPUT_SEARCH)return !car_mode&&mobile_home;
	if(!car_mode||!mobile_home)return false;
	if(kind==DESKTOP_SHELL_CAR_INPUT_KEY)return !ctrl&&!alt&&!meta;
	return kind==DESKTOP_SHELL_CAR_INPUT_AXIS;
}

bool desktop_shell_car_page_transition(
	bool car_mode,bool mobile_home,size_t current_page,size_t requested_page,
	size_t page_count,size_t capacity,size_t count,size_t*selection
){
	size_t next;
	if(!selection||!car_mode||!mobile_home||requested_page>=page_count||
		requested_page==current_page||!capacity)return false;
	next=desktop_shell_car_page_selection(requested_page,capacity,count);
	*selection=next;
	return true;
}
