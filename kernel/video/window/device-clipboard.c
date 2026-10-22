/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Per-output bounded UTF-8 clipboard storage and notification:
 *
 *   ClipboardSet {text}        {generation}: text a blob, or SHM for one
 *                              larger than a message holds
 *   ClipboardQuery             {generation, length, format, owned,
 *                              ownerWindow, ownerPid}
 *   ClipboardRead {text, generation?, truncate?}
 *                              {generation, length, format, copied}: into
 *                              text, a writable SHM value
 *
 * Every client hears the clipboard change, as a global event.
 */

#define TAG "window-clipboard"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/window.h>
#include"device-private.h"

_Static_assert(sizeof(struct window_event_clipboard)==96,"window clipboard event layout");

typedef struct window_clipboard_targets{
	window_client**clients;
	size_t count;
}window_clipboard_targets;

static void window_clipboard_targets_release(window_clipboard_targets*targets){
	if(unlikely(!targets))return;
	for(size_t index=0;index<targets->count;index++)window_client_put(targets->clients[index]);
	free(targets->clients);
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
	capacity=windowdev->client_count;
	if(unlikely(capacity>SIZE_MAX/sizeof(*targets->clients))){
		mutex_unlock(&windowdev->lock);
		RET(EOVERFLOW);
	}
	if(capacity&&unlikely(!(targets->clients=malloc(capacity*sizeof(*targets->clients))))){
		mutex_unlock(&windowdev->lock);
		RET(ENOMEM);
	}
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	for(window_client*client=windowdev->clients;client;client=client->next){
		if(!window_client_get_locked(client))continue;
		if(unlikely(targets->count==capacity)){
			window_client_put(client);
			r=EOVERFLOW;
			break;
		}
		targets->clients[targets->count++]=client;
	}
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	mutex_unlock(&windowdev->lock);
	if(r){
		window_clipboard_targets_release(targets);
		return r;
	}
	return 0;
}

