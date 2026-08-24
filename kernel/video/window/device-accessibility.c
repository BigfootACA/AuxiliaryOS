/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Versioned per-output accessibility snapshots and action routing.
 */

#define TAG "window-accessibility"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<sys/window.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/video/window.h>
#include"device-private.h"

_Static_assert(sizeof(struct window_accessibility_node)==128,"window accessibility node ABI");
_Static_assert(sizeof(struct window_ioctl_accessibility_set)==64,"window accessibility set ABI");
_Static_assert(sizeof(struct window_ioctl_accessibility_owner)==48,"window accessibility owner ABI");
_Static_assert(sizeof(struct window_ioctl_accessibility_window)==64,"window accessibility window ABI");
_Static_assert(sizeof(struct window_ioctl_accessibility_read)==96,"window accessibility read ABI");
_Static_assert(sizeof(struct window_ioctl_accessibility_action)==64,"window accessibility action ABI");
_Static_assert(sizeof(struct window_event_accessibility)==96,"window accessibility event ABI");

#define WINDOW_ACCESSIBILITY_STATE_MASK UINT32_C(0x000001ff)
#define WINDOW_ACCESSIBILITY_ACTION_MASK \
	((UINT32_C(1)<<WINDOW_ACCESSIBILITY_ACTION_COUNT)-1U)

static int accessibility_copy_from(
	mm_struct*mm,void*destination,uint64_t address,size_t size
){
	if(unlikely(!mm||!destination||(!address&&size)))RET(EFAULT);
	if(unlikely(address>UINTPTR_MAX||(size&&size-1>UINTPTR_MAX-(uintptr_t)address)))RET(EFAULT);
	if(unlikely(mm_copy_from_user(mm,destination,(uintn_t)address,size)!=0))RET(EFAULT);
	return 0;
}

static int accessibility_copy_to(
	mm_struct*mm,uint64_t address,const void*source,size_t size
){
	if(unlikely(!mm||!source||(!address&&size)))RET(EFAULT);
	if(unlikely(address>UINTPTR_MAX||(size&&size-1>UINTPTR_MAX-(uintptr_t)address)))RET(EFAULT);
	if(unlikely(mm_copy_to_user(mm,(uintn_t)address,source,size)!=0))RET(EFAULT);
	return 0;
}

static bool accessibility_range(uint64_t address,uint64_t length){
	if(!length)return !address;
	if(!address||address>UINTPTR_MAX)return false;
	return length-1<=UINTPTR_MAX-(uintptr_t)address;
}

static bool accessibility_continuation(uint8_t byte){
	return (byte&UINT8_C(0xc0))==UINT8_C(0x80);
}

static int accessibility_validate_utf8(const char*text,size_t length){
	size_t offset=0;
	if(length&&!text)RET(EINVAL);
	while(offset<length){
		uint8_t first=(uint8_t)text[offset++];
		if(first<UINT8_C(0x80)){
			if(!first)RET(EILSEQ);
			continue;
		}
		if(first>=UINT8_C(0xc2)&&first<=UINT8_C(0xdf)){
			if(offset>=length||!accessibility_continuation((uint8_t)text[offset]))RET(EILSEQ);
			offset++;
			continue;
		}
		if(first>=UINT8_C(0xe0)&&first<=UINT8_C(0xef)){
			uint8_t second;
			if(length-offset<2)RET(EILSEQ);
			second=(uint8_t)text[offset++];
			if(!accessibility_continuation(second)||
				(first==UINT8_C(0xe0)&&second<UINT8_C(0xa0))||
				(first==UINT8_C(0xed)&&second>=UINT8_C(0xa0))||
				!accessibility_continuation((uint8_t)text[offset]))RET(EILSEQ);
			offset++;
			continue;
		}
		if(first>=UINT8_C(0xf0)&&first<=UINT8_C(0xf4)){
			uint8_t second;
			if(length-offset<3)RET(EILSEQ);
			second=(uint8_t)text[offset++];
			if(!accessibility_continuation(second)||
				(first==UINT8_C(0xf0)&&second<UINT8_C(0x90))||
				(first==UINT8_C(0xf4)&&second>=UINT8_C(0x90))||
				!accessibility_continuation((uint8_t)text[offset])||
				!accessibility_continuation((uint8_t)text[offset+1]))RET(EILSEQ);
			offset+=2;
			continue;
		}
		RET(EILSEQ);
	}
	return 0;
}

