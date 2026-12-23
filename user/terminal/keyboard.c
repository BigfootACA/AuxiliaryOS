/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<stdlib.h>
#include<string.h>
#include<xkbcommon/xkbcommon-keysyms.h>

int terminal_input_reserve(terminal_app*app,size_t length){
	size_t used=app->input_length-app->input_offset,required,capacity;
	uint8_t*buffer;
	if(length>TERMINAL_INPUT_LIMIT-used){errno=ENOBUFS;return -1;}
	required=used+length;
	if(required<=app->input_capacity){
		if(app->input_offset&&app->input_length+length>app->input_capacity)
			memmove(app->input_buffer,app->input_buffer+app->input_offset,used),
			app->input_offset=0,app->input_length=used;
		return 0;
	}
	capacity=app->input_capacity?:256;
	while(capacity<required){
		if(capacity>=TERMINAL_INPUT_LIMIT/2){capacity=TERMINAL_INPUT_LIMIT;break;}
		capacity*=2;
	}
	if(!(buffer=malloc(capacity)))return -1;
	if(used)memcpy(buffer,app->input_buffer+app->input_offset,used);
	free(app->input_buffer);
	app->input_buffer=buffer,app->input_capacity=capacity;
	app->input_offset=0,app->input_length=used;
	return 0;
}

int terminal_app_queue_input(
	terminal_app*app,const void*data,size_t length
){
	if(!app||!app->initialized||(!data&&length)){errno=EINVAL;return -1;}
	if(!length)return 0;
	if(app->pty_fd<0||app->pty_eof){errno=EPIPE;return -1;}
	if(terminal_input_reserve(app,length)<0)return -1;
	memcpy(app->input_buffer+app->input_length,data,length);
	app->input_length+=length;
	return 0;
}

int terminal_app_flush_input(terminal_app*app){
	if(!app||!app->initialized){errno=EINVAL;return -1;}
	while(app->input_offset<app->input_length){
		ssize_t written=app->backend->write(
			app->backend_opaque,app->pty_fd,app->input_buffer+app->input_offset,
			app->input_length-app->input_offset
		);
		if(written<0){
			if(errno==EINTR)continue;
			if(errno==EAGAIN||errno==EWOULDBLOCK)return 0;
			return -1;
		}
		if(!written){errno=EIO;return -1;}
		app->input_offset+=(size_t)written;
	}
	app->input_offset=app->input_length=0;
	return 0;
}

void terminal_app_keyboard_reset(terminal_app*app){
	if(!app)return;
	app->shift=false,app->control=false,app->alt=false,app->meta=false;
}

static bool terminal_letter(uint16_t code,char*letter){
	static const char upper_row[]="qwertyuiop";
	static const char middle_row[]="asdfghjkl";
	static const char lower_row[]="zxcvbnm";
	if(code>=KEY_Q&&code<=KEY_P){*letter=upper_row[code-KEY_Q];return true;}
	if(code>=KEY_A&&code<=KEY_L){*letter=middle_row[code-KEY_A];return true;}
	if(code>=KEY_Z&&code<=KEY_M){*letter=lower_row[code-KEY_Z];return true;}
	return false;
}

static bool terminal_printable_key(
	const terminal_app*app,uint16_t code,uint8_t*value
){
	static const char digits[]="1234567890";
	static const char shifted_digits[]="!@#$%^&*()";
	char letter;
	if(terminal_letter(code,&letter)){
		if(app->shift!=app->caps_lock)letter=(char)(letter-'a'+'A');
		*value=(uint8_t)letter;
		return true;
	}
	if(code>=KEY_1&&code<=KEY_0){
		size_t index=code==KEY_0?9:code-KEY_1;
		*value=(uint8_t)(app->shift?shifted_digits[index]:digits[index]);
		return true;
	}
	switch(code){
	case KEY_SPACE:*value=' ';return true;
	case KEY_MINUS:*value=app->shift?'_':'-';return true;
	case KEY_EQUAL:*value=app->shift?'+':'=';return true;
	case KEY_LEFTBRACE:*value=app->shift?'{':'[';return true;
	case KEY_RIGHTBRACE:*value=app->shift?'}':']';return true;
	case KEY_BACKSLASH:*value=app->shift?'|':'\\';return true;
	case KEY_SEMICOLON:*value=app->shift?':':';';return true;
	case KEY_APOSTROPHE:*value=app->shift?'"':'\'';return true;
	case KEY_GRAVE:*value=app->shift?'~':'`';return true;
	case KEY_COMMA:*value=app->shift?'<':',';return true;
	case KEY_DOT:*value=app->shift?'>':'.';return true;
	case KEY_SLASH:*value=app->shift?'?':'/';return true;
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
	case KEY_KPPLUS:*value='+';return true;
	case KEY_KPMINUS:*value='-';return true;
	case KEY_KPASTERISK:*value='*';return true;
	case KEY_KPSLASH:*value='/';return true;
	default:return false;
	}
}

