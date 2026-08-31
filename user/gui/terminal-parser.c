/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>

static const gui_color gui_terminal_colors[16]={
	GUI_COLOR(0,0,0,255),GUI_COLOR(205,49,49,255),
	GUI_COLOR(13,188,121,255),GUI_COLOR(229,229,16,255),
	GUI_COLOR(36,114,200,255),GUI_COLOR(188,63,188,255),
	GUI_COLOR(17,168,205,255),GUI_COLOR(229,229,229,255),
	GUI_COLOR(102,102,102,255),GUI_COLOR(241,76,76,255),
	GUI_COLOR(35,209,139,255),GUI_COLOR(245,245,67,255),
	GUI_COLOR(59,142,234,255),GUI_COLOR(214,112,214,255),
	GUI_COLOR(41,184,219,255),GUI_COLOR(255,255,255,255),
};

static uint32_t gui_terminal_parameter(
	const gui_terminal*terminal,size_t index,uint32_t fallback,bool zero_is_default
){
	uint32_t value;
	if(index>=terminal->csi_count)return fallback;
	value=terminal->csi_parameters[index];
	if(value==UINT32_MAX||(zero_is_default&&!value))return fallback;
	return value;
}

static size_t gui_terminal_position(uint32_t value,size_t limit){
	if(!limit)return 0;
	return value>=limit?limit-1:value;
}

static void gui_terminal_row_bounds(
	const gui_terminal*terminal,size_t*top,size_t*bottom
){
	if(terminal->origin_mode){
		*top=terminal->scroll_top;
		*bottom=terminal->scroll_bottom;
	}else{
		*top=0;
		*bottom=terminal->rows;
	}
}

static size_t gui_terminal_row_position(const gui_terminal*terminal,uint32_t value){
	size_t top,bottom;
	gui_terminal_row_bounds(terminal,&top,&bottom);
	return top+gui_terminal_position(value,bottom-top);
}

static void gui_terminal_home_cursor(gui_terminal*terminal){
	(void)gui_terminal_set_cursor(
		terminal,0,terminal->origin_mode?terminal->scroll_top:0
	);
}

static void gui_terminal_save_cursor(gui_terminal*terminal){
	terminal->saved_column=terminal->cursor_column;
	terminal->saved_row=terminal->cursor_row;
	terminal->saved_foreground=terminal->foreground;
	terminal->saved_background=terminal->background;
	terminal->saved_attributes=terminal->attributes;
	terminal->saved_origin_mode=terminal->origin_mode;
	terminal->saved_autowrap=terminal->autowrap;
	terminal->saved_wrap_pending=terminal->wrap_pending;
	terminal->saved_g0_graphics=terminal->g0_graphics;
	terminal->saved_g1_graphics=terminal->g1_graphics;
	terminal->saved_use_g1=terminal->use_g1;
}

static void gui_terminal_restore_cursor(gui_terminal*terminal){
	size_t top,bottom;
	terminal->cursor_column=terminal->saved_column<terminal->columns?
		terminal->saved_column:terminal->columns-1;
	terminal->foreground=terminal->saved_foreground;
	terminal->background=terminal->saved_background;
	terminal->attributes=terminal->saved_attributes;
	terminal->origin_mode=terminal->saved_origin_mode;
	terminal->autowrap=terminal->saved_autowrap;
	terminal->g0_graphics=terminal->saved_g0_graphics;
	terminal->g1_graphics=terminal->saved_g1_graphics;
	terminal->use_g1=terminal->saved_use_g1;
	gui_terminal_row_bounds(terminal,&top,&bottom);
	terminal->cursor_row=terminal->saved_row;
	if(terminal->cursor_row<top)terminal->cursor_row=top;
	if(terminal->cursor_row>=bottom)terminal->cursor_row=bottom-1;
	terminal->wrap_pending=terminal->saved_wrap_pending&&terminal->autowrap&&
		terminal->cursor_column+1==terminal->columns;
	gui_terminal_damage(terminal,0,terminal->rows);
}