static uint64_t accessibility_next_generation(uint64_t generation){
	generation++;
	return generation?:1;
}

static bool accessibility_node_id_exists(
	const struct window_accessibility_node*nodes,size_t count,uint64_t id
){
	for(size_t index=0;index<count;index++)if(nodes[index].id==id)return true;
	return false;
}

static int accessibility_validate_nodes(
	const struct window_accessibility_node*nodes,size_t count,
	const char*text,size_t text_length
){
	if(count>WINDOW_ACCESSIBILITY_NODE_MAX||text_length>WINDOW_ACCESSIBILITY_TEXT_MAX)
		RET(E2BIG);
	if(count&&!nodes)RET(EFAULT);
	if(text_length&&!text)RET(EFAULT);
	if(accessibility_validate_utf8(text,text_length)!=0)return EILSEQ;
	size_t focused=0;
	for(size_t index=0;index<count;index++){
		const struct window_accessibility_node*node=&nodes[index];
		if(!node->id||node->role>=WINDOW_ACCESSIBILITY_ROLE_COUNT||
			node->state&~WINDOW_ACCESSIBILITY_STATE_MASK||
			node->actions&~WINDOW_ACCESSIBILITY_ACTION_MASK||
			node->flags&~WINDOW_ACCESSIBILITY_NODE_NUMERIC||
			accessibility_node_id_exists(nodes,index,node->id)){
			if(!node->id||node->role>=WINDOW_ACCESSIBILITY_ROLE_COUNT||
				node->state&~WINDOW_ACCESSIBILITY_STATE_MASK||
				node->actions&~WINDOW_ACCESSIBILITY_ACTION_MASK||
				node->flags&~WINDOW_ACCESSIBILITY_NODE_NUMERIC)RET(EINVAL);
			RET(EEXIST);
		}
		if(node->parent_id&&!accessibility_node_id_exists(nodes,count,node->parent_id))RET(ENOENT);
		if(node->name_offset>text_length||node->name_length>text_length-node->name_offset||
			node->value_offset>text_length||node->value_length>text_length-node->value_offset||
			node->description_offset>text_length||
			node->description_length>text_length-node->description_offset||
			node->reserved[0]||node->reserved[1])RET(EINVAL);
		if(node->flags&WINDOW_ACCESSIBILITY_NODE_NUMERIC){
			if(node->value_minimum>node->value_maximum||
				node->value_now<node->value_minimum||
				node->value_now>node->value_maximum||node->value_step<=0)RET(ERANGE);
		}else if(node->value_now||node->value_minimum||node->value_maximum||node->value_step)
			RET(EINVAL);
		if((node->state&WINDOW_ACCESSIBILITY_STATE_FOCUSED)&&
			(!(node->actions&WINDOW_ACCESSIBILITY_ACTION_BIT(WINDOW_ACCESSIBILITY_ACTION_FOCUS))||
			(node->state&(WINDOW_ACCESSIBILITY_STATE_DISABLED|WINDOW_ACCESSIBILITY_STATE_HIDDEN))))RET(EINVAL);
		if(node->state&WINDOW_ACCESSIBILITY_STATE_FOCUSED&&++focused>1)RET(EINVAL);
		if((node->name_length&&memchr(text+node->name_offset,0,node->name_length))||
			(node->value_length&&memchr(text+node->value_offset,0,node->value_length))||
			(node->description_length&&memchr(
				text+node->description_offset,0,node->description_length
			)))RET(EILSEQ);
	}
	for(size_t index=0;index<count;index++){
		uint64_t parent=nodes[index].parent_id;
		for(size_t depth=0;parent;depth++){
			if(depth>=count||parent==nodes[index].id)RET(ELOOP);
			for(size_t parent_index=0;parent_index<count;parent_index++)
				if(nodes[parent_index].id==parent){
					parent=nodes[parent_index].parent_id;
					break;
				}
		}
	}
	return 0;
}

