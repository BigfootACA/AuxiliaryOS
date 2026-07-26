//
// Created by bigfoot on 2023/11/1.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<stdlib.h>
#include<stdbool.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>

int screen_move_block(screen*scr,area*src,area*dest){
	uint64_t sw,sh,bp,y;
	size_t line,len,soff,doff;
	if(unlikely(!screen_check(scr)))RET(EINVAL);
	bp=color_format_bits(scr->format);
	if(unlikely(bp<=0))RET(EINVAL);
	area_fix(src);
	area_fix(dest);
	if(unlikely((sw=area_get_width(src))<=0))RET(EINVAL);
	if(unlikely((sh=area_get_height(dest))<=0))RET(EINVAL);
	if(unlikely(sw>area_get_width(dest)))RET(ENOSPC);
	if(unlikely(sh>area_get_height(dest)))RET(ENOSPC);
	sw=MIN(sw,scr->width-src->s.x);
	sw=MIN(sw,scr->width-dest->s.x);
	sh=MIN(sh,scr->height-src->s.y);
	sh=MIN(sh,scr->height-dest->s.y);
	line=sw*bp/8;
	if(area_is_cover_area(src,dest))while(true){
		if((len=line*sh)>scr->buff_size||!scr->draw_buff){
			if(scr->draw_buff)free(scr->draw_buff);
			if(!(scr->draw_buff=malloc(len)))break;
			scr->buff_size=len;
		}
		for(y=0;y<sh;y++){
			soff=((y+src->s.y)*scr->stride)+(src->s.x*bp/8),doff=y*line;
			memcpy(scr->draw_buff+doff,scr->buffer+soff,line);
		}
		for(y=0;y<sh;y++){
			soff=y*line,doff=((y+dest->s.y)*scr->stride)+(dest->s.x*bp/8);
			memcpy(scr->buffer+doff,scr->draw_buff+soff,line);
		}
		RET(0);
	}
	for(y=0;y<sh;y++){
		soff=((y+src->s.y)*scr->stride)+(src->s.x*bp/8);
		doff=((y+dest->s.y)*scr->stride)+(dest->s.x*bp/8);
		memcpy(scr->buffer+doff,scr->buffer+soff,line);
	}
	RET(0);
}
