/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Framebuffer character-device data access and mapping operations.
 */

#define TAG "fbdev"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/fault.h>
#include<kernel/video/area.h>
#include<kernel/video/screen.h>
#include<kernel/task/task.h>
#include<kernel/interaction/display/display-core.h>
#include<kernel/interaction/display/display-frame.h>
#include<kernel/video/kiosk-guard.h>
#include "fbdev.h"

/* How long a read or write waits for a composition or mode change to let the buffer go. */
#define FBDEV_SETTLE_MS 1000U

static int fbdev_open(file*fo,void*data){
	fbdev*fb=data;
	int r;
	if(unlikely(!fo||!fb))RET(ENODEV);
	if((r=kiosk_guard_display_check(fb))!=0)return r;
	CHKRET(mutex_lock(&fb->lock));
	if(unlikely(!fb->registered||fb->unregistering||fb->teardown_complete))r=ENODEV;
	else if(unlikely(fb->backend_owner&&fb->backend_owner!=fb))r=EBUSY;
	else if(unlikely((r=display_scanout_claim(fb->display,fb,"fbdev")))){}
	else{
		fb->backend_owner=fb;
		fb->backend_bus=0;
		fb->backend_is_bus=false;
		fb->open_count++;
		fo->private=fb;
		r=0;
	}
	mutex_unlock(&fb->lock);
	return r;
}

static int fbdev_close(file*fo){
	fbdev*fb;
	bool release=false,release_backend=false;
	int r=0;
	if(unlikely(!fo))RET(EINVAL);
	fb=fo->private;
	if(fb){
		(void)mutex_lock_uninterruptible(&fb->lock);
		if(fb->registered&&!fb->unregistering&&fb->layer&&fb->screen)
			r=fbdev_refresh(fb);
		WARN_ON(!fb->open_count);
		if(fb->open_count)fb->open_count--;
		if(!fb->open_count&&fb->backend_owner==fb){
			fb->backend_owner=NULL;
			release_backend=true;
		}
		release=fb->teardown_complete&&!fb->open_count;
		mutex_unlock(&fb->lock);
		if(release_backend)display_scanout_release(fb->display,fb);
	}
	fo->private=NULL;
	if(release)free(fb);
	return r;
}

/*
 * The screen's lock, once its buffer can be used: a mode change replacing
 * the buffer, or for a writer a composition reading it, lasts moments, which
 * a read or write waits out rather than failing. A composition only reads
 * the buffer, so a reader need not wait for one; a writer must, as the
 * composition ending clears the dirty area the write marked.
 */
static int fbdev_screen_lock(fbdev*fb,bool writing,uintn_t*flags){
	for(unsigned tries=0;;tries++){
		*flags=spinlock_lock_irqsave(&fb->screen->lock);
		if(!fb->screen->changing&&(!writing||!fb->screen->flushing))return 0;
		spinlock_unlock_irqrestore(&fb->screen->lock,*flags);
		if(tries>=FBDEV_SETTLE_MS)RET(EBUSY);
		task_msleep(1);
	}
}

/* The layer recomposed: another composition under way says EBUSY, and is waited out as the window code does. */
int fbdev_refresh(fbdev*fb){
	int r;
	for(unsigned tries=0;(r=display_layer_refresh_owned(fb->layer,fb))==EBUSY&&tries<FBDEV_SETTLE_MS;tries++)
		task_msleep(1);
	return r;
}

int fbdev_set_state(fbdev*fb,const display_layer_state*state){
	int r;
	for(unsigned tries=0;(r=display_layer_set_owned_state(fb->layer,state,fb))==EBUSY&&tries<FBDEV_SETTLE_MS;tries++)
		task_msleep(1);
	return r;
}

int fbdev_lock(file*fo,fbdev**result){
	fbdev*fb=fo?fo->private:NULL;
	int r;
	if(result)*result=NULL;
	if(unlikely(!fb||!result))RET(EBADF);
	CHKRET(kiosk_guard_display_check(fb));
	if(unlikely((r=mutex_lock(&fb->lock))!=0))return r;
	if(unlikely(!fb->registered||!fb->layer||!fb->screen)){
		mutex_unlock(&fb->lock);
		RET(ENODEV);
	}
	*result=fb;
	return 0;
}

static int fbdev_read(
	file*fo,void*buffer,size_t length,size_t*done,off_t*pos
){
	fbdev*fb;
	size_t copy;
	off_t start=file_io_offset(fo,pos);
	uintn_t flags;
	int r;
	if(unlikely(!buffer||!done))RET(EINVAL);
	*done=0;
	CHKRET(fbdev_lock(fo,&fb));
	if(unlikely(start<0)){
		r=EINVAL;
		goto out;
	}
	if((size_t)start>=fb->size){
		r=0;
		goto out;
	}
	copy=MIN(length,fb->size-(size_t)start);
	if((r=fbdev_screen_lock(fb,false,&flags)))goto out;
	memcpy(buffer,(const uint8_t*)fb->screen->buffer+(size_t)start,copy);
	file_io_advance(fo,pos,copy);
	*done=copy;
	spinlock_unlock_irqrestore(&fb->screen->lock,flags);
out:
	mutex_unlock(&fb->lock);
	return r;
}

