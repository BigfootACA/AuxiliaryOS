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
#include<value.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>

int screen_required_size(
	size_t width,size_t height,size_t stride,
	color_format format,size_t*required
){
	size_t bits,bytes,row_size;
	if(required)*required=0;
	if(unlikely(!width||!height||!stride))RET(EINVAL);
	bits=color_format_bits(format);
	if(unlikely(!bits||(bits%8)))RET(EINVAL);
	bytes=bits/8;
	if(unlikely(width>SIZE_MAX/bytes))RET(EOVERFLOW);
	row_size=width*bytes;
	if(unlikely(stride<row_size))RET(EINVAL);
	if(unlikely(height>SIZE_MAX/stride))RET(EOVERFLOW);
	if(required)*required=height*stride;
	RET(0);
}

int screen_prepare_cpu_locked(screen*scr){
	return scr->prepare_cpu?scr->prepare_cpu(scr):0;
}

bool screen_check_locked(const screen*scr){
	size_t required;
	if(unlikely(!scr||!scr->buffer||!scr->buffer_size))return false;
	if(screen_required_size(
		scr->width,scr->height,scr->stride,scr->format,&required
	)!=0)return false;
	return required<=scr->buffer_size;
}

bool screen_check(screen*scr){
	bool valid;
	uintn_t flags;
	if(unlikely(!scr))return false;
	flags=spinlock_lock_irqsave(&scr->lock);
	valid=screen_check_locked(scr);
	spinlock_unlock_irqrestore(&scr->lock,flags);
	return valid;
}

int screen_mark_dirty_locked(screen*scr,const area*dirty){
	area clipped;
	if(unlikely(!screen_check_locked(scr)||!dirty))RET(EINVAL);
	clipped=*dirty;
	area_fix(&clipped);
	if(unlikely(clipped.s.x>=scr->width||clipped.s.y>=scr->height))RET(ERANGE);
	clipped.d.x=MIN(clipped.d.x,scr->width);
	clipped.d.y=MIN(clipped.d.y,scr->height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(EINVAL);
	if(!scr->dirty_valid)scr->dirty=clipped,scr->dirty_valid=true;
	else{
		scr->dirty.s.x=MIN(scr->dirty.s.x,clipped.s.x);
		scr->dirty.s.y=MIN(scr->dirty.s.y,clipped.s.y);
		scr->dirty.d.x=MAX(scr->dirty.d.x,clipped.d.x);
		scr->dirty.d.y=MAX(scr->dirty.d.y,clipped.d.y);
	}
	RET(0);
}

int screen_mark_dirty(screen*scr,const area*dirty){
	int r;
	uintn_t flags;
	if(unlikely(!scr||!dirty))RET(EINVAL);
	flags=spinlock_lock_irqsave(&scr->lock);
	if(unlikely(scr->changing||scr->flushing))r=EBUSY;
	else r=screen_mark_dirty_locked(scr,dirty);
	spinlock_unlock_irqrestore(&scr->lock,flags);
	return r;
}

bool screen_get_dirty(screen*scr,area*dirty){
	bool valid;
	uintn_t flags;
	if(unlikely(!scr))return false;
	flags=spinlock_lock_irqsave(&scr->lock);
	valid=scr->dirty_valid;
	if(valid&&dirty)*dirty=scr->dirty;
	spinlock_unlock_irqrestore(&scr->lock,flags);
	return valid;
}

int screen_get_info(screen*scr,screen_info*info){
	int r=0;
	uintn_t flags;
	if(unlikely(!scr||!info))RET(EINVAL);
	flags=spinlock_lock_irqsave(&scr->lock);
	if(unlikely(!screen_check_locked(scr)))r=EINVAL;
	else if(unlikely(scr->changing))r=EBUSY;
	else *info=(screen_info){
		.buffer_size=scr->buffer_size,
		.width=scr->width,
		.height=scr->height,
		.stride=scr->stride,
		.format=scr->format,
		.generation=scr->generation,
		.frame=scr->frame,
	};
	spinlock_unlock_irqrestore(&scr->lock,flags);
	return r;
}

int screen_init(
	screen*scr,void*buffer,size_t buffer_size,
	size_t width,size_t height,size_t stride,color_format format
){
	size_t required;
	area full;
	if(unlikely(!scr||!buffer||!buffer_size))RET(EINVAL);
	CHKRET(screen_required_size(width,height,stride,format,&required));
	if(unlikely(required>buffer_size))RET(ENOSPC);
	memzero(scr,sizeof(*scr));
	spinlock_init(&scr->lock);
	scr->buffer=buffer,scr->buffer_size=buffer_size;
	scr->width=width,scr->height=height,scr->stride=stride,scr->format=format;
	scr->generation=1;
	full=(area){{0,0},{width,height}};
	return screen_mark_dirty_locked(scr,&full);
}

/*
 * A refused flush waits on what ends these, so no end may go unannounced:
 * every writer of the two flags comes through here.
 */
void screen_set_changing_locked(screen*scr,bool changing){
	scr->changing=changing;
	if(!changing&&scr->idle)scr->idle(scr);
}

void screen_set_flushing_locked(screen*scr,bool flushing){
	scr->flushing=flushing;
	if(!flushing&&scr->idle)scr->idle(scr);
}

static void screen_flush_completed(screen*scr,int result){
	screen_flush_complete_fn complete;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&scr->lock);
	complete=scr->flush_complete;
	spinlock_unlock_irqrestore(&scr->lock,flags);
	if(complete)complete(scr,result);
}

