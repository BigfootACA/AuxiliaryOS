/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<gui/image.h>
#include<gui/image-client.h>
#include<errno.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>

/*
 * The manager's view of every icon it draws. imaged decodes the icon and the
 * manager attaches imaged's shared segment, so its titlebars read the same
 * pages as the shell and the applications. Without imaged it decodes locally.
 *
 * Clients that still ask the manager (WM_MSG_ICON) receive a memfd copy,
 * made the first time one of them asks for that icon.
 */

/* One pool per manager process, kept out of wm_state so it stays stack sized. */
static wm_icon_pool wm_icons;

static wm_icon_entry*wm_icon_find(
	wm_icon_pool*pool,const char*name,uint32_t size
){
	for(size_t index=0;index<pool->count;index++){
		wm_icon_entry*entry=&pool->entries[index];
		if(entry->size!=size||strcmp(entry->name,name))continue;
		return entry;
	}
	return NULL;
}

static int wm_icon_store(const void*pixels,size_t total){
	const uint8_t*data=pixels;
	size_t written=0;
	int fd;
	if((fd=memfd_create("wm-icon",MFD_CLOEXEC))<0)return -1;
	while(written<total){
		ssize_t got=write(fd,data+written,total-written);
		if(got<0&&errno==EINTR)continue;
		if(got<=0){
			int saved=errno?:EIO;
			(void)close(fd);
			errno=saved;
			return -1;
		}
		written+=(size_t)got;
	}
	return fd;
}

static wm_icon_entry*wm_icon_load(const char*name,uint32_t size){
	wm_icon_pool*pool=&wm_icons;
	wm_icon_entry*entry;
	const uint32_t*pixels;
	uint32_t width,height;
	size_t stride,bytes;
	if((entry=wm_icon_find(pool,name,size)))return entry;
	if(pool->count>=WM_ICON_POOL_ENTRIES){errno=ENOSPC;return NULL;}
	entry=&pool->entries[pool->count];
	memset(entry,0,sizeof(*entry));
	entry->fd=-1;
	if(gui_image_client_attach(NULL,IMAGED_REQUEST_ICON,name,size,&entry->view)==0){
		pixels=entry->view.pixels;
		width=entry->view.width,height=entry->view.height;
		stride=entry->view.stride,bytes=entry->view.bytes;
	}else if((entry->image=gui_icon_get(name,size))){
		pixels=entry->image->pixels;
		width=entry->image->width,height=entry->image->height;
		stride=entry->image->stride,bytes=entry->image->stride*entry->image->height;
	}else return NULL;
	strlcpy(entry->name,name,sizeof(entry->name));
	entry->size=size;
	entry->info=(struct wm_icon_info){
		.width=width,
		.height=height,
		.stride=(uint32_t)stride,
		.format=WM_ICON_FORMAT_ARGB8888,
		.bytes=bytes,
	};
	entry->descriptor=(lv_image_dsc_t){
		.header={
			.magic=LV_IMAGE_HEADER_MAGIC,
			.cf=LV_COLOR_FORMAT_ARGB8888,
			.flags=0,
			.w=width,
			.h=height,
			.stride=(uint32_t)stride,
			.reserved_2=0,
		},
		.data_size=(uint32_t)bytes,
		.data=(const uint8_t*)pixels,
	};
	pool->count++;
	return entry;
}

int wm_icon_pool_get(
	const char*name,uint32_t size,struct wm_icon_info*info,int*fd
){
	wm_icon_entry*entry;
	if(!name||!name[0]||!info||!fd||strlen(name)>=WM_ICON_NAME_MAX){
		errno=EINVAL;
		return -1;
	}
	if(!size)size=WM_ICON_DEFAULT_SIZE;
	if(size>WM_ICON_MAX_SIZE){errno=E2BIG;return -1;}
	if(!(entry=wm_icon_load(name,size)))return -1;
	if(entry->fd<0&&(entry->fd=wm_icon_store(entry->descriptor.data,(size_t)entry->info.bytes))<0)
		return -1;
	*info=entry->info;
	*fd=entry->fd;
	return 0;
}

const lv_image_dsc_t*wm_icon_pool_descriptor(const char*name,uint32_t size){
	wm_icon_entry*entry;
	if(!name||!name[0]||strlen(name)>=WM_ICON_NAME_MAX)return NULL;
	if(!size)size=WM_ICON_DEFAULT_SIZE;
	if(size>WM_ICON_MAX_SIZE)return NULL;
	entry=wm_icon_load(name,size);
	return entry?&entry->descriptor:NULL;
}
