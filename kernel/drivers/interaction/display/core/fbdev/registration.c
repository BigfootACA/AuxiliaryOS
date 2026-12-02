/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Display-client binding and Linux framebuffer device registration.
 */

#define TAG "fbdev"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<linux/fb.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/mm/fault.h>
#include<kernel/soc/dma.h>
#include<kernel/video/screen.h>
#include "fbdev.h"
#include<kernel/fs/devtmpfs.h>

static fbdev*framebuffers[FB_MAX];
static spinlock fbdev_registry_lock=spinlock_initiator;

static int fbdev_reserve_index(unsigned*index){
	uintn_t flags;
	if(unlikely(!index))RET(EINVAL);
	flags=spinlock_lock_irqsave(&fbdev_registry_lock);
	for(unsigned i=0;i<FB_MAX;i++)if(!framebuffers[i]){
		framebuffers[i]=(fbdev*)(uintptr_t)1;
		*index=i;
		spinlock_unlock_irqrestore(&fbdev_registry_lock,flags);
		return 0;
	}
	spinlock_unlock_irqrestore(&fbdev_registry_lock,flags);
	RET(ENOSPC);
}

static void fbdev_release_index(unsigned index){
	uintn_t flags=spinlock_lock_irqsave(&fbdev_registry_lock);
	if(index<FB_MAX&&framebuffers[index]==(fbdev*)(uintptr_t)1)framebuffers[index]=NULL;
	spinlock_unlock_irqrestore(&fbdev_registry_lock,flags);
}

static fbdev*fbdev_find(device*display){
	fbdev*fb=NULL;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&fbdev_registry_lock);
	for(unsigned i=0;i<FB_MAX;i++)if(
		framebuffers[i]&&framebuffers[i]!=(fbdev*)(uintptr_t)1&&
		framebuffers[i]->display==display
	){
		fb=framebuffers[i];
		break;
	}
	spinlock_unlock_irqrestore(&fbdev_registry_lock,flags);
	return fb;
}

static bool fbdev_unregister_index(fbdev*fb){
	bool removed=false;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&fbdev_registry_lock);
	if(fb&&fb->index<FB_MAX&&framebuffers[fb->index]==fb){
		framebuffers[fb->index]=NULL;
		removed=true;
	}
	spinlock_unlock_irqrestore(&fbdev_registry_lock,flags);
	return removed;
}

static int fbdev_attach(device*display){
	display_layer_state state={
		.z=INT32_MIN,
		.opacity=255,
		.visible=true,
		.opaque=true,
	};
	display_mode mode;
	screen*output;
	fbdev*fb=NULL;
	size_t required;
	size_t map_size;
	bool hardware=display_has_hardware_layers(display);
	unsigned index=0;
	char name[16];
	int r;
	if (unlikely(!display || (display->status != DEVICE_PROBING &&
				 display->status != DEVICE_STARTED)))
		return ENODEV;
	if((r=display_mode_current(display,NULL,&mode))!=0)return r;
	if(unlikely(mode.width>UINT32_MAX||mode.height>UINT32_MAX||mode.stride>UINT32_MAX))RET(EOVERFLOW);
	CHKRET(display_mode_required_size(&mode,&required));
	if(unlikely(required>UINT32_MAX||required>SIZE_MAX-PAGE_SIZE+1))RET(EOVERFLOW);
	map_size=round_up(required,PAGE_SIZE);
	CHKRET(fbdev_reserve_index(&index));
	if(unlikely(!(fb=zalloc(sizeof(*fb))))){
		r=ENOMEM;
		goto fail_index;
	}
	if(hardware)fb->dma_dev=display_dma_device(display);
	if(hardware)fb->allocation=dma_alloc_coherent(fb->dma_dev,map_size,&fb->allocation_dma);
	else fb->allocation=vzalloc(map_size);
	if(unlikely(!fb->allocation)){
		r=ENOMEM;
		goto fail_fb;
	}
	if(hardware&&fb->allocation_dma>UINT32_MAX){
		r=EOVERFLOW;
		goto fail_buffer;
	}
	mutex_init(&fb->lock,"fbdev");
	fb->display=display;
	fb->size=required;
	fb->map_size=map_size;
	fb->width=mode.width;
	fb->height=mode.height;
	fb->stride=mode.stride;
	fb->format=mode.format;
	fb->index=index;
	fb->dma_allocation=hardware;
	if(unlikely(!(output=display_get_screen(display)))){
		r=ENODEV;
		goto fail_buffer;
	}
	if(hardware){
		display_put_screen(output);
		r=display_layer_create_owned_with_state(
			display,&fb->layer,FBDEV_LAYER_ID_BASE+index,fb->allocation,map_size,mode.width,mode.height,mode.stride,mode.format,&state,fb
		);
	}else{
		bool invalid=output->width!=mode.width||output->height!=mode.height||output->stride!=mode.stride||output->format!=mode.format;
		if(!invalid)invalid=!output->buffer||((uintptr_t)output->buffer%PAGE_SIZE)!=0;
		display_put_screen(output);
		if(unlikely(invalid)){
			r=EINVAL;
			goto fail_buffer;
		}
		r=display_layer_create_owned_primary(
			display,&fb->layer,FBDEV_LAYER_ID_BASE+index,fb->allocation,map_size,mode.width,mode.height,mode.stride,mode.format,&state,fb,
			fbdev_storage_changed
		);
	}
	if(r)goto fail_buffer;
	if(unlikely(!(fb->screen=display_layer_get_owned_screen(fb->layer,fb)))){
		r=ENODEV;
		goto fail_layer;
	}
	snprintf(name,sizeof(name),"fb%u",index);
	if((r=devfs_register(
		name,FILE_CHAR,makedev(FBDEV_MAJOR,index),S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP,&fbdev_fops,fb
	))!=0)goto fail_layer;
	fb->registered=true;
	spinlock_lock(&fbdev_registry_lock);
	framebuffers[index]=fb;
	spinlock_unlock(&fbdev_registry_lock);
	if((r=fb_ipcbus_register(fb))!=0){
		dev_warn(display,"framebuffer ipcbus object unavailable: %s",strerror(r));
	}
	dev_info(display,"registered /dev/%s (%zux%zu, %zu bpp)",name,mode.width,mode.height,color_format_bits(mode.format));
	return 0;
fail_layer:
	display_put_screen(fb->screen);
	fb->screen=NULL;
	(void)display_layer_destroy_owned(fb->layer,fb);
fail_buffer:
	if(fb->allocation){
		if(hardware)dma_free_coherent(fb->dma_dev,map_size,fb->allocation,fb->allocation_dma);
		else vfree(fb->allocation);
	}
fail_fb:
	free(fb);
fail_index:
	fbdev_release_index(index);
	return r;
}