static uint32_t terminal_keysym(uint16_t code){
	if(code>=KEY_F1&&code<=KEY_F10)return XKB_KEY_F1+code-KEY_F1;
	switch(code){
	case KEY_KP0:return XKB_KEY_KP_0;
	case KEY_KP1:return XKB_KEY_KP_1;
	case KEY_KP2:return XKB_KEY_KP_2;
	case KEY_KP3:return XKB_KEY_KP_3;
	case KEY_KP4:return XKB_KEY_KP_4;
	case KEY_KP5:return XKB_KEY_KP_5;
	case KEY_KP6:return XKB_KEY_KP_6;
	case KEY_KP7:return XKB_KEY_KP_7;
	case KEY_KP8:return XKB_KEY_KP_8;
	case KEY_KP9:return XKB_KEY_KP_9;
	case KEY_KPASTERISK:return XKB_KEY_KP_Multiply;
	case KEY_KPPLUS:return XKB_KEY_KP_Add;
	case KEY_KPCOMMA:return XKB_KEY_KP_Separator;
	case KEY_KPMINUS:return XKB_KEY_KP_Subtract;
	case KEY_KPDOT:return XKB_KEY_KP_Decimal;
	case KEY_KPSLASH:return XKB_KEY_KP_Divide;
	case KEY_KPENTER:return XKB_KEY_KP_Enter;
	case KEY_KPEQUAL:return XKB_KEY_KP_Equal;
	case KEY_ENTER:return XKB_KEY_Return;
	case KEY_ESC:return XKB_KEY_Escape;
	case KEY_UP:return XKB_KEY_Up;
	case KEY_DOWN:return XKB_KEY_Down;
	case KEY_LEFT:return XKB_KEY_Left;
	case KEY_RIGHT:return XKB_KEY_Right;
	case KEY_HOME:return XKB_KEY_Home;
	case KEY_END:return XKB_KEY_End;
	case KEY_PAGEUP:return XKB_KEY_Page_Up;
	case KEY_PAGEDOWN:return XKB_KEY_Page_Down;
	case KEY_INSERT:return XKB_KEY_Insert;
	case KEY_DELETE:return XKB_KEY_Delete;
	case KEY_F11:return XKB_KEY_F11;
	case KEY_F12:return XKB_KEY_F12;
	default:return XKB_KEY_NoSymbol;
	}
}

static int terminal_send_key(terminal_app*app,uint32_t sym,uint32_t unicode){
	unsigned mods=(app->shift?TSM_SHIFT_MASK:0)|(app->control?TSM_CONTROL_MASK:0)|
		(app->alt?TSM_ALT_MASK:0)|(app->meta?TSM_LOGO_MASK:0);
	app->write_error=0;
	(void)tsm_vte_handle_keyboard(app->vte,sym,sym,mods,unicode);
	if(app->write_error){errno=app->write_error;return -1;}
	return 0;
}

int terminal_app_key(terminal_app*app,uint16_t code,int32_t value){
	uint8_t printable;
	uint32_t sym;
	bool pressed=value!=0;
	if(!app||!app->initialized||value<0||value>2){errno=EINVAL;return -1;}
	switch(code){
	case KEY_LEFTSHIFT:case KEY_RIGHTSHIFT:app->shift=pressed;return 0;
	case KEY_LEFTCTRL:case KEY_RIGHTCTRL:app->control=pressed;return 0;
	case KEY_LEFTALT:case KEY_RIGHTALT:app->alt=pressed;return 0;
	case KEY_LEFTMETA:case KEY_RIGHTMETA:app->meta=pressed;return 0;
	case KEY_CAPSLOCK:if(value==1)app->caps_lock=!app->caps_lock;return 0;
	default:break;
	}
	if(!value)return 0;
	if(app->control&&app->shift&&code==KEY_F)return terminal_app_search_begin(app);
	if(app->search_active){
		if(code==KEY_ESC){terminal_app_search_close(app);return 0;}
		if(code==KEY_ENTER||code==KEY_KPENTER||code==KEY_F3)
			return terminal_app_search_next(app,app->shift)<0?-1:0;
		if(code==KEY_BACKSPACE)return terminal_app_search_backspace(app)<0?-1:0;
		if(app->control&&code==KEY_U)return terminal_app_search_clear(app)<0?-1:0;
		if(app->control&&code==KEY_V){
			int result;
			if(terminal_app_clipboard_refresh(app)<0){
				app->clipboard_failed=app->dirty=true;
				return 0;
			}
			if(!app->clipboard_length)return 0;
			result=terminal_app_search_insert(
				app,app->clipboard,app->clipboard_length
			);
			if(result<0&&(errno==EINVAL||errno==ENOSPC))return 0;
			return result<0?-1:0;
		}
		if(!app->control&&!app->alt&&!app->meta&&
			terminal_printable_key(app,code,&printable))
			return terminal_app_search_insert(app,(char*)&printable,1)<0?-1:0;
		return 0;
	}
	if(app->shift&&code==KEY_PAGEUP)
		return terminal_app_scroll(app,(int64_t)(app->screen.rows>1?app->screen.rows-1:1));
	if(app->shift&&code==KEY_PAGEDOWN)
		return terminal_app_scroll(app,-(int64_t)(app->screen.rows>1?app->screen.rows-1:1));
	if(app->control&&app->shift&&code==KEY_C){
		if(app->selection_valid)return terminal_app_copy_selection(app);
		return 0;
	}
	if((app->control&&app->shift&&code==KEY_V)||(app->shift&&code==KEY_INSERT)){
		(void)terminal_app_scroll(app,-(int64_t)app->view_offset);
		return terminal_app_paste(app);
	}
	if((app->control&&code==KEY_INSERT)&&app->selection_valid)
		return terminal_app_copy_selection(app);
	(void)terminal_app_scroll(app,-(int64_t)app->view_offset);
	app->velocity=0;
	terminal_app_selection_cancel(app);
	if((sym=terminal_keysym(code)))return terminal_send_key(app,sym,TSM_VTE_INVALID);
	if(terminal_printable_key(app,code,&printable))
		return terminal_send_key(app,printable,printable);
	switch(code){
	case KEY_BACKSPACE:return terminal_send_key(app,XKB_KEY_NoSymbol,0x7f);
	case KEY_TAB:
		return terminal_send_key(app,app->shift?XKB_KEY_ISO_Left_Tab:XKB_KEY_Tab,TSM_VTE_INVALID);
	default:break;
	}
	return 0;
}
