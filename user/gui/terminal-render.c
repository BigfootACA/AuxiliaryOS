/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>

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
	gui_font_raster raster;
	/* A high-density glyph is too large for the stack. */
	uint8_t*storage=malloc(GUI_FONT_RASTER_CAPACITY);
	if(!storage)return -1;
	if(gui_font_rasterize(font,code,&raster,storage,GUI_FONT_RASTER_CAPACITY)<0){
		free(storage);
		return -1;
	}
	for(unsigned y=0;y<raster.height;y++){
		int64_t cell_y=(int64_t)raster.y+y;
		unsigned shift=cell_y>=0&&cell_y<font->glyph_height?
			(font->glyph_height-1U-(unsigned)cell_y)/4U:0;
		for(unsigned x=0;x<raster.width;x++){
			uint8_t coverage=raster.coverage[(size_t)y*raster.stride+x];
			int64_t cell_x=(int64_t)raster.x+x+shift;
			int64_t draw_x=(int64_t)rect->x+cell_x;
			int64_t draw_y=(int64_t)rect->y+cell_y;
			gui_color pixel=color;
			if(!coverage||cell_x<0||cell_y<0||cell_x>=rect->width||cell_y>=rect->height)continue;
			if(draw_x<INT32_MIN||draw_x>INT32_MAX||draw_y<INT32_MIN||draw_y>INT32_MAX)continue;
			pixel.alpha=(uint8_t)(((unsigned)color.alpha*coverage+127U)/255U);
			if(gui_canvas_put_pixel(canvas,(int32_t)draw_x,(int32_t)draw_y,pixel)<0){
				free(storage);
				return -1;
			}
		}
	}
	free(storage);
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

static int gui_terminal_draw_combining_line(
	gui_canvas*canvas,const gui_rect*rect,int32_t first_x,int32_t first_y,
	int32_t second_x,int32_t second_y,gui_color color
){
	int64_t x1=(int64_t)rect->x+first_x,y1=(int64_t)rect->y+first_y;
	int64_t x2=(int64_t)rect->x+second_x,y2=(int64_t)rect->y+second_y;
	if(x1<INT32_MIN||x1>INT32_MAX||y1<INT32_MIN||y1>INT32_MAX||
		x2<INT32_MIN||x2>INT32_MAX||y2<INT32_MIN||y2>INT32_MAX)return 0;
	return gui_canvas_draw_line(
		canvas,(gui_point){(int32_t)x1,(int32_t)y1},
		(gui_point){(int32_t)x2,(int32_t)y2},color
	);
}

static int gui_terminal_draw_combining(
	gui_canvas*canvas,const gui_rect*rect,const gui_font*font,
	uint32_t code,gui_color color
){
	int32_t center=(int32_t)(font->advance-1U)/2;
	int32_t below=font->glyph_height<rect->height?
		font->glyph_height:(int32_t)rect->height-1;
	int32_t lower=below+1<(int32_t)rect->height?below+1:below;
	switch(code){
	case 0x0300:
		return gui_terminal_draw_combining_line(canvas,rect,center-1,0,center,1,color);
	case 0x0301:
		return gui_terminal_draw_combining_line(canvas,rect,center+1,0,center,1,color);
	case 0x0302:
		if(gui_terminal_draw_combining_line(canvas,rect,center-1,1,center,0,color)<0)return -1;
		return gui_terminal_draw_combining_line(canvas,rect,center,0,center+1,1,color);
	case 0x0303:
		if(gui_terminal_draw_combining_line(canvas,rect,center-2,1,center-1,0,color)<0)return -1;
		return gui_terminal_draw_combining_line(canvas,rect,center-1,0,center+1,1,color);
	case 0x0304:
		return gui_terminal_draw_combining_line(canvas,rect,center-1,0,center+1,0,color);
	case 0x0306:
		if(gui_terminal_draw_combining_line(canvas,rect,center-1,0,center,1,color)<0)return -1;
		return gui_terminal_draw_combining_line(canvas,rect,center,1,center+1,0,color);
	case 0x0307:
		return gui_terminal_draw_combining_line(canvas,rect,center,0,center,0,color);
	case 0x0308:
		if(gui_terminal_draw_combining_line(canvas,rect,center-1,0,center-1,0,color)<0)return -1;
		return gui_terminal_draw_combining_line(canvas,rect,center+1,0,center+1,0,color);
	case 0x030a:
		if(gui_terminal_draw_combining_line(canvas,rect,center-1,0,center,1,color)<0)return -1;
		return gui_terminal_draw_combining_line(canvas,rect,center,1,center+1,0,color);
	case 0x030b:
		if(gui_terminal_draw_combining_line(canvas,rect,center,0,center-1,1,color)<0)return -1;
		return gui_terminal_draw_combining_line(canvas,rect,center+2,0,center+1,1,color);
	case 0x030c:
		if(gui_terminal_draw_combining_line(canvas,rect,center-1,0,center,1,color)<0)return -1;
		return gui_terminal_draw_combining_line(canvas,rect,center,1,center+1,0,color);
	case 0x0323:
		return gui_terminal_draw_combining_line(canvas,rect,center,below,center,below,color);
	case 0x0327:
		return gui_terminal_draw_combining_line(canvas,rect,center,below,center-1,lower,color);
	case 0x0328:
		return gui_terminal_draw_combining_line(canvas,rect,center,below,center+1,lower,color);
	case 0x0332:
		return gui_terminal_draw_combining_line(canvas,rect,center-1,below,center+1,below,color);
	case 0x0338:
		return gui_terminal_draw_combining_line(
			canvas,rect,0,(int32_t)font->glyph_height-1,
			(int32_t)font->advance-1,0,color
		);
	default:return 0;
	}
}

