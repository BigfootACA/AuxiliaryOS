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
#include "fbdev.h"

static int fbdev_open(file*fo,void*data){
	fbdev*fb=data;
	int r;
	if(unlikely(!fo||!fb))RET(ENODEV);
	CHKRET(mutex_lock(&fb->lock));
	if(unlikely(!fb->registered||fb->unregistering||fb->teardown_complete))r=ENODEV;
	else fb->open_count++,fo->private=fb,r=0;
	mutex_unlock(&fb->lock);
	return r;
}

static int fbdev_close(file*fo){
	fbdev*fb;
	bool release=false;
	int r=0;
	if(unlikely(!fo))RET(EINVAL);
	fb=fo->private;
	if(fb){
		(void)mutex_lock_uninterruptible(&fb->lock);
		if(fb->registered&&!fb->unregistering&&fb->layer&&fb->screen)
			r=display_layer_refresh_owned(fb->layer,fb);
		WARN_ON(!fb->open_count);
		if(fb->open_count)fb->open_count--;
		release=fb->teardown_complete&&!fb->open_count;
		mutex_unlock(&fb->lock);
	}
	fo->private=NULL;
	if(release)free(fb);
	return r;
}

int fbdev_lock(file*fo,fbdev**result){
	fbdev*fb=fo?fo->private:NULL;
	int r;
	if(result)*result=NULL;
	if(unlikely(!fb||!result))RET(EBADF);
	if(unlikely((r=mutex_lock(&fb->lock))!=0))return r;
	if(unlikely(!fb->registered||!fb->layer||!fb->screen)){
		mutex_unlock(&fb->lock);
		RET(ENODEV);
	}
	*result=fb;
	return 0;
}

static int fbdev_read(file*fo,void*buffer,size_t length,size_t*done){
	fbdev*fb;
	size_t copy;
	uintn_t flags;
	int r;
	if(unlikely(!buffer||!done))RET(EINVAL);
	*done=0;
	CHKRET(fbdev_lock(fo,&fb));
	if(unlikely(fo->pos<0)){
		r=EINVAL;
		goto out;
	}
	if((size_t)fo->pos>=fb->size){
		r=0;
		goto out;
	}
	copy=MIN(length,fb->size-(size_t)fo->pos);
	flags=spinlock_lock_irqsave(&fb->screen->lock);
	if(unlikely(fb->screen->changing||fb->screen->flushing))r=EBUSY;
	else{
		memcpy(buffer,(const uint8_t*)fb->screen->buffer+(size_t)fo->pos,copy);
		fo->pos+=(off_t)copy;
		*done=copy;
		r=0;
	}
	spinlock_unlock_irqrestore(&fb->screen->lock,flags);
out:
	mutex_unlock(&fb->lock);
	return r;
}

static int fbdev_write(file*fo,const void*buffer,size_t length,size_t*done){
	fbdev*fb;
	area dirty;
	size_t copy;
	size_t start;
	size_t end;
	uintn_t flags;
	int r;
	if(unlikely(!buffer||!done))RET(EINVAL);
	*done=0;
	CHKRET(fbdev_lock(fo,&fb));
	if(unlikely(fo->pos<0)){
		r=EINVAL;
		goto out;
	}
	if((size_t)fo->pos>=fb->size){
		r=length?ENOSPC:0;
		goto out;
	}
	start=(size_t)fo->pos;
	copy=MIN(length,fb->size-start);
	end=start+copy;
	dirty=(area){{0,start/fb->stride},{fb->width,MIN(fb->height,(end+fb->stride-1)/fb->stride)}};
	flags=spinlock_lock_irqsave(&fb->screen->lock);
	if(unlikely(fb->screen->changing||fb->screen->flushing))r=EBUSY;
	else{
		memcpy((uint8_t*)fb->screen->buffer+start,buffer,copy);
		r=screen_mark_dirty_locked(fb->screen,&dirty);
	}
	spinlock_unlock_irqrestore(&fb->screen->lock,flags);
	if(r)goto out;
	fo->pos+=(off_t)copy;
	*done=copy;
out:
	if(!r&&*done)r=screen_flush(fb->screen);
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
	if(r)goto out;
	flags=spinlock_lock_irqsave(&fb->screen->lock);
	if(unlikely(fb->screen->changing||fb->screen->flushing))r=EBUSY;
	else *address=(uintptr_t)fb->screen->buffer+(size_t)offset;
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
	if(!r)r=display_layer_refresh_owned(fb->layer,fb);
	mutex_unlock(&fb->lock);
	return r;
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
	.sync=fbdev_sync,
	.set_pos=fbdev_set_pos,
	.get_pos=fbdev_get_pos,
	.get_size=fbdev_get_size,
};