static void gui_terminal_move_relative(gui_terminal*terminal,int64_t columns,int64_t rows){
	int64_t column=(int64_t)terminal->cursor_column+columns;
	int64_t row=(int64_t)terminal->cursor_row+rows;
	size_t top,bottom;
	gui_terminal_row_bounds(terminal,&top,&bottom);
	if(column<0)column=0;
	if(row<(int64_t)top)row=(int64_t)top;
	if((uint64_t)column>=terminal->columns)column=(int64_t)terminal->columns-1;
	if((uint64_t)row>=bottom)row=(int64_t)bottom-1;
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
	terminal->cursor_column=(size_t)column,terminal->cursor_row=(size_t)row;
	terminal->wrap_pending=false;
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
}

static gui_color gui_terminal_cube_color(uint32_t index){
	if(index<16)return gui_terminal_colors[index];
	if(index<232){
		uint32_t value=index-16;
		uint8_t red=(uint8_t)(value/36),green=(uint8_t)((value/6)%6),blue=(uint8_t)(value%6);
		red=red?55+red*40:0,green=green?55+green*40:0,blue=blue?55+blue*40:0;
		return GUI_COLOR(red,green,blue,255);
	}
	if(index<256){
		uint8_t gray=(uint8_t)(8+(index-232)*10);
		return GUI_COLOR(gray,gray,gray,255);
	}
	return GUI_COLOR_WHITE;
}

static size_t gui_terminal_sgr_color(
	gui_terminal*terminal,size_t index,gui_color*color
){
	uint32_t mode=gui_terminal_parameter(terminal,index+1,UINT32_MAX,false);
	if(mode==5&&index+2<terminal->csi_count){
		*color=gui_terminal_cube_color(gui_terminal_parameter(terminal,index+2,0,false));
		return 2;
	}
	if(mode==2&&index+4<terminal->csi_count){
		uint32_t red=gui_terminal_parameter(terminal,index+2,0,false);
		uint32_t green=gui_terminal_parameter(terminal,index+3,0,false);
		uint32_t blue=gui_terminal_parameter(terminal,index+4,0,false);
		*color=GUI_COLOR(red>255?255:red,green>255?255:green,blue>255?255:blue,255);
		return 4;
	}
	return 0;
}

static void gui_terminal_sgr(gui_terminal*terminal){
	for(size_t index=0;index<terminal->csi_count;index++){
		uint32_t parameter=gui_terminal_parameter(terminal,index,0,false);
		if(parameter==0){
			terminal->foreground=terminal->default_foreground;
			terminal->background=terminal->default_background;
			terminal->attributes=0;
		}else if(parameter==1)terminal->attributes|=GUI_TERMINAL_BOLD;
		else if(parameter==2)terminal->attributes|=GUI_TERMINAL_DIM;
		else if(parameter==3)terminal->attributes|=GUI_TERMINAL_ITALIC;
		else if(parameter==4)terminal->attributes|=GUI_TERMINAL_UNDERLINE;
		else if(parameter==5||parameter==6)terminal->attributes|=GUI_TERMINAL_BLINK;
		else if(parameter==7)terminal->attributes|=GUI_TERMINAL_INVERSE;
		else if(parameter==8)terminal->attributes|=GUI_TERMINAL_HIDDEN;
		else if(parameter==9)terminal->attributes|=GUI_TERMINAL_STRIKETHROUGH;
		else if(parameter==22)terminal->attributes&=~(GUI_TERMINAL_BOLD|GUI_TERMINAL_DIM);
		else if(parameter==23)terminal->attributes&=~GUI_TERMINAL_ITALIC;
		else if(parameter==24)terminal->attributes&=~GUI_TERMINAL_UNDERLINE;
		else if(parameter==25)terminal->attributes&=~GUI_TERMINAL_BLINK;
		else if(parameter==27)terminal->attributes&=~GUI_TERMINAL_INVERSE;
		else if(parameter==28)terminal->attributes&=~GUI_TERMINAL_HIDDEN;
		else if(parameter==29)terminal->attributes&=~GUI_TERMINAL_STRIKETHROUGH;
		else if(parameter>=30&&parameter<=37)terminal->foreground=gui_terminal_colors[parameter-30];
		else if(parameter==38)index+=gui_terminal_sgr_color(terminal,index,&terminal->foreground);
		else if(parameter==39)terminal->foreground=terminal->default_foreground;
		else if(parameter>=40&&parameter<=47)terminal->background=gui_terminal_colors[parameter-40];
		else if(parameter==48)index+=gui_terminal_sgr_color(terminal,index,&terminal->background);
		else if(parameter==49)terminal->background=terminal->default_background;
		else if(parameter>=90&&parameter<=97)terminal->foreground=gui_terminal_colors[parameter-90+8];
		else if(parameter>=100&&parameter<=107)terminal->background=gui_terminal_colors[parameter-100+8];
	}
}