static bool accessibility_owner_locked(window_file*opened){
	window_device*windowdev=opened?opened->device:NULL;
	return windowdev&&windowdev->accessibility_owner==opened&&
		opened->accessibility_owner&&opened->listed&&!opened->closing&&!opened->closed;
}

static void accessibility_emit(
	window_file*target,uint32_t change,uint64_t snapshot_generation,
	uint64_t node_id,uint32_t action,int64_t value
){
	window_device*windowdev=target?target->device:NULL;
	window_file*owner=NULL;
	struct window_event event={0};
	uintn_t flags;
	if(!windowdev||!target)return;
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	windowdev->accessibility_generation=accessibility_next_generation(
		windowdev->accessibility_generation
	);
	event.version=WINDOW_ABI_VERSION;
	event.type=WINDOW_EVENT_ACCESSIBILITY_CHANGED;
	event.flags=WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET;
	event.window_id=target->window_id;
	event.accessibility=(struct window_event_accessibility){
		.generation=windowdev->accessibility_generation,
		.snapshot_generation=snapshot_generation,
		.node_id=node_id,
		.value=value,
		.action=action,
		.change=change,
		.node_count=target->accessibility_node_count,
		.text_length=target->accessibility_text_length,
	};
	if(accessibility_owner_locked(windowdev->accessibility_owner)&&
		window_file_event_get_locked(windowdev->accessibility_owner))owner=windowdev->accessibility_owner;
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
	if(owner){
		window_file_queue_event_data(owner,&event);
		window_file_event_put(owner);
	}
}

void window_device_accessibility_destroy(window_file*opened,bool notify){
	struct window_accessibility_node*nodes;
	char*text;
	uint64_t generation;
	if(!opened)return;
	nodes=opened->accessibility_nodes;
	text=opened->accessibility_text;
	if(!nodes&&!text)return;
	generation=opened->accessibility_snapshot_generation;
	opened->accessibility_nodes=NULL;
	opened->accessibility_text=NULL;
	opened->accessibility_node_count=0;
	opened->accessibility_text_length=0;
	opened->accessibility_snapshot_generation=0;
	free(nodes);
	free(text);
	if(notify)accessibility_emit(opened,WINDOW_ACCESSIBILITY_CHANGE_REMOVED,generation,0,0,0);
}

void window_device_accessibility_release_owner(window_file*opened){
	window_device*windowdev=opened?opened->device:NULL;
	uintn_t flags;
	if(!windowdev)return;
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	if(windowdev->accessibility_owner==opened)windowdev->accessibility_owner=NULL;
	opened->accessibility_owner=false;
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
}