enum gui_terminal_line_segment{
	GUI_TERMINAL_LINE_LEFT=1U<<0,
	GUI_TERMINAL_LINE_RIGHT=1U<<1,
	GUI_TERMINAL_LINE_UP=1U<<2,
	GUI_TERMINAL_LINE_DOWN=1U<<3,
};

static unsigned gui_terminal_line_segments(uint32_t code){
	switch(code){
	case 0x2500:return GUI_TERMINAL_LINE_LEFT|GUI_TERMINAL_LINE_RIGHT;
	case 0x2502:return GUI_TERMINAL_LINE_UP|GUI_TERMINAL_LINE_DOWN;
	case 0x250c:return GUI_TERMINAL_LINE_RIGHT|GUI_TERMINAL_LINE_DOWN;
	case 0x2510:return GUI_TERMINAL_LINE_LEFT|GUI_TERMINAL_LINE_DOWN;
	case 0x2514:return GUI_TERMINAL_LINE_RIGHT|GUI_TERMINAL_LINE_UP;
	case 0x2518:return GUI_TERMINAL_LINE_LEFT|GUI_TERMINAL_LINE_UP;
	case 0x251c:return GUI_TERMINAL_LINE_UP|GUI_TERMINAL_LINE_DOWN|GUI_TERMINAL_LINE_RIGHT;
	case 0x2524:return GUI_TERMINAL_LINE_UP|GUI_TERMINAL_LINE_DOWN|GUI_TERMINAL_LINE_LEFT;
	case 0x252c:return GUI_TERMINAL_LINE_LEFT|GUI_TERMINAL_LINE_RIGHT|GUI_TERMINAL_LINE_DOWN;
	case 0x2534:return GUI_TERMINAL_LINE_LEFT|GUI_TERMINAL_LINE_RIGHT|GUI_TERMINAL_LINE_UP;
	case 0x253c:return GUI_TERMINAL_LINE_LEFT|GUI_TERMINAL_LINE_RIGHT|
		GUI_TERMINAL_LINE_UP|GUI_TERMINAL_LINE_DOWN;
	default:return 0;
	}
}

static int gui_terminal_draw_special(
	gui_canvas*canvas,const gui_rect*rect,uint32_t code,gui_color color
){
	unsigned segments=gui_terminal_line_segments(code);
	int64_t left=rect->x,right=(int64_t)rect->x+rect->width-1;
	int64_t top=rect->y,bottom=(int64_t)rect->y+rect->height-1;
	int64_t center_x=left+rect->width/2,center_y=top+rect->height/2;
	gui_point center;
	if(code>=0x23ba&&code<=0x23bd){
		static const unsigned levels[]={1,3,7,9};
		center_y=top+(int64_t)(rect->height-1)*levels[code-0x23ba]/9;
		segments=GUI_TERMINAL_LINE_LEFT|GUI_TERMINAL_LINE_RIGHT;
	}
	if(!segments)return 0;
	if(left<INT32_MIN||right>INT32_MAX||top<INT32_MIN||bottom>INT32_MAX)return 1;
	center=(gui_point){(int32_t)center_x,(int32_t)center_y};
	if((segments&GUI_TERMINAL_LINE_LEFT)&&gui_canvas_draw_line(
		canvas,center,(gui_point){(int32_t)left,(int32_t)center_y},color
	)<0)return -1;
	if((segments&GUI_TERMINAL_LINE_RIGHT)&&gui_canvas_draw_line(
		canvas,center,(gui_point){(int32_t)right,(int32_t)center_y},color
	)<0)return -1;
	if((segments&GUI_TERMINAL_LINE_UP)&&gui_canvas_draw_line(
		canvas,center,(gui_point){(int32_t)center_x,(int32_t)top},color
	)<0)return -1;
	if((segments&GUI_TERMINAL_LINE_DOWN)&&gui_canvas_draw_line(
		canvas,center,(gui_point){(int32_t)center_x,(int32_t)bottom},color
	)<0)return -1;
	return 1;
}

