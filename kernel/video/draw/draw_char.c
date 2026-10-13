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
	uint64_t generation;
	color_format format;
	uintn_t flags;
	if(unlikely(!scr||!p||!f))RET(EINVAL);
	flags=spinlock_lock_irqsave(&scr->lock);
	if(unlikely(scr->changing||scr->flushing)){
		r=EBUSY;
		goto done;
	}
	if(unlikely(!screen_check_locked(scr))){
		r=EINVAL;
		goto done;
	}
	format=scr->format;
	generation=scr->generation;
	spinlock_unlock_irqrestore(&scr->lock,flags);
	r=font_get_bitmap(f,code,&w,&h,format,&bitmap);
	if(unlikely(r!=0))return r;
	flags=spinlock_lock_irqsave(&scr->lock);
	if(unlikely(scr->changing||scr->flushing||scr->generation!=generation||scr->format!=format)){
		r=EBUSY;
		goto done;
	}
	r=screen_draw_image_locked(scr,p,format,bitmap,w,h,NULL);
done:
	spinlock_unlock_irqrestore(&scr->lock,flags);
	return r;
}