static int accessibility_set(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_accessibility_set request;
	struct window_accessibility_node*nodes=NULL;
	char*text=NULL;
	uint64_t snapshot_generation;
	int r;
	if((r=accessibility_copy_from(mm,&request,value,sizeof(request)))!=0)return r;
	if(!opened->win)RET(ENODEV);
	if(request.version!=WINDOW_ABI_VERSION||request.flags||request.reserved[0]||request.reserved[1]||
		request.node_count>WINDOW_ACCESSIBILITY_NODE_MAX||request.text_length>WINDOW_ACCESSIBILITY_TEXT_MAX||
		request.generation)RET(EINVAL);
	if(!accessibility_range(request.nodes,(uint64_t)request.node_count*sizeof(*nodes))||
		!accessibility_range(request.text,request.text_length))RET(EFAULT);
	if(request.node_count){
		if(unlikely(!(nodes=malloc((size_t)request.node_count*sizeof(*nodes)))))RET(ENOMEM);
		if((r=accessibility_copy_from(
			mm,nodes,request.nodes,(size_t)request.node_count*sizeof(*nodes)
		))!=0)goto out;
	}
	if(request.text_length){
		if(unlikely(!(text=malloc((size_t)request.text_length)))){r=ENOMEM;goto out;}
		if((r=accessibility_copy_from(mm,text,request.text,request.text_length))!=0)goto out;
	}
	if((r=accessibility_validate_nodes(
		nodes,request.node_count,text,request.text_length
	))!=0)goto out;
	snapshot_generation=accessibility_next_generation(opened->accessibility_snapshot_generation);
	free(opened->accessibility_nodes);
	free(opened->accessibility_text);
	opened->accessibility_nodes=nodes;
	opened->accessibility_text=text;
	opened->accessibility_node_count=request.node_count;
	opened->accessibility_text_length=request.text_length;
	opened->accessibility_snapshot_generation=snapshot_generation;
	nodes=NULL,text=NULL;
	request.version=WINDOW_ABI_VERSION;
	request.generation=snapshot_generation;
	accessibility_emit(
		opened,WINDOW_ACCESSIBILITY_CHANGE_UPDATED,snapshot_generation,0,0,0
	);
	r=accessibility_copy_to(mm,value,&request,sizeof(request));
out:
	free(nodes);
	free(text);
	return r;
}

static void accessibility_owner_status(
	window_file*opened,struct window_ioctl_accessibility_owner*status
){
	window_device*windowdev=opened->device;
	uintn_t flags;
	memzero(status,sizeof(*status));
	status->version=WINDOW_ABI_VERSION;
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	if(accessibility_owner_locked(opened))status->flags=WINDOW_ACCESSIBILITY_OWNER_CLAIMED;
	status->generation=windowdev->accessibility_generation;
	for(window_file*entry=windowdev->files;entry;entry=entry->next)
		if(entry->has_window&&!entry->closing)status->window_count++;
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
}

static int accessibility_claim(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_accessibility_owner request;
	window_device*windowdev=opened->device;
	uintn_t flags;
	int r;
	if((r=accessibility_copy_from(mm,&request,value,sizeof(request)))!=0)return r;
	if(request.version!=WINDOW_ABI_VERSION||request.flags||request.generation||request.window_count||
		request.reserved[0]||request.reserved[1]||request.reserved[2])RET(EINVAL);
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	if(windowdev->accessibility_owner&&windowdev->accessibility_owner!=opened)r=EBUSY;
	else{
		windowdev->accessibility_owner=opened;
		opened->accessibility_owner=true;
		r=0;
	}
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
	if(r)return r;
	accessibility_owner_status(opened,&request);
	return accessibility_copy_to(mm,value,&request,sizeof(request));
}

static int accessibility_release(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_accessibility_owner request;
	int r;
	if((r=accessibility_copy_from(mm,&request,value,sizeof(request)))!=0)return r;
	if(request.version!=WINDOW_ABI_VERSION||request.flags||request.generation||request.window_count||
		request.reserved[0]||request.reserved[1]||request.reserved[2])RET(EINVAL);
	if(!accessibility_owner_locked(opened))RET(EPERM);
	window_device_accessibility_release_owner(opened);
	return 0;
}

static int accessibility_status(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_accessibility_owner status;
	uintn_t flags;
	if(!opened||!opened->device)RET(EBADF);
	flags=spinlock_lock_irqsave(&opened->device->files_lock);
	if(!accessibility_owner_locked(opened)){
		spinlock_unlock_irqrestore(&opened->device->files_lock,flags);
		RET(EPERM);
	}
	spinlock_unlock_irqrestore(&opened->device->files_lock,flags);
	accessibility_owner_status(opened,&status);
	return accessibility_copy_to(mm,value,&status,sizeof(status));
}