static int gui_terminal_draw_cell(
	gui_canvas*canvas,const gui_terminal*terminal,const gui_terminal_cell*cell,
	const gui_rect*rect,const gui_font*font,bool cursor,bool reverse_video
){
	gui_color foreground=cell->foreground_indexed?
		terminal->palette[cell->foreground_index]:cell->foreground;
	gui_color background=cell->background_indexed?
		terminal->palette[cell->background_index]:cell->background,swap;
	gui_rect glyph=*rect;
	if(glyph.width>font->advance){
		glyph.x+=(int32_t)(glyph.width-font->advance)/2;
		glyph.width=font->advance;
	}
	if(cell->attributes&GUI_TERMINAL_BOLD)
		foreground=gui_theme_blend(GUI_COLOR_WHITE,foreground,64);
	if(cell->attributes&GUI_TERMINAL_DIM)
		foreground=gui_theme_blend(background,foreground,128);
	if(((cell->attributes&GUI_TERMINAL_INVERSE)!=0)^cursor^reverse_video)
		swap=foreground,foreground=background,background=swap;
	if(gui_canvas_fill_rect(canvas,rect,background)<0)return -1;
	if(!cell->continuation&&cell->code!=' '&&!(cell->attributes&GUI_TERMINAL_HIDDEN)){
		int special=gui_terminal_draw_special(canvas,rect,cell->code,foreground);
		if(special<0)return -1;
		if(!special){
			if(cell->attributes&GUI_TERMINAL_ITALIC){
				if(gui_terminal_draw_italic(canvas,&glyph,font,cell->code,foreground)<0)return -1;
			}else{
				char text[4];
				size_t length=gui_terminal_encode(cell->code,text);
				if(gui_font_draw(
					canvas,(gui_point){glyph.x,glyph.y},font,text,length,
					foreground,GUI_COLOR_TRANSPARENT
				)<0)return -1;
			}
		}
	}
	if(!cell->continuation&&!(cell->attributes&GUI_TERMINAL_HIDDEN))
		for(size_t index=0;index<cell->combining_count;index++)
			if(gui_terminal_draw_combining(
				canvas,&glyph,font,cell->combining[index],foreground
			)<0)return -1;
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
	gui_color frame_background;
	uint32_t line_height;
	int result=0;
	if(!gui_canvas_valid(canvas)||!gui_terminal_valid(terminal)||!frame){errno=EINVAL;return -1;}
	font=font?:gui_font_builtin();
	line_height=(uint32_t)font->glyph_height+font->line_gap;
	if((!font->glyph&&!font->rasterize)||!font->glyph_width||
		!font->glyph_height||!font->advance||
		!line_height){errno=EINVAL;return -1;}
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,frame,&clip))return 0;
	if(gui_canvas_set_clip(canvas,&clip)<0)return -1;
	frame_background=terminal->reverse_video?
		terminal->default_foreground:terminal->default_background;
	if(gui_canvas_fill_rect(canvas,frame,frame_background)<0){result=-1;goto out;}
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
			if(!cell->continuation&&column+1<terminal->columns&&
				gui_terminal_cell_at(terminal,column+1,row)->continuation&&
				font->advance<=UINT32_MAX-font->advance)rect.width=font->advance*2U;
			if(cell->continuation&&
				!(terminal->cursor_visible&&column==terminal->cursor_column&&row==terminal->cursor_row))continue;
			if(gui_terminal_draw_cell(
				canvas,terminal,cell,&rect,font,
				terminal->cursor_visible&&column==terminal->cursor_column&&row==terminal->cursor_row,
				terminal->reverse_video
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
