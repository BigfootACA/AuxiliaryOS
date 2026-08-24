/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Per-output bounded UTF-8 clipboard storage and notification.
 */

#define TAG "window-clipboard"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/window.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/vma.h>
#include"device-private.h"

_Static_assert(sizeof(struct window_ioctl_clipboard_set)==64,"window clipboard set ABI");
_Static_assert(sizeof(struct window_ioctl_clipboard_status)==64,"window clipboard status ABI");
_Static_assert(sizeof(struct window_ioctl_clipboard_read)==72,"window clipboard read ABI");
_Static_assert(sizeof(struct window_event_clipboard)==96,"window clipboard event ABI");

typedef struct window_clipboard_targets{
	window_file**files;
	size_t count;
}window_clipboard_targets;

static void window_clipboard_targets_release(window_clipboard_targets*targets){
	if(unlikely(!targets))return;
	for(size_t index=0;index<targets->count;index++)window_file_event_put(targets->files[index]);
	free(targets->files);
	*targets=(window_clipboard_targets){0};
}

static int window_clipboard_targets_capture(
	window_device*windowdev,window_clipboard_targets*targets
){
	size_t capacity;
	uintn_t flags;
	int r=0;
	if(unlikely(!windowdev||!targets))RET(EINVAL);
	*targets=(window_clipboard_targets){0};
	if((r=mutex_lock(&windowdev->lock))!=0)return r;
	capacity=windowdev->open_count;
	if(unlikely(capacity>SIZE_MAX/sizeof(*targets->files))){
		mutex_unlock(&windowdev->lock);
		RET(EOVERFLOW);
	}
	if(capacity&&unlikely(!(targets->files=malloc(capacity*sizeof(*targets->files))))){
		mutex_unlock(&windowdev->lock);
		RET(ENOMEM);
	}
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	for(window_file*opened=windowdev->files;opened;opened=opened->next){
		if(!window_file_event_get_locked(opened))continue;
		if(unlikely(targets->count==capacity)){
			window_file_event_put(opened);
			r=EOVERFLOW;
			break;
		}
		targets->files[targets->count++]=opened;
	}
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
	mutex_unlock(&windowdev->lock);
	if(r){
		window_clipboard_targets_release(targets);
		return r;
	}
	return 0;
}

static void window_clipboard_targets_emit(
	window_clipboard_targets*targets,const struct window_event*event,
	window_file*owner
){
	if(unlikely(!targets||!event))return;
	for(size_t index=0;index<targets->count;index++){
		struct window_event delivered=*event;
		if(targets->files[index]!=owner){
			delivered.flags&=~WINDOW_EVENT_HAS_TARGET;
			delivered.window_id=WINDOW_UAPI_ID_AUTO;
		}
		window_file_queue_event_data(targets->files[index],&delivered);
		window_file_event_put(targets->files[index]);
	}
	free(targets->files);
	*targets=(window_clipboard_targets){0};
}

static bool window_clipboard_continuation(uint8_t byte){
	return (byte&0xc0U)==0x80U;
}

static int window_clipboard_validate_utf8(const void*text,size_t length){
	const uint8_t*data=text;
	size_t offset=0;
	if(length&&!text)RET(EINVAL);
	while(offset<length){
		uint8_t first=data[offset++];
		if(first<0x80U)continue;
		if(first>=0xc2U&&first<=0xdfU){
			if(offset>=length||!window_clipboard_continuation(data[offset]))RET(EILSEQ);
			offset++;
			continue;
		}
		if(first>=0xe0U&&first<=0xefU){
			uint8_t second;
			if(length-offset<2)RET(EILSEQ);
			second=data[offset++];
			if(!window_clipboard_continuation(data[offset])||
				(first==0xe0U&&second<0xa0U)||(first==0xedU&&second>=0xa0U)||
				!window_clipboard_continuation(second))RET(EILSEQ);
			offset++;
			continue;
		}
		if(first>=0xf0U&&first<=0xf4U){
			uint8_t second;
			if(length-offset<3)RET(EILSEQ);
			second=data[offset++];
			if(!window_clipboard_continuation(second)||
				(first==0xf0U&&second<0x90U)||(first==0xf4U&&second>=0x90U)||
				!window_clipboard_continuation(data[offset])||
				!window_clipboard_continuation(data[offset+1]))RET(EILSEQ);
			offset+=2;
			continue;
		}
		RET(EILSEQ);
	}
	return 0;
}

