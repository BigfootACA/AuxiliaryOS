/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"navigation.h"

size_t settings_menu_edge(
	const bool*selectable,size_t count,bool last
){
	if(!selectable||!count)return SETTINGS_MENU_NO_SELECTION;
	if(last){
		for(size_t index=count;index;index--)
			if(selectable[index-1U])return index-1U;
	}else for(size_t index=0;index<count;index++)
		if(selectable[index])return index;
	return SETTINGS_MENU_NO_SELECTION;
}

size_t settings_menu_move(
	const bool*selectable,size_t count,size_t current,bool forward
){
	size_t candidate;
	if(!selectable||!count)return SETTINGS_MENU_NO_SELECTION;
	if(current>=count)return settings_menu_edge(selectable,count,!forward);
	candidate=current;
	for(size_t step=0;step<count;step++){
		if(forward)candidate=candidate+1U<count?candidate+1U:0;
		else candidate=candidate?candidate-1U:count-1U;
		if(selectable[candidate])return candidate;
	}
	return SETTINGS_MENU_NO_SELECTION;
}
