//
// Created by bigfoot on 2023/11/1.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/font.h>
#include<kernel/video/screen.h>

int screen_draw_char(screen*scr,point*p,font*f,uint64_t code){
	int r;
	void*bitmap=NULL;
	uint16_t w=0,h=0;
	if(unlikely(!screen_check(scr)||!p||!f))RET(EINVAL);
	r=font_get_bitmap(f,code,&w,&h,scr->format,&bitmap);
	if(unlikely(r!=0))return r;
	return screen_draw_image(scr,p,scr->format,bitmap,w,h,NULL);
}