static uint64_t window_clipboard_next_generation(uint64_t generation){
	generation++;
	return generation?:1;
}

static void window_clipboard_fill_status_locked(
	window_device*windowdev,struct window_ioctl_clipboard_status*status
){
	*status=(struct window_ioctl_clipboard_status){
		.version=WINDOW_ABI_VERSION,
		.selection=WINDOW_SELECTION_CLIPBOARD,
		.format=windowdev->clipboard_format,
		.generation=windowdev->clipboard_generation,
		.length=windowdev->clipboard_length,
		.owner_window_id=WINDOW_UAPI_ID_AUTO,
	};
	if(windowdev->clipboard_owner){
		status->flags=WINDOW_CLIPBOARD_STATUS_OWNED;
		status->owner_window_id=windowdev->clipboard_owner_window_id;
		status->owner_pid=windowdev->clipboard_owner_pid;
	}
}

static void window_clipboard_fill_event_locked(
	window_device*windowdev,struct window_event*event
){
	*event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CLIPBOARD_CHANGED,
		.flags=WINDOW_EVENT_GLOBAL,
		.window_id=WINDOW_UAPI_ID_AUTO,
		.clipboard={
			.generation=windowdev->clipboard_generation,
			.length=windowdev->clipboard_length,
			.selection=WINDOW_SELECTION_CLIPBOARD,
			.format=windowdev->clipboard_format,
			.owner_window_id=WINDOW_UAPI_ID_AUTO,
		},
	};
	if(windowdev->clipboard_owner&&windowdev->clipboard_owner_window_id!=WINDOW_UAPI_ID_AUTO){
		event->flags|=WINDOW_EVENT_HAS_TARGET;
		event->window_id=windowdev->clipboard_owner_window_id;
	}
	if(windowdev->clipboard_owner){
		event->clipboard.owner_window_id=windowdev->clipboard_owner_window_id;
		event->clipboard.owner_pid=windowdev->clipboard_owner_pid;
	}
}

void window_device_clipboard_init(window_device*windowdev){
	if(unlikely(!windowdev))return;
	mutex_init(&windowdev->clipboard_lock,"window-clipboard-state");
	mutex_init(&windowdev->clipboard_update_lock,"window-clipboard-update");
	windowdev->clipboard_generation=1;
	windowdev->clipboard_format=WINDOW_CLIPBOARD_FORMAT_NONE;
	windowdev->clipboard_owner_window_id=WINDOW_UAPI_ID_AUTO;
}

