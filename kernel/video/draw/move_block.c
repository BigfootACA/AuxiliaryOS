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
#include<kernel/video/pixel-ops.h>
#include<kernel/video/screen.h>

#define MOVE_BLOCK_LOCK_ROWS 16U

int screen_move_block(screen*scr,area*input_src,area*input_dest){
	int r=0;
	uint64_t sw;
	uint64_t sh;
	uint64_t dw;
	uint64_t dh;
	size_t copy_width;
	size_t copy_height;
	size_t bp;
	size_t line;
	size_t y;
	area src;
	area dest;
	area dirty;
	uintn_t flags;
	uint64_t generation;
	if(unlikely(!scr||!input_src||!input_dest))RET(EINVAL);
	flags=spinlock_lock_irqsave(&scr->lock);
	if(unlikely(scr->changing||scr->flushing)){
		r=EBUSY;
		goto done;
	}
	if(unlikely(!screen_check_locked(scr))){
		r=EINVAL;
		goto done;
	}
	if((r=screen_prepare_cpu_locked(scr)))goto done;
	bp=color_format_bits(scr->format)/8;
	if(unlikely(!bp)){
		r=EINVAL;
		goto done;
	}
	src=*input_src;
	dest=*input_dest;
	area_fix(&src);
	area_fix(&dest);
	if(unlikely(src.s.x>=scr->width||src.s.y>=scr->height||dest.s.x>=scr->width||dest.s.y>=scr->height)){
		r=ERANGE;
		goto done;
	}
	sw=area_get_width(&src);
	sh=area_get_height(&src);
	dw=area_get_width(&dest);
	dh=area_get_height(&dest);
	if(unlikely(!sw||!sh||!dw||!dh)){
		r=EINVAL;
		goto done;
	}
	if(unlikely(sw>dw||sh>dh)){
		r=ENOSPC;
		goto done;
	}
	copy_width=MIN(sw,scr->width-src.s.x);
	copy_width=MIN(copy_width,scr->width-dest.s.x);
	copy_height=MIN(sh,scr->height-src.s.y);
	copy_height=MIN(copy_height,scr->height-dest.s.y);
	if(unlikely(!copy_width||!copy_height||copy_width>SIZE_MAX/bp)){
		r=EOVERFLOW;
		goto done;
	}
	line=copy_width*bp;
	generation=scr->generation;
	for(y=0;y<copy_height;y++){
		size_t row=dest.s.y>src.s.y?copy_height-1-y:y;
		size_t soff=((row+src.s.y)*scr->stride)+(src.s.x*bp);
		size_t doff=((row+dest.s.y)*scr->stride)+(dest.s.x*bp);
		/* Uncached framebuffers copy slowly; never mask interrupts for a whole screen. */
		if(y&&!(y%MOVE_BLOCK_LOCK_ROWS)){
			spinlock_unlock_irqrestore(&scr->lock,flags);
			flags=spinlock_lock_irqsave(&scr->lock);
			if(unlikely(scr->changing||scr->flushing||scr->generation!=generation)){
				r=EBUSY;
				goto done;
			}
		}
		pixel_move((uint8_t*)scr->buffer+doff,(uint8_t*)scr->buffer+soff,line);
	}
	dirty=(area){dest.s,{dest.s.x+copy_width,dest.s.y+copy_height}};
	r=screen_mark_dirty_locked(scr,&dirty);
done:
	spinlock_unlock_irqrestore(&scr->lock,flags);
	return r;
}