static int screen_do_flush(screen*scr,bool nonblocking){
	int r=0;
	area dirty;
	bool began=false;
	uintn_t flags;
	screen_flush_fn flush;
	if(unlikely(!scr))RET(EINVAL);
	flags=spinlock_lock_irqsave(&scr->lock);
	if(unlikely(!screen_check_locked(scr)))r=EINVAL;
	else if(unlikely(scr->changing||scr->flushing))r=EBUSY;
	else if(!scr->dirty_valid)r=0;
	else{
		dirty=scr->dirty;
		scr->dirty_valid=false;
		screen_set_flushing_locked(scr,true);
		scr->flush_nonblocking=nonblocking;
		flush=scr->flush;
		began=true;
		spinlock_unlock_irqrestore(&scr->lock,flags);
		r=flush?flush(scr,&dirty):0;
		flags=spinlock_lock_irqsave(&scr->lock);
		screen_set_flushing_locked(scr,false);
		scr->flush_nonblocking=false;
		if(unlikely(r!=0))screen_mark_dirty_locked(scr,&dirty);
		else scr->frame++;
	}
	spinlock_unlock_irqrestore(&scr->lock,flags);
	if(began)screen_flush_completed(scr,r);
	return r;
}

int screen_flush(screen*scr){return screen_do_flush(scr,false);}
int screen_try_flush(screen*scr){return screen_do_flush(scr,true);}

int screen_refresh(screen*scr,const area*dirty){
	int r;
	if(unlikely(!scr))RET(EINVAL);
	if(dirty&&(r=screen_mark_dirty(scr,dirty))!=0)return r;
	return screen_flush(scr);
}

int screen_refresh_replace(screen*scr,const area*dirty){
	int r=0;
	area clipped,pending;
	bool had_pending=false;
	uintn_t flags;
	screen_flush_fn flush=NULL;
	if(unlikely(!scr||!dirty))RET(EINVAL);
	flags=spinlock_lock_irqsave(&scr->lock);
	if(unlikely(!screen_check_locked(scr)))r=EINVAL;
	else if(unlikely(scr->changing||scr->flushing))r=EBUSY;
	else{
		clipped=*dirty;
		area_fix(&clipped);
		if(clipped.s.x>=scr->width||clipped.s.y>=scr->height)r=ERANGE;
		else{
			clipped.d.x=MIN(clipped.d.x,scr->width);
			clipped.d.y=MIN(clipped.d.y,scr->height);
			if(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y)r=EINVAL;
			else{
				if(scr->dirty_valid){
					pending=scr->dirty;
					had_pending=true;
				}
				scr->dirty_valid=false;
				screen_set_flushing_locked(scr,true);
				flush=scr->flush;
			}
		}
	}
	spinlock_unlock_irqrestore(&scr->lock,flags);
	if(r)return r;
	r=flush?flush(scr,&clipped):0;
	flags=spinlock_lock_irqsave(&scr->lock);
	screen_set_flushing_locked(scr,false);
	if(r){
		if(had_pending)(void)screen_mark_dirty_locked(scr,&pending);
		(void)screen_mark_dirty_locked(scr,&clipped);
	}
	else{
		scr->frame++;
		/*
		 * Do not re-mark damage this flush already covered. Restoring a
		 * consumed rect made the next output flush a leftover fullscreen
		 * compose.
		 */
		if(had_pending&&
			(pending.s.x<clipped.s.x||pending.s.y<clipped.s.y||
			pending.d.x>clipped.d.x||pending.d.y>clipped.d.y))
			(void)screen_mark_dirty_locked(scr,&pending);
	}
	spinlock_unlock_irqrestore(&scr->lock,flags);
	screen_flush_completed(scr,r);
	return r;
}
