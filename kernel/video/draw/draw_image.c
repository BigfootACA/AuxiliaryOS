//
// Created by bigfoot on 2023/11/1.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<value.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>

int screen_draw_image(
	screen*scr,point*p,
	color_format fmt,void*img,
	uint64_t w,uint64_t h,
	color_convertor_arg*arg
){
	int r;
	size_t dy,sps,dps,rw;
	color_convertor*conv;
	if(unlikely(!screen_check(scr)||!img||!p||w<=0||h<=0))RET(EINVAL);
	if(unlikely((sps=IMAGE_SIZE_BITS(fmt,1,1))<=0))RET(EINVAL);
	if(unlikely((dps=IMAGE_SIZE_BITS(scr->format,1,1))<=0))RET(EINVAL);
	if(unlikely(!(conv=color_convertor_get(fmt,scr->format))))XERET(ENOTSUP);
	rw=MIN(w,scr->width-p->x);
	for(dy=0;dy<MIN(h,scr->height-p->y);dy++){
		size_t spos=(dy*w*sps)/8;
		size_t dpos=((dy+p->y)*scr->stride)+((p->x*dps)/8);
		void*sb=img+spos,*db=scr->buffer+dpos;
		r=color_convertor_call(conv,rw,1,fmt,sb,scr->format,db,arg);
		if(unlikely(r!=0))return r;
	}
	RET(0);
}
