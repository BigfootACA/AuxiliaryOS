/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"controller-keyboard.h"
#include"keyboard-grid.h"
#include<string.h>

static const desktop_shell_controller_binding default_bindings[]={
	{BTN_DPAD_UP,DESKTOP_SHELL_CONTROLLER_UP},
	{BTN_DPAD_DOWN,DESKTOP_SHELL_CONTROLLER_DOWN},
	{BTN_DPAD_LEFT,DESKTOP_SHELL_CONTROLLER_LEFT},
	{BTN_DPAD_RIGHT,DESKTOP_SHELL_CONTROLLER_RIGHT},
	{BTN_SOUTH,DESKTOP_SHELL_CONTROLLER_ACTIVATE},
	{BTN_NORTH,DESKTOP_SHELL_CONTROLLER_ACTIVATE},
	{BTN_EAST,DESKTOP_SHELL_CONTROLLER_BACKSPACE},
	{BTN_WEST,DESKTOP_SHELL_CONTROLLER_CANCEL},
	{BTN_START,DESKTOP_SHELL_CONTROLLER_CANCEL},
};

static const char default_letter_labels[][2]={
	"q","w","e","r","t","y","u","i","o","p","-",
	"a","s","d","f","g","h","j","k","l",";","'",
	"z","x","c","v","b","n","m",",",".","/","_",
};
static const char default_symbol_labels[][2]={
	"1","2","3","4","5","6","7","8","9","0","+",
	"&","/","*","=","%","!","?","#","<",">","\\",
	"@","$","(",")","{","}","[","]",";","\"","'",
};
static const desktop_shell_controller_item default_items[]={
	#define KEY_ITEM(index) {default_letter_labels[index],default_symbol_labels[index],DESKTOP_SHELL_CONTROLLER_ITEM_KEY}
	KEY_ITEM(0),KEY_ITEM(1),KEY_ITEM(2),KEY_ITEM(3),KEY_ITEM(4),KEY_ITEM(5),
	KEY_ITEM(6),KEY_ITEM(7),KEY_ITEM(8),KEY_ITEM(9),KEY_ITEM(10),KEY_ITEM(11),
	KEY_ITEM(12),KEY_ITEM(13),KEY_ITEM(14),KEY_ITEM(15),KEY_ITEM(16),KEY_ITEM(17),
	KEY_ITEM(18),KEY_ITEM(19),KEY_ITEM(20),KEY_ITEM(21),KEY_ITEM(22),KEY_ITEM(23),
	KEY_ITEM(24),KEY_ITEM(25),KEY_ITEM(26),KEY_ITEM(27),KEY_ITEM(28),KEY_ITEM(29),
	KEY_ITEM(30),KEY_ITEM(31),KEY_ITEM(32),
	{"Shift",NULL,DESKTOP_SHELL_CONTROLLER_ITEM_SHIFT},
	{"Symbols","Letters",DESKTOP_SHELL_CONTROLLER_ITEM_SYMBOLS},
	{"Space",NULL,DESKTOP_SHELL_CONTROLLER_ITEM_SPACE},
	{"Left",NULL,DESKTOP_SHELL_CONTROLLER_ITEM_LEFT},
	{"Right",NULL,DESKTOP_SHELL_CONTROLLER_ITEM_RIGHT},
	{"Delete",NULL,DESKTOP_SHELL_CONTROLLER_ITEM_DELETE},
	{"Enter",NULL,DESKTOP_SHELL_CONTROLLER_ITEM_ENTER},
	{"Done",NULL,DESKTOP_SHELL_CONTROLLER_ITEM_DONE},
	{"Cancel",NULL,DESKTOP_SHELL_CONTROLLER_ITEM_CANCEL},
	#undef KEY_ITEM
};

static const desktop_shell_controller_profile default_profile={
	.name="default",
	.columns=11,
	.items=default_items,
	.item_count=sizeof(default_items)/sizeof(default_items[0]),
	.bindings=default_bindings,
	.binding_count=sizeof(default_bindings)/sizeof(default_bindings[0]),
};

const desktop_shell_controller_profile*
desktop_shell_controller_profile_default(void){
	return &default_profile;
}

bool desktop_shell_controller_profile_validate(
	const desktop_shell_controller_profile*profile
){
	if(!profile||!profile->name||!profile->name[0]||!profile->columns||
		!profile->items||!profile->item_count||!profile->bindings||
		!profile->binding_count||profile->columns>profile->item_count||
		profile->item_count>DESKTOP_SHELL_CONTROLLER_MAX_ITEMS)return false;
	for(size_t index=0;index<profile->item_count;index++){
		const desktop_shell_controller_item*item=&profile->items[index];
		if(!item->label||!item->label[0])return false;
		if(item->action>DESKTOP_SHELL_CONTROLLER_ITEM_CANCEL)return false;
	}
	for(size_t index=0;index<profile->binding_count;index++){
		const desktop_shell_controller_binding*binding=&profile->bindings[index];
		if(binding->code>KEY_MAX||binding->action==DESKTOP_SHELL_CONTROLLER_NONE||
			binding->action>DESKTOP_SHELL_CONTROLLER_CANCEL)return false;
	}
	return true;
}