static int window_clipboard_replace(
	window_file*opened,void*data,size_t length,uint64_t*generation
){
	window_device*windowdev=opened?opened->device:NULL;
	window_clipboard_targets targets;
	struct window_event event;
	void*old_data;
	window_file*owner;
	int r;
	if(unlikely(!windowdev||opened->closing||opened->closed))RET(EBADF);
	if((r=mutex_lock(&windowdev->clipboard_update_lock))!=0)return r;
	if((r=window_clipboard_targets_capture(windowdev,&targets))!=0){
		mutex_unlock(&windowdev->clipboard_update_lock);
		return r;
	}
	if((r=mutex_lock(&windowdev->clipboard_lock))!=0){
		window_clipboard_targets_release(&targets);
		mutex_unlock(&windowdev->clipboard_update_lock);
		return r;
	}
	old_data=windowdev->clipboard_data;
	windowdev->clipboard_data=data;
	windowdev->clipboard_length=length;
	windowdev->clipboard_owner=opened;
	windowdev->clipboard_format=WINDOW_CLIPBOARD_FORMAT_UTF8;
	windowdev->clipboard_owner_window_id=opened->window_id;
	windowdev->clipboard_owner_pid=opened->owner_pid;
	windowdev->clipboard_generation=window_clipboard_next_generation(windowdev->clipboard_generation);
	if(generation)*generation=windowdev->clipboard_generation;
	owner=windowdev->clipboard_owner;
	window_clipboard_fill_event_locked(windowdev,&event);
	mutex_unlock(&windowdev->clipboard_lock);
	free(old_data);
	window_clipboard_targets_emit(&targets,&event,owner);
	mutex_unlock(&windowdev->clipboard_update_lock);
	return 0;
}

int window_device_clipboard_set_text(
	window_file*opened,const void*text,size_t length
){
	void*data=NULL;
	int r;
	if(unlikely(!opened))RET(EINVAL);
	if(unlikely(length>WINDOW_CLIPBOARD_MAX_SIZE))RET(E2BIG);
	if((r=window_clipboard_validate_utf8(text,length))!=0)return r;
	if(length){
		if(unlikely(!(data=malloc(length))))RET(ENOMEM);
		memcpy(data,text,length);
	}
	r=window_clipboard_replace(opened,data,length,NULL);
	if(r)free(data);
	return r;
}

int window_device_clipboard_query(
	window_file*opened,struct window_ioctl_clipboard_status*status
){
	window_device*windowdev=opened?opened->device:NULL;
	int r;
	if(unlikely(!windowdev||!status))RET(EINVAL);
	if((r=mutex_lock(&windowdev->clipboard_lock))!=0)return r;
	window_clipboard_fill_status_locked(windowdev,status);
	mutex_unlock(&windowdev->clipboard_lock);
	return 0;
}

int window_device_clipboard_read_text(
	window_file*opened,uint64_t generation,void*text,size_t capacity,bool truncate,
	struct window_ioctl_clipboard_read*result
){
	window_device*windowdev=opened?opened->device:NULL;
	size_t copied=0;
	int r=0;
	if(unlikely(!windowdev||!result||(capacity&&!text)))RET(EINVAL);
	if(unlikely(capacity>WINDOW_CLIPBOARD_MAX_SIZE))RET(E2BIG);
	if((r=mutex_lock(&windowdev->clipboard_lock))!=0)return r;
	*result=(struct window_ioctl_clipboard_read){
		.version=WINDOW_ABI_VERSION,
		.flags=truncate?WINDOW_CLIPBOARD_READ_TRUNCATE:0,
		.selection=WINDOW_SELECTION_CLIPBOARD,
		.format=windowdev->clipboard_format,
		.generation=windowdev->clipboard_generation,
		.capacity=capacity,
		.length=windowdev->clipboard_length,
	};
	if(!windowdev->clipboard_owner)r=ENODATA;
	else if(generation&&generation!=windowdev->clipboard_generation)r=EAGAIN;
	else if(!capacity)r=0;
	else if(capacity<windowdev->clipboard_length&&!truncate)r=ENOSPC;
	else{
		copied=MIN(capacity,windowdev->clipboard_length);
		if(copied)memcpy(text,windowdev->clipboard_data,copied);
		result->copied=copied;
	}
	mutex_unlock(&windowdev->clipboard_lock);
	return r;
}

