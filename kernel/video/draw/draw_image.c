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
#include<kernel/video/pixel-ops.h>

int screen_draw_image_locked(
	screen*scr,const point*p,
	color_format fmt,const void*img,
	uint64_t w,uint64_t h,
	color_convertor_arg*arg
){
	int r;
	size_t dy,sps,dps,rw,rows,src_stride;
	area dirty;
	color_convertor*conv=NULL;
	if(unlikely(!screen_check_locked(scr)||!img||!p||!w||!h))RET(EINVAL);
	if(unlikely(p->x>=scr->width||p->y>=scr->height))RET(ERANGE);
	if(unlikely((sps=color_format_bits(fmt))<=0))RET(EINVAL);
	if(unlikely((dps=color_format_bits(scr->format))<=0||(dps%8)))RET(EINVAL);
	if(unlikely(w>SIZE_MAX/sps))RET(EOVERFLOW);
	src_stride=((size_t)w*sps)/8+!!(((size_t)w*sps)%8);
	if(unlikely(!src_stride))RET(EOVERFLOW);
	if(fmt!=scr->format&&unlikely(!(conv=color_convertor_get(fmt,scr->format))))XERET(ENOTSUP);
	rw=MIN(w,scr->width-p->x);
	rows=MIN(h,scr->height-p->y);
	if(unlikely(rows>1&&(rows-1)>SIZE_MAX/src_stride))RET(EOVERFLOW);
	CHKRET(screen_prepare_cpu_locked(scr));
	for(dy=0;dy<rows;dy++){
		size_t spos=dy*src_stride;
		size_t dpos=((dy+p->y)*scr->stride)+((p->x*dps)/8);
		const void*sb=(const uint8_t*)img+spos;
		void*db=(uint8_t*)scr->buffer+dpos;
		r=fmt==scr->format?(pixel_copy(db,sb,rw*dps/8),0):
			color_convertor_call(conv,rw,1,fmt,sb,scr->format,db,arg);
		if(unlikely(r!=0))return r;
	}
	dirty=(area){*p,{p->x+rw,p->y+rows}};
	return screen_mark_dirty_locked(scr,&dirty);
}

int screen_draw_image(
	screen*scr,point*p,
	color_format fmt,void*img,
	uint64_t w,uint64_t h,
	color_convertor_arg*arg
){
	int r;
	uintn_t flags;
	if(unlikely(!scr||!p||!img))RET(EINVAL);
	flags=spinlock_lock_irqsave(&scr->lock);
	if(unlikely(scr->changing||scr->flushing))r=EBUSY;
	else r=screen_draw_image_locked(scr,p,fmt,img,w,h,arg);
	spinlock_unlock_irqrestore(&scr->lock,flags);
	return r;
}