static int fbdev_write(
	file*fo,const void*buffer,size_t length,size_t*done,off_t*pos
){
	fbdev*fb;
	area dirty;
	size_t copy;
	size_t start;
	size_t end;
	off_t at=file_io_offset(fo,pos);
	uintn_t flags;
	int r;
	if(unlikely(!buffer||!done))RET(EINVAL);
	*done=0;
	CHKRET(fbdev_lock(fo,&fb));
	if(unlikely(at<0)){
		r=EINVAL;
		goto out;
	}
	if((size_t)at>=fb->size){
		r=length?ENOSPC:0;
		goto out;
	}
	start=(size_t)at;
	copy=MIN(length,fb->size-start);
	end=start+copy;
	dirty=(area){{0,start/fb->stride},{fb->width,MIN(fb->height,(end+fb->stride-1)/fb->stride)}};
	if((r=fbdev_screen_lock(fb,true,&flags)))goto out;
	memcpy((uint8_t*)fb->screen->buffer+start,buffer,copy);
	r=screen_mark_dirty_locked(fb->screen,&dirty);
	spinlock_unlock_irqrestore(&fb->screen->lock,flags);
	if(r)goto out;
	file_io_advance(fo,pos,copy);
	*done=copy;
out:
	// what was written is in; a composition under way is waited out, not reported as failure
	for(unsigned tries=0;!r&&*done&&(r=screen_flush(fb->screen))==EBUSY&&tries<FBDEV_SETTLE_MS;tries++){
		r=0;
		task_msleep(1);
	}
	mutex_unlock(&fb->lock);
	return r;
}

static int fbdev_set_pos(file*fo,off_t pos){
	fbdev*fb;
	int r;
	CHKRET(fbdev_lock(fo,&fb));
	if(unlikely(pos<0||(uint64_t)pos>fb->size))r=EINVAL;
	else{
		fo->pos=pos;
		r=0;
	}
	mutex_unlock(&fb->lock);
	return r;
}

static int fbdev_get_pos(file*fo,off_t*pos){
	fbdev*fb;
	if(unlikely(!pos))RET(EINVAL);
	CHKRET(fbdev_lock(fo,&fb));
	*pos=fo->pos;
	mutex_unlock(&fb->lock);
	return 0;
}

static int fbdev_get_size(file*fo,size_t*size){
	fbdev*fb;
	if(unlikely(!size))RET(EINVAL);
	CHKRET(fbdev_lock(fo,&fb));
	*size=fb->size;
	mutex_unlock(&fb->lock);
	return 0;
}

static int fbdev_map(file*fo,uintptr_t*address,off_t offset,size_t length,file_flag flag){
	fbdev*fb;
	uintn_t flags;
	int r=0;
	if(unlikely(!address))RET(EINVAL);
	CHKRET(fbdev_lock(fo,&fb));
	if(unlikely(offset<0||(size_t)offset>fb->map_size||length>fb->map_size-(size_t)offset))r=EINVAL;
	else if(unlikely(flag!=FILE_READ&&flag!=FILE_WRITE))r=EINVAL;
	if(r||(r=fbdev_screen_lock(fb,false,&flags)))goto out;
	*address=(uintptr_t)fb->screen->buffer+(size_t)offset;
	spinlock_unlock_irqrestore(&fb->screen->lock,flags);
out:
	mutex_unlock(&fb->lock);
	return r;
}

static int fbdev_sync(file*fo){
	fbdev*fb;
	area full;
	int r;
	CHKRET(fbdev_lock(fo,&fb));
	full=(area){{0,0},{fb->width,fb->height}};
	r=screen_mark_dirty(fb->screen,&full);
	if(!r)r=fbdev_refresh(fb);
	mutex_unlock(&fb->lock);
	return r;
}

int fbdev_backend_acquire(fbdev*fb,const void*owner,uint64_t bus,
	bool bus_owner,const char*name){
	int r;
	if(unlikely(!fb||!owner||!name||!*name))RET(EINVAL);
	CHKRET(mutex_lock(&fb->lock));
	if(unlikely(!fb->registered||fb->unregistering||!fb->layer||!fb->screen))r=ENODEV;
	else if(fb->backend_owner&&fb->backend_owner!=owner)r=EBUSY;
	else if((r=display_scanout_claim(fb->display,owner,name))){}
	else{
		fb->backend_owner=owner;
		fb->backend_bus=bus;
		fb->backend_is_bus=bus_owner;
	}
	mutex_unlock(&fb->lock);
	return r;
}

