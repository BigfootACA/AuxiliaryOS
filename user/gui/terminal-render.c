/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>
#include<limits.h>

static size_t gui_terminal_encode(uint32_t code,char text[4]){
	if(code<0x80){text[0]=(char)code;return 1;}
	if(code<0x800){
		text[0]=(char)(0xc0|(code>>6)),text[1]=(char)(0x80|(code&0x3f));
		return 2;
	}
	if(code<0x10000){
		text[0]=(char)(0xe0|(code>>12));
		text[1]=(char)(0x80|((code>>6)&0x3f)),text[2]=(char)(0x80|(code&0x3f));
		return 3;
	}
	text[0]=(char)(0xf0|(code>>18)),text[1]=(char)(0x80|((code>>12)&0x3f));
	text[2]=(char)(0x80|((code>>6)&0x3f)),text[3]=(char)(0x80|(code&0x3f));
	return 4;
}

static int gui_terminal_draw_italic(
	gui_canvas*canvas,const gui_rect*rect,const gui_font*font,
	uint32_t code,gui_color color
){
	uint8_t rows[8]={0};
	if(font->glyph(font,code,rows,sizeof(rows))<0)return -1;
	for(unsigned y=0;y<font->glyph_height;y++){
		unsigned shift=(font->glyph_height-1U-y)/4U;
		for(unsigned x=0;x<font->glyph_width;x++){
			int64_t draw_x=(int64_t)rect->x+x+shift;
			int64_t draw_y=(int64_t)rect->y+y;
			if(!(rows[y]&(0x80U>>x))||x+shift>=rect->width)continue;
			if(draw_x<INT32_MIN||draw_x>INT32_MAX||draw_y<INT32_MIN||draw_y>INT32_MAX)continue;
			if(gui_canvas_put_pixel(canvas,(int32_t)draw_x,(int32_t)draw_y,color)<0)return -1;
		}
	}
	return 0;
}

static int gui_terminal_draw_rule(
	gui_canvas*canvas,const gui_rect*rect,unsigned offset,gui_color color
){
	int64_t y=(int64_t)rect->y+offset;
	gui_rect line;
	if(y>INT32_MAX)return 0;
	line=(gui_rect){rect->x,(int32_t)y,rect->width,1};
	return gui_canvas_fill_rect(canvas,&line,color);
}

static int gui_terminal_draw_cell(
	gui_canvas*canvas,const gui_terminal_cell*cell,
	const gui_rect*rect,const gui_font*font,bool cursor
){
	gui_color foreground=cell->foreground,background=cell->background,swap;
	if(cell->attributes&GUI_TERMINAL_BOLD)
		foreground=gui_theme_blend(GUI_COLOR_WHITE,foreground,64);
	if(cell->attributes&GUI_TERMINAL_DIM)
		foreground=gui_theme_blend(background,foreground,128);
	if((cell->attributes&GUI_TERMINAL_INVERSE)||cursor)
		swap=foreground,foreground=background,background=swap;
	if(gui_canvas_fill_rect(canvas,rect,background)<0)return -1;
	if(cell->code!=' '&&!(cell->attributes&GUI_TERMINAL_HIDDEN)){
		if(cell->attributes&GUI_TERMINAL_ITALIC){
			if(gui_terminal_draw_italic(canvas,rect,font,cell->code,foreground)<0)return -1;
		}else{
			char text[4];
			size_t length=gui_terminal_encode(cell->code,text);
			if(gui_font_draw(
				canvas,(gui_point){rect->x,rect->y},font,text,length,
				foreground,GUI_COLOR_TRANSPARENT
			)<0)return -1;
		}
	}
	if(!(cell->attributes&GUI_TERMINAL_HIDDEN)){
		if((cell->attributes&GUI_TERMINAL_UNDERLINE)&&
			gui_terminal_draw_rule(canvas,rect,font->glyph_height-1U,foreground)<0)return -1;
		if((cell->attributes&GUI_TERMINAL_STRIKETHROUGH)&&
			gui_terminal_draw_rule(canvas,rect,font->glyph_height/2U,foreground)<0)return -1;
	}
	return 0;
}

int gui_terminal_draw(
	gui_canvas*canvas,const gui_terminal*terminal,
	const gui_rect*frame,const gui_font*font
){
	gui_rect saved,clip;
	uint32_t line_height;
	int result=0;
	if(!gui_canvas_valid(canvas)||!gui_terminal_valid(terminal)||!frame){errno=EINVAL;return -1;}
	font=font?:gui_font_builtin();
	line_height=(uint32_t)font->glyph_height+font->line_gap;
	if(!font->glyph||!font->glyph_width||font->glyph_width>8||
		!font->glyph_height||font->glyph_height>8||font->advance<font->glyph_width||
		!line_height){errno=EINVAL;return -1;}
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,frame,&clip))return 0;
	if(gui_canvas_set_clip(canvas,&clip)<0)return -1;
	if(gui_canvas_fill_rect(canvas,frame,terminal->default_background)<0){result=-1;goto out;}
	for(size_t row=0;row<terminal->rows;row++){
		uint64_t y=(uint64_t)row*line_height;
		if(y>=frame->height)break;
		for(size_t column=0;column<terminal->columns;column++){
			uint64_t x=(uint64_t)column*font->advance;
			const gui_terminal_cell*cell;
			gui_rect rect;
			if(x>=frame->width)break;
			if((int64_t)frame->x+(int64_t)x>INT32_MAX||
				(int64_t)frame->y+(int64_t)y>INT32_MAX)continue;
			cell=gui_terminal_cell_at(terminal,column,row);
			rect=(gui_rect){
				frame->x+(int32_t)x,
				frame->y+(int32_t)y,
				font->advance,
				line_height,
			};
			if(gui_terminal_draw_cell(
				canvas,cell,&rect,font,
				terminal->cursor_visible&&column==terminal->cursor_column&&row==terminal->cursor_row
			)<0){
				result=-1;
				goto out;
			}
		}
	}
out:
	if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
	return result;
}