static void gui_terminal_erase_display(gui_terminal*terminal,uint32_t mode){
	terminal->wrap_pending=false;
	if(mode==0){
		gui_terminal_clear_columns(terminal,terminal->cursor_row,terminal->cursor_column,terminal->columns);
		gui_terminal_clear_rows(terminal,terminal->cursor_row+1,terminal->rows);
	}else if(mode==1){
		gui_terminal_clear_rows(terminal,0,terminal->cursor_row);
		gui_terminal_clear_columns(terminal,terminal->cursor_row,0,terminal->cursor_column+1);
	}else if(mode==2||mode==3)gui_terminal_clear_rows(terminal,0,terminal->rows);
}

static void gui_terminal_erase_line(gui_terminal*terminal,uint32_t mode){
	terminal->wrap_pending=false;
	if(mode==0)gui_terminal_clear_columns(
		terminal,terminal->cursor_row,terminal->cursor_column,terminal->columns
	);
	else if(mode==1)gui_terminal_clear_columns(
		terminal,terminal->cursor_row,0,terminal->cursor_column+1
	);
	else if(mode==2)gui_terminal_clear_columns(terminal,terminal->cursor_row,0,terminal->columns);
}

static void gui_terminal_set_mouse_mode(
	gui_terminal*terminal,gui_terminal_mouse_mode mode,bool enabled
){
	if(enabled)terminal->mouse_mode=mode;
	else if(terminal->mouse_mode==mode)terminal->mouse_mode=GUI_TERMINAL_MOUSE_DISABLED;
}

static void gui_terminal_private_mode(
	gui_terminal*terminal,uint32_t mode,bool enabled
){
	switch(mode){
	case 1:terminal->application_cursor_keys=enabled;break;
	case 5:
		if(terminal->reverse_video!=enabled){
			terminal->reverse_video=enabled;
			gui_terminal_damage(terminal,0,terminal->rows);
		}
		break;
	case 6:
		terminal->origin_mode=enabled;
		gui_terminal_home_cursor(terminal);
		break;
	case 7:
		terminal->autowrap=enabled;
		if(!enabled)terminal->wrap_pending=false;
		break;
	case 9:gui_terminal_set_mouse_mode(terminal,GUI_TERMINAL_MOUSE_X10,enabled);break;
	case 25:gui_terminal_set_cursor_visible(terminal,enabled);break;
	case 47:(void)gui_terminal_switch_buffer(terminal,enabled);break;
	case 1000:gui_terminal_set_mouse_mode(terminal,GUI_TERMINAL_MOUSE_BUTTON,enabled);break;
	case 1002:gui_terminal_set_mouse_mode(terminal,GUI_TERMINAL_MOUSE_DRAG,enabled);break;
	case 1003:gui_terminal_set_mouse_mode(terminal,GUI_TERMINAL_MOUSE_ANY,enabled);break;
	case 1004:terminal->focus_reporting=enabled;break;
	case 1006:terminal->mouse_sgr=enabled;break;
	case 1047:
		if(enabled){
			if(gui_terminal_switch_buffer(terminal,true))gui_terminal_clear_screen(terminal,true);
		}else if(terminal->alternate_active){
			gui_terminal_clear_screen(terminal,true);
			(void)gui_terminal_switch_buffer(terminal,false);
		}
		break;
	case 1048:
		if(enabled)gui_terminal_save_cursor(terminal);
		else gui_terminal_restore_cursor(terminal);
		break;
	case 1049:
		if(enabled){
			gui_terminal_save_cursor(terminal);
			if(gui_terminal_switch_buffer(terminal,true))gui_terminal_clear_screen(terminal,true);
		}else{
			if(terminal->alternate_active){
				gui_terminal_clear_screen(terminal,true);
				(void)gui_terminal_switch_buffer(terminal,false);
			}
			gui_terminal_restore_cursor(terminal);
		}
		break;
	case 2004:terminal->bracketed_paste=enabled;break;
	default:break;
	}
}

