/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"keyboard-grid.h"
#include<linux/input-event-codes.h>
#include<stdbool.h>

static const uint16_t desktop_shell_letter_keys[]={
	KEY_A,KEY_B,KEY_C,KEY_D,KEY_E,KEY_F,KEY_G,KEY_H,KEY_I,
	KEY_J,KEY_K,KEY_L,KEY_M,KEY_N,KEY_O,KEY_P,KEY_Q,KEY_R,
	KEY_S,KEY_T,KEY_U,KEY_V,KEY_W,KEY_X,KEY_Y,KEY_Z,
};

bool desktop_shell_keyboard_char_for_key(
	uint32_t keycode,bool shift,char*value
){
	static const char digits[]="1234567890";
	static const char shifted_digits[]="!@#$%^&*()";
	if(!value)return false;
	for(size_t index=0;index<sizeof(desktop_shell_letter_keys)/sizeof(desktop_shell_letter_keys[0]);index++){
		if(keycode!=desktop_shell_letter_keys[index])continue;
		*value=(char)((shift?'A':'a')+index);
		return true;
	}
	if(keycode>=KEY_1&&keycode<=KEY_0){
		size_t index=keycode==KEY_0?9U:keycode-KEY_1;
		*value=shift?shifted_digits[index]:digits[index];
		return true;
	}
	switch(keycode){
	case KEY_SPACE:*value=' ';return true;
	case KEY_MINUS:*value=shift?'_':'-';return true;
	case KEY_EQUAL:*value=shift?'+':'=';return true;
	case KEY_LEFTBRACE:*value=shift?'{':'[';return true;
	case KEY_RIGHTBRACE:*value=shift?'}':']';return true;
	case KEY_BACKSLASH:*value=shift?'|':'\\';return true;
	case KEY_SEMICOLON:*value=shift?':':';';return true;
	case KEY_APOSTROPHE:*value=shift?'"':'\'';return true;
	case KEY_GRAVE:*value=shift?'~':'`';return true;
	case KEY_COMMA:*value=shift?'<':',';return true;
	case KEY_DOT:*value=shift?'>':'.';return true;
	case KEY_SLASH:*value=shift?'?':'/';return true;
	case KEY_KP0:*value='0';return true;
	case KEY_KP1:*value='1';return true;
	case KEY_KP2:*value='2';return true;
	case KEY_KP3:*value='3';return true;
	case KEY_KP4:*value='4';return true;
	case KEY_KP5:*value='5';return true;
	case KEY_KP6:*value='6';return true;
	case KEY_KP7:*value='7';return true;
	case KEY_KP8:*value='8';return true;
	case KEY_KP9:*value='9';return true;
	case KEY_KPDOT:*value='.';return true;
	case KEY_KPCOMMA:*value=',';return true;
	case KEY_KPSLASH:*value='/';return true;
	case KEY_KPASTERISK:*value='*';return true;
	case KEY_KPMINUS:*value='-';return true;
	case KEY_KPPLUS:*value='+';return true;
	case KEY_KPEQUAL:*value='=';return true;
	default:return false;
	}
}

bool desktop_shell_keyboard_key_for_char(
	char value,uint32_t*keycode,bool*shift
){
	uint32_t code=0;
	bool shifted=false;
	if(!keycode||!shift)return false;
	if(value>='a'&&value<='z')
		code=desktop_shell_letter_keys[(unsigned)(value-'a')];
	else if(value>='A'&&value<='Z'){
		code=desktop_shell_letter_keys[(unsigned)(value-'A')];
		shifted=true;
	}else if(value>='1'&&value<='9')code=KEY_1+(uint32_t)(value-'1');
	else if(value=='0')code=KEY_0;
	else switch(value){
	case ' ':code=KEY_SPACE;break;
	case '\t':code=KEY_TAB;break;
	case '\n':case '\r':code=KEY_ENTER;break;
	case '\b':code=KEY_BACKSPACE;break;
	case '`':code=KEY_GRAVE;break;
	case '-':code=KEY_MINUS;break;
	case '=':code=KEY_EQUAL;break;
	case '[':code=KEY_LEFTBRACE;break;
	case ']':code=KEY_RIGHTBRACE;break;
	case '\\':code=KEY_BACKSLASH;break;
	case ';':code=KEY_SEMICOLON;break;
	case '\'':code=KEY_APOSTROPHE;break;
	case ',':code=KEY_COMMA;break;
	case '.':code=KEY_DOT;break;
	case '/':code=KEY_SLASH;break;
	case '~':code=KEY_GRAVE;shifted=true;break;
	case '!':code=KEY_1;shifted=true;break;
	case '@':code=KEY_2;shifted=true;break;
	case '#':code=KEY_3;shifted=true;break;
	case '$':code=KEY_4;shifted=true;break;
	case '%':code=KEY_5;shifted=true;break;
	case '^':code=KEY_6;shifted=true;break;
	case '&':code=KEY_7;shifted=true;break;
	case '*':code=KEY_8;shifted=true;break;
	case '(':code=KEY_9;shifted=true;break;
	case ')':code=KEY_0;shifted=true;break;
	case '_':code=KEY_MINUS;shifted=true;break;
	case '+':code=KEY_EQUAL;shifted=true;break;
	case '{':code=KEY_LEFTBRACE;shifted=true;break;
	case '}':code=KEY_RIGHTBRACE;shifted=true;break;
	case '|':code=KEY_BACKSLASH;shifted=true;break;
	case ':':code=KEY_SEMICOLON;shifted=true;break;
	case '"':code=KEY_APOSTROPHE;shifted=true;break;
	case '<':code=KEY_COMMA;shifted=true;break;
	case '>':code=KEY_DOT;shifted=true;break;
	case '?':code=KEY_SLASH;shifted=true;break;
	default:return false;
	}
	*keycode=code;
	*shift=shifted;
	return true;
}

bool desktop_shell_keyboard_key_for_label(
	const char*label,uint32_t*keycode,bool*shift
){
	if(!label||!label[0]||label[1])return false;
	return desktop_shell_keyboard_key_for_char(label[0],keycode,shift);
}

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
