//
// Created by bigfoot on 2023/11/1.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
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
	size_t dy,sps,dps,rw,rows,src_stride;
	color_convertor*conv;
	if(unlikely(!screen_check(scr)||!img||!p||w<=0||h<=0))RET(EINVAL);
	if(unlikely(p->x>=scr->width||p->y>=scr->height))RET(ERANGE);
	if(unlikely((sps=color_format_bits(fmt))<=0))RET(EINVAL);
	if(unlikely((dps=color_format_bits(scr->format))<=0||(dps%8)))RET(EINVAL);
	if(unlikely(w>SIZE_MAX/sps))RET(EOVERFLOW);
	src_stride=((size_t)w*sps)/8+!!(((size_t)w*sps)%8);
	if(unlikely(!src_stride))RET(EOVERFLOW);
	if(unlikely(!(conv=color_convertor_get(fmt,scr->format))))XERET(ENOTSUP);
	rw=MIN(w,scr->width-p->x);
	rows=MIN(h,scr->height-p->y);
	if(unlikely(rows>1&&(rows-1)>SIZE_MAX/src_stride))RET(EOVERFLOW);
	for(dy=0;dy<rows;dy++){
		size_t spos=dy*src_stride;
		size_t dpos=((dy+p->y)*scr->stride)+((p->x*dps)/8);
		void*sb=(uint8_t*)img+spos,*db=(uint8_t*)scr->buffer+dpos;
		r=color_convertor_call(conv,rw,1,fmt,sb,scr->format,db,arg);
		if(unlikely(r!=0))return r;
	}
	RET(0);
}