static void gui_terminal_standard_mode(
	gui_terminal*terminal,uint32_t mode,bool enabled
){
	if(mode==4)terminal->insert_mode=enabled;
}

static void gui_terminal_repeat(gui_terminal*terminal,size_t count){
	uint32_t code=terminal->last_graphic_code;
	if(!code)return;
	if(count>UINT16_MAX)count=UINT16_MAX;
	while(count--)gui_terminal_put(terminal,code);
}

static void gui_terminal_set_scroll_region(gui_terminal*terminal){
	size_t top=gui_terminal_parameter(terminal,0,1,true);
	uint32_t raw_bottom=gui_terminal_parameter(terminal,1,0,false);
	size_t bottom=raw_bottom?raw_bottom:terminal->rows;
	if(top>=bottom||bottom>terminal->rows)return;
	terminal->scroll_top=top-1;
	terminal->scroll_bottom=bottom;
	gui_terminal_home_cursor(terminal);
}

static int gui_terminal_respond(gui_terminal*terminal,const void*data,size_t length){
	if(!terminal->response)return 0;
	if(terminal->response(terminal->response_opaque,data,length)<0)return -1;
	return 0;
}

static int gui_terminal_device_attributes(gui_terminal*terminal){
	static const char response[]="\033[?1;2c";
	uint32_t mode=gui_terminal_parameter(terminal,0,0,false);
	if(terminal->csi_private||mode)return 0;
	return gui_terminal_respond(terminal,response,sizeof(response)-1);
}

static int gui_terminal_status_report(gui_terminal*terminal){
	char response[64];
	uint32_t mode=gui_terminal_parameter(terminal,0,0,false);
	size_t row,column;
	int length;
	if(!terminal->csi_private&&mode==5)return gui_terminal_respond(terminal,"\033[0n",4);
	if(mode!=6)return 0;
	row=terminal->cursor_row+1,column=terminal->cursor_column+1;
	if(terminal->origin_mode)
		row=terminal->cursor_row>=terminal->scroll_top?
			terminal->cursor_row-terminal->scroll_top+1:1;
	length=snprintf(
		response,sizeof(response),terminal->csi_private?"\033[?%zu;%zuR":"\033[%zu;%zuR",
		row,column
	);
	if(length<0||(size_t)length>=sizeof(response)){errno=EOVERFLOW;return -1;}
	return gui_terminal_respond(terminal,response,(size_t)length);
}

static int gui_terminal_csi_final(gui_terminal*terminal,uint8_t final){
	uint32_t first=gui_terminal_parameter(terminal,0,1,true);
	switch(final){
	case '@':gui_terminal_insert_characters(terminal,first);break;
	case 'A':gui_terminal_move_relative(terminal,0,-(int64_t)first);break;
	case 'B':gui_terminal_move_relative(terminal,0,first);break;
	case 'C':gui_terminal_move_relative(terminal,first,0);break;
	case 'D':gui_terminal_move_relative(terminal,-(int64_t)first,0);break;
	case 'E':gui_terminal_move_relative(terminal,0,first);terminal->cursor_column=0;break;
	case 'F':gui_terminal_move_relative(terminal,0,-(int64_t)first);terminal->cursor_column=0;break;
	case 'G':
		gui_terminal_set_cursor(
			terminal,gui_terminal_position(first-1,terminal->columns),terminal->cursor_row
		);
		break;
	case 'H':
	case 'f':
		gui_terminal_set_cursor(
			terminal,
			gui_terminal_position(
				gui_terminal_parameter(terminal,1,1,true)-1,terminal->columns
			),
			gui_terminal_row_position(terminal,first-1)
		);
		break;
	case 'I':gui_terminal_tab_forward(terminal,first);break;
	case 'J':gui_terminal_erase_display(terminal,gui_terminal_parameter(terminal,0,0,false));break;
	case 'K':gui_terminal_erase_line(terminal,gui_terminal_parameter(terminal,0,0,false));break;
	case 'L':gui_terminal_insert_lines(terminal,first);break;
	case 'M':gui_terminal_delete_lines(terminal,first);break;
	case 'P':gui_terminal_delete_characters(terminal,first);break;
	case 'S':gui_terminal_scroll_up(terminal,first);break;
	case 'T':gui_terminal_scroll_down(terminal,first);break;
	case 'X':gui_terminal_erase_characters(terminal,first);break;
	case 'Z':gui_terminal_tab_backward(terminal,first);break;
	case 'b':gui_terminal_repeat(terminal,first);break;
	case 'c':return gui_terminal_device_attributes(terminal);
	case 'd':
		gui_terminal_set_cursor(
			terminal,terminal->cursor_column,gui_terminal_row_position(terminal,first-1)
		);
		break;
	case 'm':gui_terminal_sgr(terminal);break;
	case 'n':return gui_terminal_status_report(terminal);
	case 'g':
		if(!terminal->csi_private){
			uint32_t mode=gui_terminal_parameter(terminal,0,0,false);
			if(!mode)gui_terminal_set_tab_stop(terminal,terminal->cursor_column,false);
			else if(mode==3)gui_terminal_clear_tab_stops(terminal);
		}
		break;
	case 'r':if(!terminal->csi_private)gui_terminal_set_scroll_region(terminal);break;
	case 's':gui_terminal_save_cursor(terminal);break;
	case 'u':gui_terminal_restore_cursor(terminal);break;
	case 'h':
	case 'l':
		for(size_t index=0;index<terminal->csi_count;index++){
			uint32_t mode=terminal->csi_parameters[index];
			if(mode==UINT32_MAX)continue;
			if(terminal->csi_private)gui_terminal_private_mode(terminal,mode,final=='h');
			else gui_terminal_standard_mode(terminal,mode,final=='h');
		}
		break;
	default:break;
	}
	return 0;
}

