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
#include<kernel/video/screen.h>

int screen_fill_block(screen*scr,area*a,color c){
	int r;
	size_t ps,dx,dy,ex,ey;
	char buff[128];
	if(unlikely(!screen_check(scr)||!a))RET(EINVAL);
	if(unlikely(!color_image_size(scr->format,1,1,&ps)))RET(EINVAL);
	if(unlikely(ps>sizeof(buff)))RET(ENOMEM);
	if(unlikely((r=color_gen_pixel(scr->format,c,buff))!=0))return r;
	area_fix(a);
	if(unlikely(a->s.x>=scr->width||a->s.y>=scr->height))RET(ERANGE);
	ex=MIN(a->d.x,scr->width),ey=MIN(a->d.y,scr->height);
	if(unlikely(a->s.x>=ex||a->s.y>=ey))RET(EINVAL);
	for(dy=a->s.y;dy<ey;dy++){
		for(dx=a->s.x;dx<ex;dx++){
			size_t pos=(dy*scr->stride)+(dx*ps);
			memcpy((uint8_t*)scr->buffer+pos,buff,ps);
		}
	}
	RET(0);
}

int screen_fill_screen(screen*scr,color c){
	if(unlikely(!screen_check(scr)))RET(EINVAL);
	area a={.s={0,0},.d={scr->width,scr->height}};
	return screen_fill_block(scr,&a,c);
}

int screen_clear(screen*scr){
	return screen_fill_screen(scr,color_black);
}