void window_device_clipboard_release_owner(window_file*opened){
	window_device*windowdev=opened?opened->device:NULL;
	window_clipboard_targets targets={0};
	struct window_event event;
	void*old_data;
	bool captured=false;
	if(unlikely(!windowdev))return;
	(void)mutex_lock_uninterruptible(&windowdev->clipboard_update_lock);
	(void)mutex_lock_uninterruptible(&windowdev->clipboard_lock);
	if(windowdev->clipboard_owner!=opened){
		mutex_unlock(&windowdev->clipboard_lock);
		mutex_unlock(&windowdev->clipboard_update_lock);
		return;
	}
	mutex_unlock(&windowdev->clipboard_lock);
	captured=window_clipboard_targets_capture(windowdev,&targets)==0;
	(void)mutex_lock_uninterruptible(&windowdev->clipboard_lock);
	old_data=windowdev->clipboard_data;
	windowdev->clipboard_data=NULL;
	windowdev->clipboard_length=0;
	windowdev->clipboard_owner=NULL;
	windowdev->clipboard_format=WINDOW_CLIPBOARD_FORMAT_NONE;
	windowdev->clipboard_owner_window_id=WINDOW_UAPI_ID_AUTO;
	windowdev->clipboard_owner_pid=0;
	windowdev->clipboard_generation=window_clipboard_next_generation(windowdev->clipboard_generation);
	window_clipboard_fill_event_locked(windowdev,&event);
	mutex_unlock(&windowdev->clipboard_lock);
	free(old_data);
	if(captured)window_clipboard_targets_emit(&targets,&event,NULL);
	else window_clipboard_targets_release(&targets);
	mutex_unlock(&windowdev->clipboard_update_lock);
}

void window_device_clipboard_destroy(window_device*windowdev){
	void*data;
	if(unlikely(!windowdev))return;
	(void)mutex_lock_uninterruptible(&windowdev->clipboard_update_lock);
	(void)mutex_lock_uninterruptible(&windowdev->clipboard_lock);
	data=windowdev->clipboard_data;
	windowdev->clipboard_data=NULL;
	windowdev->clipboard_length=0;
	windowdev->clipboard_owner=NULL;
	windowdev->clipboard_format=WINDOW_CLIPBOARD_FORMAT_NONE;
	windowdev->clipboard_owner_window_id=WINDOW_UAPI_ID_AUTO;
	windowdev->clipboard_owner_pid=0;
	mutex_unlock(&windowdev->clipboard_lock);
	mutex_unlock(&windowdev->clipboard_update_lock);
	free(data);
}

static int window_clipboard_copy_from(
	mm_struct*mm,void*destination,uint64_t address,size_t size
){
	if(unlikely(!mm||!destination||!address))RET(EFAULT);
	if(unlikely(address>UINTPTR_MAX||(size&&size-1>UINTPTR_MAX-(uintptr_t)address)))RET(EFAULT);
	if(unlikely(mm_copy_from_user(mm,destination,(uintn_t)address,size)!=0))RET(EFAULT);
	return 0;
}

static int window_clipboard_copy_to(
	mm_struct*mm,uint64_t address,const void*source,size_t size
){
	if(unlikely(!mm||!source||!address))RET(EFAULT);
	if(unlikely(address>UINTPTR_MAX||(size&&size-1>UINTPTR_MAX-(uintptr_t)address)))RET(EFAULT);
	if(unlikely(mm_copy_to_user(mm,(uintn_t)address,source,size)!=0))RET(EFAULT);
	return 0;
}

static bool window_clipboard_reserved_zero(const uint64_t*reserved,size_t count){
	for(size_t index=0;index<count;index++)if(reserved[index])return false;
	return true;
}

static bool window_clipboard_user_range(uint64_t address,uint64_t length){
	if(!length)return !address;
	if(!address||address>UINTPTR_MAX)return false;
	return length-1<=UINTPTR_MAX-(uintptr_t)address;
}