static int accessibility_find_target(
	window_file*opened,uint32_t id,uint32_t index,uint64_t generation,
	bool by_id,window_file**result,uint32_t*actual_index
){
	window_device*windowdev=opened->device;
	window_file*target=NULL;
	uint32_t current=0;
	uintn_t flags;
	int r=0;
	if(result)*result=NULL;
	if(actual_index)*actual_index=0;
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	if(!accessibility_owner_locked(opened))r=EPERM;
	else if(generation&&generation!=windowdev->accessibility_generation)r=EAGAIN;
	else for(window_file*entry=windowdev->files;entry;entry=entry->next){
		if(!entry->has_window||entry->closing)continue;
		if((by_id&&entry->window_id==id)||(!by_id&&current==index)){target=entry;break;}
		current++;
	}
	if(!r&&!target)r=ENOENT;
	if(!r&&!window_file_event_get_locked(target))r=ENOENT,target=NULL;
	if(actual_index)*actual_index=current;
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
	if(r)return r;
	*result=target;
	return 0;
}

static int accessibility_window(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_accessibility_window request;
	window_file*target=NULL;
	uint32_t index=0;
	int r;
	if((r=accessibility_copy_from(mm,&request,value,sizeof(request)))!=0)return r;
	if(request.version!=WINDOW_ABI_VERSION||request.flags&~WINDOW_ACCESSIBILITY_QUERY_BY_ID||
		request.reserved0||request.reserved1)RET(EINVAL);
	if((r=accessibility_find_target(
		opened,request.id,request.index,request.generation,
		(request.flags&WINDOW_ACCESSIBILITY_QUERY_BY_ID)!=0,&target,&index
	))!=0)return r;
	if((r=mutex_lock(&target->control_lock))==0){
		request.version=WINDOW_ABI_VERSION;
		request.index=index;
		request.id=target->window_id;
		request.owner_pid=target->owner_pid;
		request.generation=target->device->accessibility_generation;
		request.snapshot_generation=target->accessibility_snapshot_generation;
		request.node_count=target->accessibility_node_count;
		request.text_length=target->accessibility_text_length;
		mutex_unlock(&target->control_lock);
	}
	window_file_event_put(target);
	if(r)return r;
	return accessibility_copy_to(mm,value,&request,sizeof(request));
}

static int accessibility_read(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_accessibility_read request;
	window_file*target=NULL;
	uint32_t index=0;
	bool by_id;
	uint64_t requested_generation;
	int r,copy_result=0;
	if((r=accessibility_copy_from(mm,&request,value,sizeof(request)))!=0)return r;
	if(request.version!=WINDOW_ABI_VERSION||request.flags&~WINDOW_ACCESSIBILITY_QUERY_BY_ID||
		!request.generation||request.reserved[0]||request.reserved[1]||request.reserved[2])RET(EINVAL);
	if(request.node_capacity>WINDOW_ACCESSIBILITY_NODE_MAX||
		request.text_capacity>WINDOW_ACCESSIBILITY_TEXT_MAX)RET(E2BIG);
	if(!accessibility_range(
		request.nodes,request.node_capacity*sizeof(struct window_accessibility_node)
	)||!accessibility_range(request.text,request.text_capacity))RET(EFAULT);
	requested_generation=request.generation;
	by_id=(request.flags&WINDOW_ACCESSIBILITY_QUERY_BY_ID)!=0;
	if((r=accessibility_find_target(opened,request.id,0,0,by_id,&target,&index))!=0)return r;
	if((r=mutex_lock(&target->control_lock))==0){
		request.id=target->window_id;
		request.node_count=target->accessibility_node_count;
		request.text_length=target->accessibility_text_length;
		request.generation=target->accessibility_snapshot_generation;
		if(requested_generation!=target->accessibility_snapshot_generation)r=EAGAIN;
		else if(request.node_capacity<request.node_count||request.text_capacity<request.text_length)r=ENOSPC;
		else{
			if(request.node_count)copy_result=accessibility_copy_to(
				mm,request.nodes,target->accessibility_nodes,
				request.node_count*sizeof(*target->accessibility_nodes)
			);
			if(!copy_result&&request.text_length)copy_result=accessibility_copy_to(
				mm,request.text,target->accessibility_text,request.text_length
			);
			if(copy_result)r=copy_result;
		}
		mutex_unlock(&target->control_lock);
	}
	window_file_event_put(target);
	if(r!=ENOSPC&&r!=EAGAIN)return r;
	if(copy_result)return copy_result;
	copy_result=accessibility_copy_to(mm,value,&request,sizeof(request));
	return copy_result?:r;
}