static bool fbdev_mapping_matches(const file*fo,const void*data){
	return fo&&fo->ops==&fbdev_fops&&fo->private==data;
}

void fbdev_kiosk_guard_transition(void){
	fbdev*items[FB_MAX];
	size_t count=0;
	spinlock_lock(&fbdev_registry_lock);
	for(unsigned i=0;i<FB_MAX&&count<ARRAY_SIZE(items);i++)
		if(framebuffers[i]&&framebuffers[i]!=(fbdev*)(uintptr_t)1)
			items[count++]=framebuffers[i];
	spinlock_unlock(&fbdev_registry_lock);
	for(size_t i=0;i<count;i++){
		fbdev*fb=items[i];
		if(!fb)continue;
		(void)mutex_lock_uninterruptible(&fb->lock);
		fb->map_generation++;
		mutex_unlock(&fb->lock);
		(void)mm_invalidate_file_mappings(fbdev_mapping_matches,fb);
	}
}

static int fbdev_detach(device*display){
	fbdev*fb;
	const void*backend_owner;
	display_layer*layer;
	void*allocation;
	dma_addr_t allocation_dma;
	device*dma_dev;
	size_t map_size;
	unsigned index;
	bool dma_allocation,release;
	bool removed;
	screen*borrowed;
	char name[16];
	int r;
	if(unlikely(!display||!(fb=fbdev_find(display))))RET(ENODEV);
	fb_ipcbus_unregister(fb);
	CHKRET(mutex_lock(&fb->lock));
	if(fb->teardown_complete){
		mutex_unlock(&fb->lock);
		RET(ENODEV);
	}
	fb->unregistering=true;
	fb->registered=false;
	backend_owner=fb->backend_owner;
	fb->backend_owner=NULL;
	index=fb->index;
	mutex_unlock(&fb->lock);
	if(backend_owner)display_scanout_release(fb->display,backend_owner);
	snprintf(name,sizeof(name),"fb%u",index);
	r=devfs_unregister(name,FILE_CHAR,makedev(FBDEV_MAJOR,index));
	if(r&&r!=ENODEV)return r;
	(void)mm_invalidate_file_mappings(fbdev_mapping_matches,fb);
	CHKRET(mutex_lock(&fb->lock));
	layer=fb->layer;
	borrowed=fb->screen;
	fb->screen=NULL;
	mutex_unlock(&fb->lock);
	display_put_screen(borrowed);
	if(layer&&(r=display_layer_destroy_owned(layer,fb))!=0&&r!=ENODEV)return r;
	CHKRET(mutex_lock(&fb->lock));
	fb->layer=NULL;
	allocation=fb->allocation,allocation_dma=fb->allocation_dma;
	map_size=fb->map_size,dma_allocation=fb->dma_allocation;
	dma_dev=fb->dma_dev;
	fb->allocation=NULL,fb->allocation_dma=0;
	fb->size=fb->map_size=0;
	mutex_unlock(&fb->lock);
	if(allocation){
		if(dma_allocation)dma_free_coherent(dma_dev,map_size,allocation,allocation_dma);
		else vfree(allocation);
	}
	removed=fbdev_unregister_index(fb);
	(void)mutex_lock_uninterruptible(&fb->lock);
	fb->display=NULL;
	fb->teardown_complete=true;
	release=!fb->open_count;
	mutex_unlock(&fb->lock);
	if(release)free(fb);
	return removed?0:ENODEV;
}

static display_client fbdev_client={
	.added=fbdev_attach,
	.removed=fbdev_detach,
};

static void fbdev_init(void){
	int r=display_client_register(&fbdev_client);
	if(r&&r!=EALREADY)log_warn("register display client failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(fbdev_init);
