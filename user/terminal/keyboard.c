/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<stdlib.h>
#include<string.h>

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

static const char*terminal_keypad_key(uint16_t code){
	switch(code){
	case KEY_KP0:return "\033Op";
	case KEY_KP1:return "\033Oq";
	case KEY_KP2:return "\033Or";
	case KEY_KP3:return "\033Os";
	case KEY_KP4:return "\033Ot";
	case KEY_KP5:return "\033Ou";
	case KEY_KP6:return "\033Ov";
	case KEY_KP7:return "\033Ow";
	case KEY_KP8:return "\033Ox";
	case KEY_KP9:return "\033Oy";
	case KEY_KPASTERISK:return "\033Oj";
	case KEY_KPPLUS:return "\033Ok";
	case KEY_KPCOMMA:return "\033Ol";
	case KEY_KPMINUS:return "\033Om";
	case KEY_KPDOT:return "\033On";
	case KEY_KPSLASH:return "\033Oo";
	case KEY_KPENTER:return "\033OM";
	case KEY_KPEQUAL:return "\033OX";
	default:return NULL;
	}
}

static size_t terminal_modified_key(
	char sequence[16],unsigned parameter,unsigned modifier,char final
){
	size_t length=0;
	sequence[length++]=0x1b,sequence[length++]='[';
	if(parameter>=10)sequence[length++]=(char)('0'+parameter/10);
	sequence[length++]=(char)('0'+parameter%10),sequence[length++]=';';
	sequence[length++]=(char)('0'+modifier),sequence[length++]=final;
	return length;
}

static const char*terminal_special_key(
	const terminal_app*app,uint16_t code,char modified[16],size_t*length
){
	const char*sequence=NULL;
	unsigned modifier=1U+(app->shift?1U:0U)+(app->alt?2U:0U)+(app->control?4U:0U);
	unsigned parameter=1;
	char final=0;
	switch(code){
	case KEY_UP:final='A';if(modifier==1)sequence=app->screen.application_cursor_keys?"\033OA":"\033[A";break;
	case KEY_DOWN:final='B';if(modifier==1)sequence=app->screen.application_cursor_keys?"\033OB":"\033[B";break;
	case KEY_RIGHT:final='C';if(modifier==1)sequence=app->screen.application_cursor_keys?"\033OC":"\033[C";break;
	case KEY_LEFT:final='D';if(modifier==1)sequence=app->screen.application_cursor_keys?"\033OD":"\033[D";break;
	case KEY_HOME:final='H';if(modifier==1)sequence=app->screen.application_cursor_keys?"\033OH":"\033[H";break;
	case KEY_END:final='F';if(modifier==1)sequence=app->screen.application_cursor_keys?"\033OF":"\033[F";break;
	case KEY_INSERT:parameter=2,final='~';if(modifier==1)sequence="\033[2~";break;
	case KEY_DELETE:parameter=3,final='~';if(modifier==1)sequence="\033[3~";break;
	case KEY_PAGEUP:parameter=5,final='~';if(modifier==1)sequence="\033[5~";break;
	case KEY_PAGEDOWN:parameter=6,final='~';if(modifier==1)sequence="\033[6~";break;
	case KEY_F1:final='P';if(modifier==1)sequence="\033OP";break;
	case KEY_F2:final='Q';if(modifier==1)sequence="\033OQ";break;
	case KEY_F3:final='R';if(modifier==1)sequence="\033OR";break;
	case KEY_F4:final='S';if(modifier==1)sequence="\033OS";break;
	case KEY_F5:parameter=15,final='~';if(modifier==1)sequence="\033[15~";break;
	case KEY_F6:parameter=17,final='~';if(modifier==1)sequence="\033[17~";break;
	case KEY_F7:parameter=18,final='~';if(modifier==1)sequence="\033[18~";break;
	case KEY_F8:parameter=19,final='~';if(modifier==1)sequence="\033[19~";break;
	case KEY_F9:parameter=20,final='~';if(modifier==1)sequence="\033[20~";break;
	case KEY_F10:parameter=21,final='~';if(modifier==1)sequence="\033[21~";break;
	case KEY_F11:parameter=23,final='~';if(modifier==1)sequence="\033[23~";break;
	case KEY_F12:parameter=24,final='~';if(modifier==1)sequence="\033[24~";break;
	default:return NULL;
	}
	if(sequence)*length=strlen(sequence);
	else *length=terminal_modified_key(modified,parameter,modifier,final),sequence=modified;
	return sequence;
}

static int terminal_queue_printable(terminal_app*app,uint8_t value){
	uint8_t sequence[2];
	size_t length=0;
	if(app->control){
		if(value>='a'&&value<='z')value=(uint8_t)(value-'a'+'A');
		if(value>='@'&&value<='_')value&=0x1f;
		else if(value==' ')value=0;
	}
	if(app->alt)sequence[length++]=0x1b;
	sequence[length++]=value;
	return terminal_app_queue_input(app,sequence,length);
}

int terminal_app_key(terminal_app*app,uint16_t code,int32_t value){
	const char*sequence;
	char modified[16];
	size_t length;
	uint8_t printable;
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
			if(terminal_app_clipboard_refresh(app)<0)return -1;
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
		app->view_offset=0;
		return terminal_app_paste(app);
	}
	if((app->control&&code==KEY_INSERT)&&app->selection_valid)
		return terminal_app_copy_selection(app);
	app->view_offset=0;
	terminal_app_selection_cancel(app);
	if(app->screen.application_keypad&&(sequence=terminal_keypad_key(code)))
		return terminal_app_queue_input(app,sequence,3);
	if(terminal_printable_key(app,code,&printable))
		return terminal_queue_printable(app,printable);
	switch(code){
	case KEY_ENTER:case KEY_KPENTER:printable='\r';return terminal_queue_printable(app,printable);
	case KEY_BACKSPACE:printable=0x7f;return terminal_queue_printable(app,printable);
	case KEY_ESC:printable=0x1b;return terminal_app_queue_input(app,&printable,1);
	case KEY_TAB:
		sequence=app->shift?"\033[Z":"\t";
		return terminal_app_queue_input(app,sequence,strlen(sequence));
	default:break;
	}
	if(!(sequence=terminal_special_key(app,code,modified,&length)))return 0;
	return terminal_app_queue_input(app,sequence,length);
}