static int gui_terminal_csi_intermediate_final(gui_terminal*terminal,uint8_t final){
	uint32_t parameter=terminal->csi_parameters[0];
	if(terminal->csi_intermediate=='!'&&final=='p'&&!terminal->csi_private&&
		terminal->csi_count==1&&(parameter==UINT32_MAX||!parameter))gui_terminal_soft_reset(terminal);
	return 0;
}

static void gui_terminal_csi_start(gui_terminal*terminal){
	terminal->parser_state=GUI_TERMINAL_PARSE_CSI;
	terminal->csi_count=1,terminal->csi_intermediate=0;
	terminal->csi_private=false,terminal->csi_invalid=false;
	for(size_t index=0;index<GUI_TERMINAL_CSI_PARAMETERS;index++)
		terminal->csi_parameters[index]=UINT32_MAX;
}

static void gui_terminal_osc_start(gui_terminal*terminal){
	terminal->parser_state=GUI_TERMINAL_PARSE_OSC;
	terminal->osc_command=0,terminal->osc_length=0;
	terminal->osc_has_command=false,terminal->osc_command_complete=false;
	terminal->osc_overflow=false;
}

static void gui_terminal_osc_finish(gui_terminal*terminal){
	if(terminal->osc_command_complete&&!terminal->osc_overflow&&
		(terminal->osc_command==0||terminal->osc_command==2)){
		terminal->osc_buffer[terminal->osc_length]=0;
		for(size_t index=0;index<=terminal->osc_length;index++)
			terminal->title[index]=terminal->osc_buffer[index];
		terminal->title_changed=true;
	}
	terminal->parser_state=GUI_TERMINAL_PARSE_TEXT;
	terminal->osc_length=0,terminal->osc_overflow=false;
}

static void gui_terminal_osc_byte(gui_terminal*terminal,uint8_t byte){
	if(terminal->parser_state==GUI_TERMINAL_PARSE_OSC_ESCAPE){
		if(byte=='\\'){gui_terminal_osc_finish(terminal);return;}
		terminal->parser_state=GUI_TERMINAL_PARSE_OSC;
		terminal->osc_overflow=true;
	}
	if(byte==0x07){gui_terminal_osc_finish(terminal);return;}
	if(byte==0x1b){terminal->parser_state=GUI_TERMINAL_PARSE_OSC_ESCAPE;return;}
	if(!terminal->osc_command_complete){
		if(byte>='0'&&byte<='9'){
			uint32_t digit=byte-'0';
			terminal->osc_has_command=true;
			if(terminal->osc_command<=(UINT32_MAX-digit)/10)
				terminal->osc_command=terminal->osc_command*10+digit;
			else terminal->osc_overflow=true;
			return;
		}
		if(byte==';'&&terminal->osc_has_command){terminal->osc_command_complete=true;return;}
		terminal->osc_overflow=true;
		return;
	}
	if(byte==0)return;
	if(terminal->osc_command!=0&&terminal->osc_command!=2)return;
	if(terminal->osc_length+1<sizeof(terminal->osc_buffer))
		terminal->osc_buffer[terminal->osc_length++]=(char)byte;
	else terminal->osc_overflow=true;
}

