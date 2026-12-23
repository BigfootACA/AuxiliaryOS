/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The last screenful of a panic report.
 *
 * The console worker never runs again after a panic, so the lines are painted
 * by the panicking CPU. Its peers are stopped and may hold any lock: nothing
 * here waits, allocates or calls a display driver.
 */

#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/video/color.h>
#include<kernel/video/font.h>
#include<kernel/video/screen.h>
#include"screen-private.h"

typedef struct screen_panic_view{
	uint8_t*buffer;
	size_t stride,width,height,bytes;
	font*f;
	size_t scale,char_width,char_height;
	size_t cols,rows;
	/* Rows of the whole report; first is the one at the top of the screen. */
	size_t row,col,first;
	screen_panic_pixel white,black;
	bool draw;
}screen_panic_view;

void screen_panic_colors_init(screen_panic_colors*colors,color_format format){
	memzero(colors,sizeof(*colors));
	if(color_format_bits(format)>sizeof(colors->white)*8U)return;
	if(color_gen_pixel(format,color_white,&colors->white)!=0)return;
	if(color_gen_pixel(format,color_black,&colors->black)!=0)return;
	colors->format=format;
}

/* The scanout may be device memory: only naturally aligned stores. */
static void screen_panic_fill(
	const screen_panic_view*view,size_t x,size_t y,size_t count,const screen_panic_pixel*pixel
){
	uint8_t*to=view->buffer+y*view->stride+x*view->bytes;
	switch(view->bytes){
		case 4:
			for(size_t i=0;i<count;i++)((volatile uint32_t*)to)[i]=pixel->word;
		break;
		case 2:
			for(size_t i=0;i<count;i++)((volatile uint16_t*)to)[i]=pixel->half;
		break;
		default:
			for(size_t i=0;i<count*view->bytes;i++)
				((volatile uint8_t*)to)[i]=pixel->bytes[i%view->bytes];
		break;
	}
}

static void screen_panic_glyph(const screen_panic_view*view,size_t row,uint8_t code){
	void*bitmap=NULL;
	size_t width=view->char_width/view->scale,pitch=(width+7U)/8U;
	if(font_direct_get_bitmap(view->f,code,&bitmap)!=0||!bitmap)return;
	for(size_t y=0;y<view->char_height;y++){
		const uint8_t*line=(const uint8_t*)bitmap+y/view->scale*pitch;
		for(size_t x=0;x<width;x++)if(line[x/8U]&(0x80U>>(x%8U)))screen_panic_fill(
			view,view->col*view->char_width+x*view->scale,
			row*view->char_height+y,view->scale,&view->white
		);
	}
}

static void screen_panic_putc(screen_panic_view*view,uint8_t c){
	if(c=='\r')return;
	if(c=='\n'){
		view->row++,view->col=0;
		return;
	}
	/* One cell for each UTF-8 character. */
	if((c&0xC0U)==0x80U)return;
	if(view->col>=view->cols)view->row++,view->col=0;
	if(c<' '||c>'~')c=c=='\t'?' ':'?';
	if(view->draw&&c!=' '&&view->row>=view->first&&view->row-view->first<view->rows)
		screen_panic_glyph(view,view->row-view->first,c);
	view->col++;
}

static void screen_panic_line(const char*line,size_t len,void*arg){
	for(size_t i=0;i<len;i++)screen_panic_putc(arg,(uint8_t)line[i]);
}

static void screen_panic_report(screen_panic_view*view,log_backend**slot,const char*reason){
	view->row=0,view->col=0;
	if(!log_panic_walk(slot,screen_panic_line,view))
		screen_panic_line(reason,strlen(reason),view);
}

int screen_panic_draw(
	screen*scr,font*f,uint16_t scale,const screen_panic_colors*colors,
	log_backend**slot,const char*reason
){
	screen_panic_view view={.f=f,.scale=scale?scale:1U};
	uint16_t width,height;
	size_t bits,required;
	int r;
	if(unlikely(!scr||!f||!f->font||!colors||!reason))return EINVAL;
	/* A stopped CPU was replacing the buffer. */
	if(unlikely(scr->changing||!scr->buffer))return EBUSY;
	if(unlikely(f->font->format!=FORMAT_1BIT))return ENOTSUP;
	if((r=screen_required_size(scr->width,scr->height,scr->stride,scr->format,&required))!=0)return r;
	if(unlikely(required>scr->buffer_size))return ENOSPC;
	if((r=font_direct_get_size(f,'#',&width,&height))!=0)return r;
	bits=color_format_bits(scr->format);
	if(unlikely(!bits||bits%8U||bits>sizeof(screen_panic_pixel)*8U))return ENOTSUP;
	view.buffer=scr->buffer,view.stride=scr->stride,view.bytes=bits/8U;
	if(!(view.bytes&1U)&&(((uintptr_t)view.buffer|view.stride)&(view.bytes-1U)))return EFAULT;
	view.width=scr->width,view.height=scr->height;
	view.char_width=width*view.scale,view.char_height=height*view.scale;
	if(unlikely(!view.char_width||!view.char_height))return EINVAL;
	view.cols=view.width/view.char_width,view.rows=view.height/view.char_height;
	if(unlikely(!view.cols||!view.rows))return ENOSPC;
	/* All ones is white in every format when the mode changed since the console started. */
	if(colors->format==scr->format)view.white=colors->white,view.black=colors->black;
	else view.white.word=UINT32_MAX;
	screen_panic_report(&view,slot,reason);
	view.row+=view.col?1U:0U;
	view.first=view.row>view.rows?view.row-view.rows:0;
	view.draw=true;
	for(size_t y=0;y<view.height;y++)screen_panic_fill(&view,0,y,view.width,&view.black);
	screen_panic_report(&view,slot,reason);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	return 0;
}