static int window_clipboard_ioctl_set(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_clipboard_set request;
	void*data=NULL;
	int r;
	if((r=window_clipboard_copy_from(mm,&request,value,sizeof(request)))!=0)return r;
	if(request.version!=WINDOW_ABI_VERSION||request.flags||
		request.selection!=WINDOW_SELECTION_CLIPBOARD||request.format!=WINDOW_CLIPBOARD_FORMAT_UTF8||
		request.generation||
		!window_clipboard_reserved_zero(request.reserved,ARRAY_SIZE(request.reserved)))RET(EINVAL);
	if(request.length>WINDOW_CLIPBOARD_MAX_SIZE)RET(E2BIG);
	if(!window_clipboard_user_range(request.data,request.length))RET(EFAULT);
	if(request.length){
		if(unlikely(!(data=malloc((size_t)request.length))))RET(ENOMEM);
		if((r=window_clipboard_copy_from(mm,data,request.data,(size_t)request.length))!=0){
			free(data);
			return r;
		}
	}
	if((r=window_clipboard_validate_utf8(data,(size_t)request.length))==0)
		r=window_clipboard_replace(opened,data,(size_t)request.length,&request.generation);
	if(r)free(data);
	if(r)return r;
	return window_clipboard_copy_to(mm,value,&request,sizeof(request));
}

static int window_clipboard_ioctl_query(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_clipboard_status request;
	int r;
	if((r=window_clipboard_copy_from(mm,&request,value,sizeof(request)))!=0)return r;
	if(request.version!=WINDOW_ABI_VERSION||request.flags||
		request.selection!=WINDOW_SELECTION_CLIPBOARD||request.format||request.generation||
		request.length||request.owner_window_id||request.owner_pid||
		!window_clipboard_reserved_zero(request.reserved,ARRAY_SIZE(request.reserved)))RET(EINVAL);
	if((r=window_device_clipboard_query(opened,&request))!=0)return r;
	return window_clipboard_copy_to(mm,value,&request,sizeof(request));
}

static int window_clipboard_ioctl_read(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_clipboard_read request,response;
	void*data=NULL;
	int r,copy_result=0;
	if((r=window_clipboard_copy_from(mm,&request,value,sizeof(request)))!=0)return r;
	if(request.version!=WINDOW_ABI_VERSION||(request.flags&~WINDOW_CLIPBOARD_READ_TRUNCATE)||
		request.selection!=WINDOW_SELECTION_CLIPBOARD||request.format||request.length||request.copied||
		!window_clipboard_reserved_zero(request.reserved,ARRAY_SIZE(request.reserved)))RET(EINVAL);
	if(request.capacity>WINDOW_CLIPBOARD_MAX_SIZE)RET(E2BIG);
	if(!window_clipboard_user_range(request.data,request.capacity))RET(EFAULT);
	if(request.capacity&&unlikely(!(data=malloc((size_t)request.capacity))))RET(ENOMEM);
	r=window_device_clipboard_read_text(
		opened,request.generation,data,(size_t)request.capacity,
		(request.flags&WINDOW_CLIPBOARD_READ_TRUNCATE)!=0,&response
	);
	response.data=request.data;
	response.capacity=request.capacity;
	if(!r&&response.copied)
		copy_result=window_clipboard_copy_to(mm,request.data,data,(size_t)response.copied);
	free(data);
	if(!copy_result&&(r==0||r==ENOSPC||r==EAGAIN||r==ENODATA))
		copy_result=window_clipboard_copy_to(mm,value,&response,sizeof(response));
	if(copy_result)return copy_result;
	return r;
}

int window_device_clipboard_ioctl(
	window_file*opened,uint64_t action,uint64_t value,mm_struct*mm
){
	if(unlikely(!opened||!mm))RET(EBADF);
	switch(action){
		case WINDOW_IOC_CLIPBOARD_SET:return window_clipboard_ioctl_set(opened,value,mm);
		case WINDOW_IOC_CLIPBOARD_QUERY:return window_clipboard_ioctl_query(opened,value,mm);
		case WINDOW_IOC_CLIPBOARD_READ:return window_clipboard_ioctl_read(opened,value,mm);
		default:RET(ENOTTY);
	}
}