static uint32_t gui_terminal_graphic_code(const gui_terminal*terminal,uint8_t byte){
	static const uint32_t graphics[]={
		0x25c6,0x2592,0x2409,0x240c,0x240d,0x240a,0x00b0,0x00b1,
		0x2424,0x240b,0x2518,0x2510,0x250c,0x2514,0x253c,0x23ba,
		0x23bb,0x2500,0x23bc,0x23bd,0x251c,0x2524,0x2534,0x252c,
		0x2502,0x2264,0x2265,0x03c0,0x2260,0x00a3,0x00b7,
	};
	bool enabled=terminal->use_g1?terminal->g1_graphics:terminal->g0_graphics;
	if(!enabled||byte<0x60||byte>0x7e)return byte;
	return graphics[byte-0x60];
}

static int gui_terminal_ascii(gui_terminal*terminal,uint8_t byte){
	if(terminal->parser_state==GUI_TERMINAL_PARSE_CHARSET_G0||
		terminal->parser_state==GUI_TERMINAL_PARSE_CHARSET_G1){
		bool graphics=byte=='0';
		if(byte==0x1b){terminal->parser_state=GUI_TERMINAL_PARSE_ESCAPE;return 0;}
		if(byte=='0'||byte=='B'){
			if(terminal->parser_state==GUI_TERMINAL_PARSE_CHARSET_G0)
				terminal->g0_graphics=graphics;
			else terminal->g1_graphics=graphics;
		}
		terminal->parser_state=GUI_TERMINAL_PARSE_TEXT;
		return 0;
	}
	if(terminal->parser_state==GUI_TERMINAL_PARSE_ESCAPE){
		terminal->parser_state=GUI_TERMINAL_PARSE_TEXT;
		if(byte=='[')gui_terminal_csi_start(terminal);
		else if(byte==']')gui_terminal_osc_start(terminal);
		else if(byte=='(')terminal->parser_state=GUI_TERMINAL_PARSE_CHARSET_G0;
		else if(byte==')')terminal->parser_state=GUI_TERMINAL_PARSE_CHARSET_G1;
		else if(byte=='7')gui_terminal_save_cursor(terminal);
		else if(byte=='8')gui_terminal_restore_cursor(terminal);
		else if(byte=='D')gui_terminal_linefeed(terminal);
		else if(byte=='E'){
			terminal->cursor_column=0;
			gui_terminal_linefeed(terminal);
		}else if(byte=='H')gui_terminal_set_tab_stop(terminal,terminal->cursor_column,true);
		else if(byte=='M')gui_terminal_reverse_index(terminal);
		else if(byte=='=')terminal->application_keypad=true;
		else if(byte=='>')terminal->application_keypad=false;
		else if(byte=='c')return gui_terminal_reset(terminal);
		return 0;
	}
	if(terminal->parser_state==GUI_TERMINAL_PARSE_CSI){
		uint32_t*parameter=&terminal->csi_parameters[terminal->csi_count-1];
		int result=0;
		if(byte==0x1b){terminal->parser_state=GUI_TERMINAL_PARSE_ESCAPE;return 0;}
		if(byte==0x18||byte==0x1a){terminal->parser_state=GUI_TERMINAL_PARSE_TEXT;return 0;}
		if(byte<0x20)return 0;
		if(byte==0x7f)return 0;
		if(byte>=0x30&&byte<=0x3f){
			if(terminal->csi_intermediate){terminal->csi_invalid=true;return 0;}
			if(byte=='?'&&terminal->csi_count==1&&*parameter==UINT32_MAX&&!terminal->csi_private){
				terminal->csi_private=true;
				return 0;
			}
			if(byte>='0'&&byte<='9'&&!terminal->csi_invalid){
				if(*parameter==UINT32_MAX)*parameter=0;
				if(*parameter<UINT32_MAX/10)*parameter=*parameter*10+(byte-'0');
				else *parameter=UINT32_MAX-1;
				return 0;
			}
			if(byte==';'&&!terminal->csi_invalid){
				if(terminal->csi_count<GUI_TERMINAL_CSI_PARAMETERS)terminal->csi_count++;
				else terminal->csi_invalid=true;
				return 0;
			}
			terminal->csi_invalid=true;
			return 0;
		}
		if(byte>=0x20&&byte<=0x2f){
			if(terminal->csi_intermediate)terminal->csi_invalid=true;
			else terminal->csi_intermediate=byte;
			return 0;
		}
		if(byte>=0x40&&byte<=0x7e&&!terminal->csi_invalid){
			if(terminal->csi_intermediate)
				result=gui_terminal_csi_intermediate_final(terminal,byte);
			else result=gui_terminal_csi_final(terminal,byte);
		}
		terminal->parser_state=GUI_TERMINAL_PARSE_TEXT;
		return result;
	}
	if(byte==0x0e){terminal->use_g1=true;return 0;}
	if(byte==0x0f){terminal->use_g1=false;return 0;}
	if(byte==0x1b){terminal->parser_state=GUI_TERMINAL_PARSE_ESCAPE;return 0;}
	if(byte=='\r'){
		gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
		terminal->cursor_column=0,terminal->wrap_pending=false;
		return 0;
	}
	if(byte=='\n'){gui_terminal_linefeed(terminal);return 0;}
	if(byte=='\b'){
		gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
		terminal->wrap_pending=false;
		if(terminal->cursor_column)terminal->cursor_column--;
		return 0;
	}
	if(byte=='\t'){
		gui_terminal_tab_forward(terminal,1);
		return 0;
	}
	if(byte>=0x20&&byte!=0x7f)
		gui_terminal_put(terminal,gui_terminal_graphic_code(terminal,byte));
	return 0;
}

