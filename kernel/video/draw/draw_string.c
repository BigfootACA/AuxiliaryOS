//
// Created by bigfoot on 2023/11/1.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/font.h>
#include<kernel/video/screen.h>

int screen_draw_ascii_nstring(screen*scr,point*p,font*f,const char*str,size_t len){
	point n;
	uint16_t w=0,h=0;
	if(unlikely(!screen_check(scr)||!p||!f||!str))RET(EINVAL);
	point_copy(&n,p);
	for(size_t i=0;i<len;i++,w=0,h=0){
		if(font_direct_get_size(f,str[i],&w,&h)!=0)continue;
		if(screen_draw_char(scr,&n,f,str[i])!=0)continue;
		n.x+=w;
		if(n.x>=scr->width)n.x=p->x,n.y+=h;
		if(n.y>=scr->height)break;
	}
	RET(0);
}

int screen_draw_ascii_string(screen*scr,point*p,font*f,const char*str){
	if(unlikely(!str))RET(EINVAL);
	return screen_draw_ascii_nstring(
		scr,p,f,str,strlen(str)
	);
}
