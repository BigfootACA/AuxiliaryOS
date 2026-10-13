/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<gui/image.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>

/*
 * One decoded copy of each icon, held as an unlinked file the manager keeps a
 * descriptor to. Clients receive a duplicate of that descriptor and map it
 * read-only, so every window that shows the same icon reads the same pages
 * instead of decoding its own copy.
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

static int wm_icon_store(const gui_image*image,uint64_t*bytes){
	char path[64];
	const uint8_t*data=(const uint8_t*)image->pixels;
	size_t total=image->stride*image->height,written=0;
	int fd;
	(void)snprintf(
		path,sizeof(path),"/tmp/.wm-icon-%u-%u",(unsigned)getpid(),
		(unsigned)image->width
	);
	if((fd=open(path,O_RDWR|O_CREAT|O_TRUNC|O_CLOEXEC,0600))<0)return -1;
	/* The name is dropped immediately: the descriptor keeps the pages alive. */
	(void)unlink(path);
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
	*bytes=total;
	return fd;
}

int wm_icon_pool_get(
	const char*name,uint32_t size,struct wm_icon_info*info,int*fd
){
	wm_icon_pool*pool=&wm_icons;
	wm_icon_entry*entry;
	gui_image*image;
	uint64_t bytes=0;
	int stored;
	if(!name||!name[0]||!info||!fd||strlen(name)>=WM_ICON_NAME_MAX){
		errno=EINVAL;
		return -1;
	}
	if(!size)size=WM_ICON_DEFAULT_SIZE;
	if(size>WM_ICON_MAX_SIZE){errno=E2BIG;return -1;}
	if((entry=wm_icon_find(pool,name,size))){
		*info=entry->info;
		*fd=entry->fd;
		return 0;
	}
	if(pool->count>=WM_ICON_POOL_ENTRIES){errno=ENOSPC;return -1;}
	if(!(image=gui_icon_get(name,size)))return -1;
	stored=wm_icon_store(image,&bytes);
	if(stored<0){
		int saved=errno;
		gui_image_put(image);
		errno=saved;
		return -1;
	}
	entry=&pool->entries[pool->count++];
	memset(entry,0,sizeof(*entry));
	strlcpy(entry->name,name,sizeof(entry->name));
	entry->size=size;
	entry->fd=stored;
	entry->info=(struct wm_icon_info){
		.width=image->width,
		.height=image->height,
		.stride=(uint32_t)image->stride,
		.format=WM_ICON_FORMAT_ARGB8888,
		.bytes=bytes,
	};
	entry->image=image;
	entry->descriptor=(lv_image_dsc_t){
		.header={
			.magic=LV_IMAGE_HEADER_MAGIC,
			.cf=LV_COLOR_FORMAT_ARGB8888,
			.flags=0,
			.w=(uint32_t)image->width,
			.h=(uint32_t)image->height,
			.stride=(uint32_t)image->stride,
			.reserved_2=0,
		},
		.data_size=(uint32_t)bytes,
		.data=(const uint8_t*)image->pixels,
	};
	*info=entry->info;
	*fd=entry->fd;
	return 0;
}

const lv_image_dsc_t*wm_icon_pool_descriptor(const char*name,uint32_t size){
	struct wm_icon_info info;
	wm_icon_entry*entry;
	int fd;
	if(!name)return NULL;
	if(!size)size=WM_ICON_DEFAULT_SIZE;
	if(wm_icon_pool_get(name,size,&info,&fd)<0)return NULL;
	entry=wm_icon_find(&wm_icons,name,size);
	return entry?&entry->descriptor:NULL;
}