void fbdev_backend_release(fbdev*fb,const void*owner){
	bool release=false;
	if(unlikely(!fb||!owner))return;
	(void)mutex_lock_uninterruptible(&fb->lock);
	if(fb->backend_owner==owner){
		fb->backend_owner=NULL;
		fb->backend_bus=0;
		release=true;
	}
	mutex_unlock(&fb->lock);
	if(release)display_scanout_release(fb->display,owner);
}

int fbdev_info_get(fbdev*fb,fbdev_info*info){
	display_layer_info layer;
	int r;
	if(unlikely(!fb||!info))RET(EINVAL);
	CHKRET(mutex_lock(&fb->lock));
	if(unlikely(!fb->registered||!fb->layer||!fb->screen)){r=ENODEV;goto out;}
	if(unlikely((r=display_layer_get_info(fb->layer,&layer))))goto out;
	info->width=fb->width;
	info->height=fb->height;
	info->stride=fb->stride;
	info->size=fb->size;
	info->bits_per_pixel=color_format_bits(fb->format);
	info->format=fb->format;
	info->blanked=!layer.state.visible;
out:
	mutex_unlock(&fb->lock);
	return r;
}

int fbdev_pixels_read(fbdev*fb,size_t offset,void*buffer,size_t length,size_t*done){
	uintn_t flags;
	int r;
	if(unlikely(!fb||!buffer||!done))RET(EINVAL);
	*done=0;
	CHKRET(mutex_lock(&fb->lock));
	if(unlikely(!fb->registered||!fb->layer||!fb->screen)){r=ENODEV;goto out;}
	if(unlikely(offset>fb->size||length>fb->size-offset)){r=ERANGE;goto out;}
	if(unlikely((r=fbdev_screen_lock(fb,false,&flags))))goto out;
	memcpy(buffer,(const uint8_t*)fb->screen->buffer+offset,length);
	spinlock_unlock_irqrestore(&fb->screen->lock,flags);
	*done=length;
out:
	mutex_unlock(&fb->lock);
	return r;
}

int fbdev_pixels_write(fbdev*fb,size_t offset,const void*buffer,size_t length,size_t*done){
	area dirty;
	uintn_t flags;
	size_t end;
	int r;
	if(unlikely(!fb||!buffer||!done))RET(EINVAL);
	*done=0;
	CHKRET(mutex_lock(&fb->lock));
	if(unlikely(!fb->registered||!fb->layer||!fb->screen)){r=ENODEV;goto out;}
	if(unlikely(offset>fb->size||length>fb->size-offset)){r=ERANGE;goto out;}
	end=offset+length;
	dirty=(area){{0,offset/fb->stride},{fb->width,MIN(fb->height,(end+fb->stride-1)/fb->stride)}};
	if(unlikely((r=fbdev_screen_lock(fb,true,&flags))))goto out;
	memcpy((uint8_t*)fb->screen->buffer+offset,buffer,length);
	r=screen_mark_dirty_locked(fb->screen,&dirty);
	spinlock_unlock_irqrestore(&fb->screen->lock,flags);
	if(!r)r=fbdev_refresh(fb);
	if(!r)*done=length;
out:
	mutex_unlock(&fb->lock);
	return r;
}

int fbdev_blank(fbdev*fb,bool blank){
	display_layer_info info;
	display_layer_state state;
	int r;
	if(unlikely(!fb))RET(EINVAL);
	CHKRET(mutex_lock(&fb->lock));
	if(unlikely(!fb->registered||!fb->layer||!fb->screen)){r=ENODEV;goto out;}
	if(unlikely((r=display_layer_get_info(fb->layer,&info))))goto out;
	state=info.state;
	state.visible=!blank;
	if(!(r=fbdev_set_state(fb,&state)))r=fbdev_refresh(fb);
	if(!r){
		fb->blanked=blank;
		(void)display_frame_power_set(fb->display,!blank);
	}
out:
	mutex_unlock(&fb->lock);
	return r;
}

int fbdev_pan(fbdev*fb,size_t xoffset,size_t yoffset){
	if(unlikely(!fb))RET(EINVAL);
	if(xoffset||yoffset)RET(EOPNOTSUPP);
	return 0;
}

static bool fbdev_mapping_matches(const file*fo,const void*data){
	return fo&&fo->ops==&fbdev_fops&&fo->private==data;
}

void fbdev_storage_changed(display_layer*layer,const void*owner){
	(void)layer;
	mm_invalidate_file_mappings(fbdev_mapping_matches,owner);
}

const file_operations fbdev_fops={
	.open=fbdev_open,
	.close=fbdev_close,
	.read=fbdev_read,
	.write=fbdev_write,
	.ioctl=fbdev_ioctl,
	.map=fbdev_map,
	.map_external=true,
	.sync=fbdev_sync,
	.positional_io=true,
	.set_pos=fbdev_set_pos,
	.get_pos=fbdev_get_pos,
	.get_size=fbdev_get_size,
};
