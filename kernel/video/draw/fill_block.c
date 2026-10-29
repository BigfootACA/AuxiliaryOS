//
// Created by bigfoot on 2023/11/1.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<stdbool.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/pixel-ops.h>
#include<kernel/video/screen.h>

static int screen_fill_block_locked(screen*scr,const area*input,color c){
	int r;
	size_t ps,dx,dy,ex,ey;
	area block;
	char buff[128];
	if(unlikely(!screen_check_locked(scr)||!input))RET(EINVAL);
	if(unlikely(!color_image_size(scr->format,1,1,&ps)))RET(EINVAL);
	if(unlikely(ps>sizeof(buff)))RET(ENOMEM);
	if(unlikely((r=color_gen_pixel(scr->format,c,buff))!=0))return r;
	block=*input;
	area_fix(&block);
	if(unlikely(block.s.x>=scr->width||block.s.y>=scr->height))RET(ERANGE);
	ex=MIN(block.d.x,scr->width),ey=MIN(block.d.y,scr->height);
	if(unlikely(block.s.x>=ex||block.s.y>=ey))RET(EINVAL);
	CHKRET(screen_prepare_cpu_locked(scr));
	for(dy=block.s.y;dy<ey;dy++){
		void*row=(uint8_t*)scr->buffer+dy*scr->stride+block.s.x*ps;
		if(ps==4){uint32_t pixel;memcpy(&pixel,buff,4);pixel_fill32(row,pixel,ex-block.s.x);}
		else if(ps==2){uint16_t pixel;memcpy(&pixel,buff,2);pixel_fill16(row,pixel,ex-block.s.x);}
		else for(dx=block.s.x;dx<ex;dx++)pixel_copy(
			(uint8_t*)scr->buffer+dy*scr->stride+dx*ps,buff,ps
		);
	}
	block.d.x=ex,block.d.y=ey;
	return screen_mark_dirty_locked(scr,&block);
}

int screen_fill_block(screen*scr,area*a,color c){
	int r;
	uintn_t flags;
	if(unlikely(!scr||!a))RET(EINVAL);
	flags=spinlock_lock_irqsave(&scr->lock);
	if(unlikely(scr->changing||scr->flushing))r=EBUSY;
	else r=screen_fill_block_locked(scr,a,c);
	spinlock_unlock_irqrestore(&scr->lock,flags);
	return r;
}

int screen_fill_screen(screen*scr,color c){
	int r;
	area full;
	uintn_t flags;
	if(unlikely(!scr))RET(EINVAL);
	flags=spinlock_lock_irqsave(&scr->lock);
	if(unlikely(scr->changing||scr->flushing))r=EBUSY;
	else if(unlikely(!screen_check_locked(scr)))r=EINVAL;
	else{
		full=(area){{0,0},{scr->width,scr->height}};
		r=screen_fill_block_locked(scr,&full,c);
	}
	spinlock_unlock_irqrestore(&scr->lock,flags);
	return r;
}

int screen_clear(screen*scr){
	return screen_fill_screen(scr,color_black);
}