static int accessibility_action(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_accessibility_action request;
	window_file*target=NULL;
	const struct window_accessibility_node*node=NULL;
	struct window_event event={0};
	int r;
	if((r=accessibility_copy_from(mm,&request,value,sizeof(request)))!=0)return r;
	if(request.version!=WINDOW_ABI_VERSION||request.flags||request.action>=WINDOW_ACCESSIBILITY_ACTION_COUNT||
		!request.generation||!request.node_id||request.reserved[0]||request.reserved[1])RET(EINVAL);
	if((r=accessibility_find_target(opened,request.id,0,0,true,&target,NULL))!=0)return r;
	if((r=mutex_lock(&target->control_lock))==0){
		if(request.generation!=target->accessibility_snapshot_generation)r=EAGAIN;
		else{
			for(size_t index=0;index<target->accessibility_node_count;index++)
				if(target->accessibility_nodes[index].id==request.node_id){node=&target->accessibility_nodes[index];break;}
			if(!node)r=ENOENT;
			else if(!(node->actions&WINDOW_ACCESSIBILITY_ACTION_BIT(request.action)))r=ENOTSUP;
			else if(request.action>=WINDOW_ACCESSIBILITY_ACTION_INCREMENT&&
				!(node->flags&WINDOW_ACCESSIBILITY_NODE_NUMERIC))r=ENOTSUP;
			else if(node->state&(WINDOW_ACCESSIBILITY_STATE_DISABLED|WINDOW_ACCESSIBILITY_STATE_HIDDEN))r=EACCES;
			else{
				event=(struct window_event){
					.version=WINDOW_ABI_VERSION,
					.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
					.flags=WINDOW_EVENT_HAS_TARGET,
					.window_id=target->window_id,
					.cookie=request.cookie,
					.accessibility={
						.generation=target->device->accessibility_generation,
						.snapshot_generation=request.generation,
						.node_id=request.node_id,
						.value=request.value,
						.action=request.action,
						.change=WINDOW_ACCESSIBILITY_CHANGE_UPDATED,
					},
				};
			}
		}
		mutex_unlock(&target->control_lock);
	}
	if(!r)window_file_queue_event_data(target,&event);
	window_file_event_put(target);
	return r;
}

int window_device_accessibility_ioctl(
	window_file*opened,uint64_t action,uint64_t value,mm_struct*mm
){
	if(unlikely(!opened||!mm))RET(EBADF);
	switch(action){
		case WINDOW_IOC_ACCESSIBILITY_SET:return accessibility_set(opened,value,mm);
		case WINDOW_IOC_ACCESSIBILITY_CLAIM:return accessibility_claim(opened,value,mm);
		case WINDOW_IOC_ACCESSIBILITY_RELEASE:return accessibility_release(opened,value,mm);
		case WINDOW_IOC_ACCESSIBILITY_STATUS:return accessibility_status(opened,value,mm);
		case WINDOW_IOC_ACCESSIBILITY_WINDOW:return accessibility_window(opened,value,mm);
		case WINDOW_IOC_ACCESSIBILITY_READ:return accessibility_read(opened,value,mm);
		case WINDOW_IOC_ACCESSIBILITY_ACTION:return accessibility_action(opened,value,mm);
		default:RET(ENOTTY);
	}
}
