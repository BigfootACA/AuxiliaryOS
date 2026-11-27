/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"car-dispatch.h"
#include"car-layout.h"
#include"keyboard-grid.h"
#include"search-query.h"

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

bool desktop_shell_car_home_state_normalize(
	bool search_visible,size_t page_first,size_t page_shown,size_t count,
	char*search_query,size_t*search_length,size_t*selection
){
	bool changed=false;
	if(!search_visible&&search_length&&*search_length){
		desktop_shell_search_query_clear(search_query,search_length);
		changed=true;
	}
	if(!selection)return changed;
	if(!count){
		if(*selection!=DESKTOP_SHELL_KEYBOARD_NO_INDEX){
			*selection=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
			changed=true;
		}
		return changed;
	}
	if(!page_shown)return changed;
	if(page_first>=count){
		if(*selection!=DESKTOP_SHELL_KEYBOARD_NO_INDEX){
			*selection=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
			changed=true;
		}
		return changed;
	}
	if(*selection==DESKTOP_SHELL_KEYBOARD_NO_INDEX||*selection<page_first||
		*selection-page_first>=page_shown||*selection>=count){
		*selection=page_first;
		changed=true;
	}
	return changed;
}

bool desktop_shell_launcher_state_transition(
	desktop_shell_launcher_surface from,desktop_shell_launcher_surface to,
	size_t page_first,size_t page_shown,size_t count,
	char*search_query,size_t*search_length,size_t*selection
){
	(void)from;
	if(to!=DESKTOP_SHELL_LAUNCHER_CAR)
		return desktop_shell_car_home_state_normalize(
			true,page_first,page_shown,count,search_query,search_length,selection
		);
	return desktop_shell_car_home_state_normalize(
		false,page_first,page_shown,count,search_query,search_length,selection
	);
}