static int gui_terminal_code(gui_terminal*terminal,uint32_t code){
	if(code<0x80)return gui_terminal_ascii(terminal,(uint8_t)code);
	if(terminal->parser_state==GUI_TERMINAL_PARSE_TEXT)gui_terminal_put(terminal,code);
	return 0;
}

static int gui_terminal_feed_byte(gui_terminal*terminal,uint8_t byte){
	if(terminal->parser_state==GUI_TERMINAL_PARSE_OSC||
		terminal->parser_state==GUI_TERMINAL_PARSE_OSC_ESCAPE){
		gui_terminal_osc_byte(terminal,byte);
		return 0;
	}
	for(;;){
		if(terminal->utf8_length){
			if((byte&0xc0)!=0x80){
				terminal->utf8_length=terminal->utf8_expected=0;
				if(gui_terminal_code(terminal,0xfffd)<0)return -1;
				continue;
			}
			terminal->utf8[terminal->utf8_length++]=byte;
			if(terminal->utf8_length==terminal->utf8_expected){
				size_t used;
				uint32_t code;
				if(gui_utf8_decode((const char*)terminal->utf8,terminal->utf8_length,&used,&code)<0)
					code=0xfffd;
				terminal->utf8_length=terminal->utf8_expected=0;
				return gui_terminal_code(terminal,code);
			}
			return 0;
		}
		if(byte<0x80)return gui_terminal_ascii(terminal,byte);
		if((byte&0xe0)==0xc0)terminal->utf8_expected=2;
		else if((byte&0xf0)==0xe0)terminal->utf8_expected=3;
		else if((byte&0xf8)==0xf0)terminal->utf8_expected=4;
		else return gui_terminal_code(terminal,0xfffd);
		terminal->utf8[0]=byte,terminal->utf8_length=1;
		return 0;
	}
}

int gui_terminal_feed(gui_terminal*terminal,const void*data,size_t length){
	const uint8_t*bytes=data;
	if(!gui_terminal_valid(terminal)||(!data&&length)){errno=EINVAL;return -1;}
	for(size_t index=0;index<length;index++)
		if(gui_terminal_feed_byte(terminal,bytes[index])<0)return -1;
	return 0;
}
