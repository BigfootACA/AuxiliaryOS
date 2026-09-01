/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calculator-private.h"
#include<errno.h>
#include<linux/input-event-codes.h>

void calculator_keyboard_reset(calculator_keyboard*keyboard){
	if(!keyboard)return;
	keyboard->shift_left=false;
	keyboard->shift_right=false;
}

static int calculator_keyboard_action(calculator_action value,calculator_action*action){
	*action=value;
	return CALCULATOR_KEY_ACTION;
}

int calculator_keyboard_translate(
	calculator_keyboard*keyboard,uint16_t code,int32_t value,
	calculator_action*action
){
	bool shift;
	if(!keyboard||!action||value<0||value>2){errno=EINVAL;return -1;}
	if(code==KEY_LEFTSHIFT){keyboard->shift_left=value!=0;return CALCULATOR_KEY_NONE;}
	if(code==KEY_RIGHTSHIFT){keyboard->shift_right=value!=0;return CALCULATOR_KEY_NONE;}
	if(value!=1&&value!=2)return CALCULATOR_KEY_NONE;
	shift=keyboard->shift_left||keyboard->shift_right;
	if(code>=KEY_1&&code<=KEY_9){
		if(shift&&code==KEY_8)
			return calculator_keyboard_action(CALCULATOR_ACTION_MULTIPLY,action);
		if(shift&&code==KEY_9)
			return calculator_keyboard_action(CALCULATOR_ACTION_LEFT_PAREN,action);
		if(shift&&code==KEY_5)
			return calculator_keyboard_action(CALCULATOR_ACTION_PERCENT,action);
		if(shift)return CALCULATOR_KEY_NONE;
		return calculator_keyboard_action(
			(calculator_action)(CALCULATOR_ACTION_DIGIT_1+code-KEY_1),action
		);
	}
	if(code==KEY_0)return calculator_keyboard_action(
		shift?CALCULATOR_ACTION_RIGHT_PAREN:CALCULATOR_ACTION_DIGIT_0,action
	);
	switch(code){
	case KEY_KP0:return calculator_keyboard_action(CALCULATOR_ACTION_DIGIT_0,action);
	case KEY_KP1:return calculator_keyboard_action(CALCULATOR_ACTION_DIGIT_1,action);
	case KEY_KP2:return calculator_keyboard_action(CALCULATOR_ACTION_DIGIT_2,action);
	case KEY_KP3:return calculator_keyboard_action(CALCULATOR_ACTION_DIGIT_3,action);
	case KEY_KP4:return calculator_keyboard_action(CALCULATOR_ACTION_DIGIT_4,action);
	case KEY_KP5:return calculator_keyboard_action(CALCULATOR_ACTION_DIGIT_5,action);
	case KEY_KP6:return calculator_keyboard_action(CALCULATOR_ACTION_DIGIT_6,action);
	case KEY_KP7:return calculator_keyboard_action(CALCULATOR_ACTION_DIGIT_7,action);
	case KEY_KP8:return calculator_keyboard_action(CALCULATOR_ACTION_DIGIT_8,action);
	case KEY_KP9:return calculator_keyboard_action(CALCULATOR_ACTION_DIGIT_9,action);
	case KEY_DOT:case KEY_KPDOT:
		return calculator_keyboard_action(CALCULATOR_ACTION_DECIMAL,action);
	case KEY_EQUAL:return calculator_keyboard_action(
		shift?CALCULATOR_ACTION_ADD:CALCULATOR_ACTION_EQUALS,action
	);
	case KEY_KPEQUAL:case KEY_ENTER:case KEY_KPENTER:
		return calculator_keyboard_action(CALCULATOR_ACTION_EQUALS,action);
	case KEY_MINUS:case KEY_KPMINUS:
		return calculator_keyboard_action(CALCULATOR_ACTION_SUBTRACT,action);
	case KEY_KPPLUS:return calculator_keyboard_action(CALCULATOR_ACTION_ADD,action);
	case KEY_KPASTERISK:
		return calculator_keyboard_action(CALCULATOR_ACTION_MULTIPLY,action);
	case KEY_SLASH:case KEY_KPSLASH:
		return calculator_keyboard_action(CALCULATOR_ACTION_DIVIDE,action);
	case KEY_KPLEFTPAREN:
		return calculator_keyboard_action(CALCULATOR_ACTION_LEFT_PAREN,action);
	case KEY_KPRIGHTPAREN:
		return calculator_keyboard_action(CALCULATOR_ACTION_RIGHT_PAREN,action);
	case KEY_F9:case KEY_KPPLUSMINUS:
		return calculator_keyboard_action(CALCULATOR_ACTION_SIGN_TOGGLE,action);
	case KEY_BACKSPACE:
		return calculator_keyboard_action(CALCULATOR_ACTION_BACKSPACE,action);
	case KEY_DELETE:case KEY_CLEAR:case KEY_C:
		return calculator_keyboard_action(CALCULATOR_ACTION_CLEAR,action);
	case KEY_ESC:return CALCULATOR_KEY_QUIT;
	default:return CALCULATOR_KEY_NONE;
	}
}