static void window_clipboard_targets_emit(
	window_clipboard_targets*targets,const struct window_event*event,
	window_client*owner
){
	if(unlikely(!targets||!event))return;
	for(size_t index=0;index<targets->count;index++){
		struct window_event delivered=*event;
		if(targets->clients[index]!=owner){
			delivered.flags&=~WINDOW_EVENT_HAS_TARGET;
			delivered.window_id=WINDOW_UAPI_ID_AUTO;
		}
		window_client_queue_event_data(targets->clients[index],&delivered);
		window_client_put(targets->clients[index]);
	}
	free(targets->clients);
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
	window_client*client,void*data,size_t length,uint64_t*generation
){
	window_device*windowdev=client?client->device:NULL;
	window_clipboard_targets targets;
	struct window_event event;
	void*old_data;
	window_client*owner;
	int r;
	if(unlikely(!windowdev||client->closing||client->closed))RET(EBADF);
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
	windowdev->clipboard_owner=client;
	windowdev->clipboard_format=WINDOW_CLIPBOARD_FORMAT_UTF8;
	windowdev->clipboard_owner_window_id=client->window_id;
	windowdev->clipboard_owner_pid=client->owner_pid;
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

static int window_clipboard_set(
	window_client*client,const void*text,size_t length,uint64_t*generation
){
	void*data=NULL;
	int r;
	if(unlikely(!client))RET(EINVAL);
	if(unlikely(length>WINDOW_CLIPBOARD_MAX_SIZE))RET(E2BIG);
	if((r=window_clipboard_validate_utf8(text,length))!=0)return r;
	if(length){
		if(unlikely(!(data=malloc(length))))RET(ENOMEM);
		memcpy(data,text,length);
	}
	r=window_clipboard_replace(client,data,length,generation);
	if(r)free(data);
	return r;
}

int window_device_clipboard_set_text(window_client*client,const void*text,size_t length){
	return window_clipboard_set(client,text,length,NULL);
}

void window_device_clipboard_release_owner(window_client*client){
	window_device*windowdev=client?client->device:NULL;
	window_clipboard_targets targets={0};
	struct window_event event;
	void*old_data;
	bool captured=false;
	if(unlikely(!windowdev))return;
	(void)mutex_lock_uninterruptible(&windowdev->clipboard_update_lock);
	(void)mutex_lock_uninterruptible(&windowdev->clipboard_lock);
	if(windowdev->clipboard_owner!=client){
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

int window_method_clipboard_set(window_request*request){
	shmem_kmapping*mapping=NULL;
	const void*text=NULL;
	void*shared;
	uint64_t generation=0;
	size_t length=0;
	int r;
	/* A blob as most text fits; shared memory for what a message cannot hold. */
	if((r=window_arg_blob(request,"text",&text,&length))==EINVAL){
		if((r=window_arg_shm(request,"text",false,&mapping,&shared,&length))==0)text=shared;
	}
	if(r)return window_arg_require(r);
	r=window_clipboard_set(request->client,text,length,&generation);
	window_arg_shm_release(mapping);
	if(!r)window_reply_uint(request,"generation",generation);
	return r;
}

static void window_clipboard_state_locked(window_device*windowdev,window_clipboard_state*state){
	*state=(window_clipboard_state){
		.generation=windowdev->clipboard_generation,
		.length=windowdev->clipboard_length,
		.format=windowdev->clipboard_format,
		.owner_window_id=WINDOW_UAPI_ID_AUTO,
	};
	if(windowdev->clipboard_owner){
		state->owned=true;
		state->owner_window_id=windowdev->clipboard_owner_window_id;
		state->owner_pid=windowdev->clipboard_owner_pid;
	}
}

int window_device_clipboard_query(window_device*windowdev,window_clipboard_state*state){
	int r;
	if(unlikely(!windowdev||!state))RET(EINVAL);
	if((r=mutex_lock(&windowdev->clipboard_lock))!=0)return r;
	window_clipboard_state_locked(windowdev,state);
	mutex_unlock(&windowdev->clipboard_lock);
	return 0;
}

int window_device_clipboard_read_text(
	window_device*windowdev,uint64_t generation,void*text,size_t capacity,bool truncate,
	window_clipboard_state*state
){
	int r;
	if(unlikely(!windowdev||!state||(capacity&&!text)))RET(EINVAL);
	if((r=mutex_lock(&windowdev->clipboard_lock))!=0)return r;
	window_clipboard_state_locked(windowdev,state);
	if(!windowdev->clipboard_owner)r=ENODATA;
	else if(generation&&generation!=windowdev->clipboard_generation)r=EAGAIN;
	else if(!capacity)r=0;
	else if(capacity<windowdev->clipboard_length&&!truncate)r=ENOSPC;
	else{
		state->copied=MIN(capacity,windowdev->clipboard_length);
		if(state->copied)memcpy(text,windowdev->clipboard_data,state->copied);
	}
	mutex_unlock(&windowdev->clipboard_lock);
	return r;
}

static void window_clipboard_reply_state(window_request*request,const window_clipboard_state*state){
	window_reply_uint(request,"generation",state->generation);
	window_reply_uint(request,"length",state->length);
	window_reply_uint(request,"format",state->format);
}

int window_method_clipboard_query(window_request*request){
	window_clipboard_state state;
	int r;
	if((r=window_device_clipboard_query(request->device,&state))!=0)return r;
	window_clipboard_reply_state(request,&state);
	window_reply_bool(request,"owned",state.owned);
	window_reply_uint(request,"ownerWindow",state.owner_window_id);
	window_reply_int(request,"ownerPid",state.owner_pid);
	return 0;
}

int window_method_clipboard_read(window_request*request){
	window_clipboard_state state;
	shmem_kmapping*mapping=NULL;
	uint64_t generation=0;
	void*text=NULL;
	size_t capacity=0;
	bool truncate=false;
	int r;
	if((r=window_arg_uint(request,"generation",UINT64_MAX,&generation))&&r!=ENOENT)return r;
	if((r=window_arg_bool(request,"truncate",&truncate))&&r!=ENOENT)return r;
	/* Without text, only how long the selection is. */
	if((r=window_arg_shm(request,"text",true,&mapping,&text,&capacity))&&r!=ENOENT)return r;
	r=window_device_clipboard_read_text(request->device,generation,text,capacity,truncate,&state);
	window_arg_shm_release(mapping);
	/* What the caller needs to try again comes with a failure too. */
	if(!r||r==ENOSPC||r==EAGAIN||r==ENODATA){
		window_clipboard_reply_state(request,&state);
		window_reply_uint(request,"copied",state.copied);
	}
	return r;
}