unsigned desktop_shell_controller_columns(
	const desktop_shell_controller_profile*profile,uint32_t width,uint32_t dpi
){
	uint64_t minimum;
	unsigned columns;
	if(!desktop_shell_controller_profile_validate(profile)||!width)return 1;
	minimum=((uint64_t)42U*(dpi?:160U)+159U)/160U;
	if(minimum<24U)minimum=24U;
	columns=(unsigned)(width/minimum);
	if(!columns)columns=1;
	if(columns>profile->columns)columns=profile->columns;
	return columns;
}

bool desktop_shell_controller_action_for_profile_key(
	const desktop_shell_controller_profile*profile,uint16_t code,
	desktop_shell_controller_action*action
){
	if(!action||!profile)return false;
	*action=DESKTOP_SHELL_CONTROLLER_NONE;
	for(size_t index=0;index<profile->binding_count;index++)
		if(profile->bindings[index].code==code){
			*action=profile->bindings[index].action;
			return true;
		}
	return false;
}

bool desktop_shell_controller_action_for_key(
	uint16_t code,desktop_shell_controller_action*action
){
	return desktop_shell_controller_action_for_profile_key(
		desktop_shell_controller_profile_default(),code,action
	);
}

void desktop_shell_controller_session_init(
	desktop_shell_controller_session*session,
	const desktop_shell_controller_profile*profile
){
	if(!session)return;
	*session=(desktop_shell_controller_session){
		.profile=profile?profile:desktop_shell_controller_profile_default(),
		.selected=DESKTOP_SHELL_KEYBOARD_NO_INDEX,
	};
	session->columns=session->profile->columns;
}

bool desktop_shell_controller_session_show(
	desktop_shell_controller_session*session,uint32_t target_window
){
	if(!session||!session->profile||!target_window||
		!desktop_shell_controller_profile_validate(session->profile))return false;
	memset(session->held,0,sizeof(session->held));
	session->target_window=target_window;
	session->selected=0;
	session->columns=session->profile->columns;
	session->visible=true;
	return true;
}

void desktop_shell_controller_session_hide(
	desktop_shell_controller_session*session
){
	if(!session)return;
	session->visible=false;
	session->target_window=0;
	session->selected=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
}

void desktop_shell_controller_session_neutralize(
	desktop_shell_controller_session*session
){
	if(session)memset(session->held,0,sizeof(session->held));
}

bool desktop_shell_controller_session_set_columns(
	desktop_shell_controller_session*session,unsigned columns
){
	if(!session||!session->profile||!columns||columns>session->profile->item_count)
		return false;
	session->columns=columns;
	return true;
}

bool desktop_shell_controller_session_key_event(
	desktop_shell_controller_session*session,uint16_t code,bool pressed,
	desktop_shell_controller_emit_fn emit,void*opaque
){
	desktop_shell_controller_action action;
	bool was_held;
	if(!session||code>KEY_MAX||
		!desktop_shell_controller_action_for_profile_key(session->profile,code,&action))
		return false;
	was_held=session->held[code]!=0;
	if(!pressed){
		session->held[code]=0;
		return was_held;
	}
	if(was_held)return true;
	session->held[code]=1;
	return desktop_shell_controller_session_event(session,action,true,emit,opaque);
}

bool desktop_shell_controller_session_event(
	desktop_shell_controller_session*session,
	desktop_shell_controller_action action,bool pressed,
	desktop_shell_controller_emit_fn emit,void*opaque
){
	if(!session||!session->visible||!session->profile)return false;
	if(!pressed)return true;
	switch(action){
	case DESKTOP_SHELL_CONTROLLER_LEFT:
		session->selected=desktop_shell_keyboard_grid_move(
			session->selected,session->profile->item_count,
			session->columns,
			DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,
			DESKTOP_SHELL_KEYBOARD_GRID_LEFT
		);return true;
	case DESKTOP_SHELL_CONTROLLER_RIGHT:
		session->selected=desktop_shell_keyboard_grid_move(
			session->selected,session->profile->item_count,
			session->columns,
			DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,
			DESKTOP_SHELL_KEYBOARD_GRID_RIGHT
		);return true;
	case DESKTOP_SHELL_CONTROLLER_UP:
		session->selected=desktop_shell_keyboard_grid_move(
			session->selected,session->profile->item_count,
			session->columns,
			DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,
			DESKTOP_SHELL_KEYBOARD_GRID_UP
		);return true;
	case DESKTOP_SHELL_CONTROLLER_DOWN:
		session->selected=desktop_shell_keyboard_grid_move(
			session->selected,session->profile->item_count,
			session->columns,
			DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,
			DESKTOP_SHELL_KEYBOARD_GRID_DOWN
		);return true;
	case DESKTOP_SHELL_CONTROLLER_CANCEL:
		desktop_shell_controller_session_hide(session);
		return true;
	case DESKTOP_SHELL_CONTROLLER_ACTIVATE:
		if(session->selected>=session->profile->item_count)return false;
		return emit?emit(opaque,&session->profile->items[session->selected],session->selected):true;
	case DESKTOP_SHELL_CONTROLLER_BACKSPACE:
		return emit?emit(opaque,NULL,DESKTOP_SHELL_KEYBOARD_NO_INDEX):true;
	default:return false;
	}
}
