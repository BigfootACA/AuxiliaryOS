/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"menu.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

#define SETTINGS_MENU_INITIAL_CAPACITY 16U

static void settings_row_menu_clear(settings_menu*menu){
	if(!menu)return;
	for(size_t index=0;index<menu->count;index++){
		free(menu->rows[index].text);
		menu->rows[index].text=NULL;
	}
	menu->count=0;
}

static int settings_row_menu_reserve(settings_menu*menu,size_t required){
	settings_menu_row*rows;
	size_t capacity;
	if(required<=menu->capacity)return 0;
	capacity=menu->capacity?:SETTINGS_MENU_INITIAL_CAPACITY;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){capacity=required;break;}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*rows)){errno=EOVERFLOW;return -1;}
	if(!(rows=realloc(menu->rows,capacity*sizeof(*rows))))return -1;
	memset(rows+menu->capacity,0,(capacity-menu->capacity)*sizeof(*rows));
	menu->rows=rows,menu->capacity=capacity;
	return 0;
}

void settings_row_menu_init(settings_menu*menu){
	if(!menu)return;
	memset(menu,0,sizeof(*menu));
	menu->focused=SETTINGS_MENU_NO_SELECTION;
}

void settings_row_menu_reset(settings_menu*menu){
	if(!menu)return;
	settings_row_menu_clear(menu);
	menu->focused=SETTINGS_MENU_NO_SELECTION;
	menu->first_visible=0;
}

void settings_row_menu_destroy(settings_menu*menu){
	if(!menu)return;
	settings_row_menu_clear(menu);
	free(menu->rows);
	memset(menu,0,sizeof(*menu));
	menu->focused=SETTINGS_MENU_NO_SELECTION;
}

int settings_row_menu_add(
	settings_menu*menu,const char*text,settings_menu_action action,void*user
){
	settings_menu_row*row;
	char*copy;
	if(!menu||!text){errno=EINVAL;return -1;}
	if(settings_row_menu_reserve(menu,menu->count+1U)<0)return -1;
	if(!(copy=strdup(text)))return -1;
	row=&menu->rows[menu->count];
	row->text=copy,row->action=action,row->user=user;
	if(action&&action==menu->retained_action&&user==menu->retained_user)
		menu->focused=menu->count;
	menu->count++;
	return 0;
}

bool settings_row_menu_focus(settings_menu*menu,size_t index){
	settings_menu_row*row;
	if(!menu||index>=menu->count||!menu->rows[index].action)return false;
	row=&menu->rows[index];
	if(menu->focused==index&&menu->retained_action==row->action&&
		menu->retained_user==row->user)return false;
	menu->focused=index;
	menu->retained_action=row->action;
	menu->retained_user=row->user;
	return true;
}

bool settings_row_menu_normalize(settings_menu*menu){
	if(!menu)return false;
	if(menu->focused<menu->count&&menu->rows[menu->focused].action)return false;
	for(size_t index=0;index<menu->count;index++)
		if(menu->rows[index].action)return settings_row_menu_focus(menu,index);
	menu->focused=SETTINGS_MENU_NO_SELECTION;
	menu->retained_action=NULL,menu->retained_user=NULL;
	return false;
}

bool settings_row_menu_move(settings_menu*menu,bool forward){
	size_t candidate;
	if(!menu||!menu->count)return false;
	if(menu->focused>=menu->count)return settings_row_menu_edge(menu,!forward);
	candidate=menu->focused;
	for(size_t step=0;step<menu->count;step++){
		if(forward)candidate=candidate+1U<menu->count?candidate+1U:0;
		else candidate=candidate?candidate-1U:menu->count-1U;
		if(menu->rows[candidate].action)return settings_row_menu_focus(menu,candidate);
	}
	return false;
}

bool settings_row_menu_edge(settings_menu*menu,bool last){
	if(!menu||!menu->count)return false;
	if(last){
		for(size_t index=menu->count;index;index--)
			if(menu->rows[index-1U].action)return settings_row_menu_focus(menu,index-1U);
	}else for(size_t index=0;index<menu->count;index++)
		if(menu->rows[index].action)return settings_row_menu_focus(menu,index);
	return false;
}

bool settings_row_menu_ensure_visible(settings_menu*menu,size_t visible_count){
	size_t first,maximum;
	if(!menu)return false;
	if(!visible_count)visible_count=1;
	maximum=menu->count>visible_count?menu->count-visible_count:0;
	first=menu->first_visible>maximum?maximum:menu->first_visible;
	if(menu->focused<menu->count){
		if(menu->focused<first)first=menu->focused;
		else if(menu->focused-first>=visible_count)first=menu->focused-visible_count+1U;
	}
	if(first==menu->first_visible)return false;
	menu->first_visible=first;
	return true;
}

bool settings_row_menu_scroll(settings_menu*menu,int rows,size_t visible_count){
	size_t first,maximum,amount;
	if(!menu||!rows)return false;
	if(!visible_count)visible_count=1;
	maximum=menu->count>visible_count?menu->count-visible_count:0;
	first=menu->first_visible>maximum?maximum:menu->first_visible;
	amount=rows==INT_MIN?(size_t)INT_MAX:(size_t)(rows<0?-rows:rows);
	if(rows<0)first=amount>first?0:first-amount;
	else first=amount>maximum-first?maximum:first+amount;
	if(first==menu->first_visible)return false;
	menu->first_visible=first;
	return true;
}
