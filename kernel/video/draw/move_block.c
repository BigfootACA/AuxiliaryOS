//
// Created by bigfoot on 2023/11/1.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<stdbool.h>
#include<limits.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>

int screen_move_block(screen*scr,area*src,area*dest){
	uint64_t sw,sh,dw,dh;
	size_t copy_width,copy_height,bp,line,y;
	if(unlikely(!screen_check(scr)||!src||!dest))RET(EINVAL);
	bp=color_format_bits(scr->format)/8;
	if(unlikely(!bp))RET(EINVAL);
	area_fix(src);
	area_fix(dest);
	if(unlikely(src->s.x>=scr->width||src->s.y>=scr->height||
	   dest->s.x>=scr->width||dest->s.y>=scr->height))RET(ERANGE);
	sw=area_get_width(src),sh=area_get_height(src);
	dw=area_get_width(dest),dh=area_get_height(dest);
	if(unlikely(!sw||!sh||!dw||!dh))RET(EINVAL);
	if(unlikely(sw>dw||sh>dh))RET(ENOSPC);
	copy_width=MIN(sw,scr->width-src->s.x);
	copy_width=MIN(copy_width,scr->width-dest->s.x);
	copy_height=MIN(sh,scr->height-src->s.y);
	copy_height=MIN(copy_height,scr->height-dest->s.y);
	if(unlikely(!copy_width||!copy_height||copy_width>SIZE_MAX/bp))RET(EOVERFLOW);
	line=copy_width*bp;
	if(dest->s.y>src->s.y){
		for(y=copy_height;y>0;y--){
			size_t row=y-1;
			size_t soff=((row+src->s.y)*scr->stride)+(src->s.x*bp);
			size_t doff=((row+dest->s.y)*scr->stride)+(dest->s.x*bp);
			memmove((uint8_t*)scr->buffer+doff,(uint8_t*)scr->buffer+soff,line);
		}
	}else for(y=0;y<copy_height;y++){
		size_t soff=((y+src->s.y)*scr->stride)+(src->s.x*bp);
		size_t doff=((y+dest->s.y)*scr->stride)+(dest->s.x*bp);
		memmove((uint8_t*)scr->buffer+doff,(uint8_t*)scr->buffer+soff,line);
	}
	RET(0);
}
