/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"screen.h"
#include<errno.h>
#include<string.h>

int adreno_screen_begin(screen*output,const area*rect,adreno_screen_update*update){
	int error=0;
	if(!output||!rect||!update)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&output->lock);
	if(output->changing||output->flushing)error=EBUSY;
	else if(!screen_check_locked(output))error=EINVAL;
	else{
		*update=(adreno_screen_update){.output=output,.buffer=output->buffer,.rect=*rect,
			.info={.buffer_size=output->buffer_size,.width=output->width,.height=output->height,
				.stride=output->stride,.format=output->format,.generation=output->generation}};
		area_fix(&update->rect);
		update->rect.d.x=MIN(update->rect.d.x,output->width);
		update->rect.d.y=MIN(update->rect.d.y,output->height);
		if(update->rect.s.x>=update->rect.d.x||update->rect.s.y>=update->rect.d.y)error=EINVAL;
	}
	spinlock_unlock_irqrestore(&output->lock,flags);
	return error;
}

static int screen_current(const adreno_screen_update*update){
	screen*output=update->output;
	const screen_info*info=&update->info;
	if(output->changing||output->flushing)return EBUSY;
	if(output->generation!=info->generation||output->buffer!=update->buffer||
		output->buffer_size!=info->buffer_size||output->width!=info->width||
		output->height!=info->height||output->stride!=info->stride||output->format!=info->format)return ESTALE;
	return 0;
}

int adreno_screen_source(const adreno_screen_update*update,void*target,const void*source,size_t size){
	if(!update||!update->output||!target||!source)return EINVAL;
	uintptr_t base=(uintptr_t)update->buffer,address=(uintptr_t)source;
	bool inside=address>=base&&address-base<update->info.buffer_size;
	if(!inside&&(address>=base||size<=base-address)){memcpy(target,source,size);return 0;}
	if(!inside||size>update->info.buffer_size-(address-base))return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&update->output->lock);
	int error=screen_current(update);
	if(!error)memcpy(target,source,size);
	spinlock_unlock_irqrestore(&update->output->lock,flags);
	return error;
}

int adreno_screen_commit(const adreno_screen_update*update,const void*pixels,int result){
	if(result)return result;
	if(!update||!update->output||!pixels)return EINVAL;
	screen*output=update->output;
	const screen_info*info=&update->info;
	const area*rect=&update->rect;
	uintn_t flags=spinlock_lock_irqsave(&output->lock);
	int error=screen_current(update);
	if(!error){
		size_t bpp=color_format_bytes(info->format),bytes=(rect->d.x-rect->s.x)*bpp;
		for(uint64_t y=rect->s.y;y<rect->d.y;y++){
			size_t offset=y*info->stride+rect->s.x*bpp;
			memcpy((uint8_t*)output->buffer+offset,(const uint8_t*)pixels+offset,bytes);
		}
		error=screen_mark_dirty_locked(output,rect);
	}
	spinlock_unlock_irqrestore(&output->lock,flags);
	return error;
}
