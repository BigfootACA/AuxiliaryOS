/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Versioned per-output accessibility snapshots and action routing:
 *
 *   AccessibilitySet {nodes?, text?}
 *                              {generation}: the window's tree, nodes a blob
 *                              of struct window_accessibility_node, text the
 *                              UTF-8 they point into
 *   AccessibilityClaim, AccessibilityStatus
 *                              {claimed, generation, windows}
 *   AccessibilityRelease
 *   AccessibilityWindow {id? | index?, generation?}
 *                              {index, id, pid, generation, snapshotGeneration,
 *                              nodes, textLength}
 *   AccessibilityRead {id? | index?, generation, nodes?, text?}
 *                              {id, generation, nodeCount, textLength}: the
 *                              tree into nodes and text, writable SHM values
 *   AccessibilityAction {id, generation, node, action, value?, cookie?}
 *
 * The owner, one client at a time, reads every window's tree and asks them
 * for actions, which the window's client hears as events. While the lock screen
 * is up only its own windows are there for the owner; the others are ENOENT.
 */

#define TAG "window-accessibility"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<sys/window.h>
#include<kernel/core/spinlock.h>
#include<kernel/ns/capable.h>
#include<kernel/video/window.h>
#include"device-private.h"
#include"window-private.h"

_Static_assert(sizeof(struct window_accessibility_node)==128,"window accessibility node layout");
_Static_assert(sizeof(struct window_event_accessibility)==96,"window accessibility event layout");

#define WINDOW_ACCESSIBILITY_STATE_MASK UINT32_C(0x000003ff)
#define WINDOW_ACCESSIBILITY_ACTION_MASK \
	((UINT32_C(1)<<WINDOW_ACCESSIBILITY_ACTION_COUNT)-1U)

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

static bool accessibility_owner_locked(window_client*client){
	window_device*windowdev=client?client->device:NULL;
	return windowdev&&windowdev->accessibility_owner==client&&
		client->accessibility_owner&&client->listed&&!client->closing&&!client->closed;
}

static bool accessibility_privileged(window_client*client,const ipcbus_kcall*call){
	return client&&call&&(
		ipcbus_kcall_role(call)==AUX_ROLE_ACCESSIBILITY||
		ipcbus_kcall_full_admin(call,NS_CAP_SYS_ADMIN)
	);
}

static bool accessibility_target_allowed(window_client*owner,window_client*target,
	const ipcbus_kcall*call){
	return owner&&target&&(accessibility_privileged(owner,call)||
		(owner->owner_pid&&owner->owner_pid==target->owner_pid&&
		owner->owner_uid==target->owner_uid));
}

static bool accessibility_owner_live_locked(window_client*owner,const ipcbus_kcall*call){
	window_device*windowdev=owner?owner->device:NULL;
	if(!accessibility_owner_locked(owner))return false;
	if(accessibility_privileged(owner,call))return true;
	windowdev->accessibility_owner=NULL;
	owner->accessibility_owner=false;
	return false;
}

/* The role gives the title its meaning: an application's window of that name locks nothing. */
static bool accessibility_lock_screen(const window_client*client){
	return client->has_window&&!client->closing&&client->win&&client->win->visible&&
		client->role==WINDOW_ROLE_SHELL&&!strcmp(client->title,"Lock Screen");
}

/* Whether a lock screen covers the window, visible or not, and with it what its tree says. */
static bool accessibility_behind_lock_locked(const window_client*target){
	if(accessibility_lock_screen(target))return false;
	for(const window_client*entry=target->device->clients;entry;entry=entry->next)
		if(accessibility_lock_screen(entry))return true;
	return false;
}

static void accessibility_emit(
	window_client*target,uint32_t change,uint64_t snapshot_generation,
	uint64_t node_id,uint32_t action,int64_t value
){
	window_device*windowdev=target?target->device:NULL;
	window_client*owner=NULL;
	struct window_event event={0};
	uintn_t flags;
	if(!windowdev||!target)return;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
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
		(change==WINDOW_ACCESSIBILITY_CHANGE_REMOVED||!accessibility_behind_lock_locked(target))&&
		window_client_get_locked(windowdev->accessibility_owner))owner=windowdev->accessibility_owner;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(owner){
		window_client_queue_event_data(owner,&event);
		window_client_put(owner);
	}
}

void window_device_accessibility_destroy(window_client*client,bool notify){
	struct window_accessibility_node*nodes;
	char*text;
	uint64_t generation;
	if(!client)return;
	nodes=client->accessibility_nodes;
	text=client->accessibility_text;
	if(!nodes&&!text)return;
	generation=client->accessibility_snapshot_generation;
	client->accessibility_nodes=NULL;
	client->accessibility_text=NULL;
	client->accessibility_node_count=0;
	client->accessibility_text_length=0;
	client->accessibility_snapshot_generation=0;
	free(nodes);
	free(text);
	if(notify)accessibility_emit(client,WINDOW_ACCESSIBILITY_CHANGE_REMOVED,generation,0,0,0);
}

void window_device_accessibility_release_owner(window_client*client){
	window_device*windowdev=client?client->device:NULL;
	uintn_t flags;
	if(!windowdev)return;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	if(windowdev->accessibility_owner==client)windowdev->accessibility_owner=NULL;
	client->accessibility_owner=false;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
}

int window_method_accessibility_set(window_request*request){
	window_client*client=request->client;
	struct window_accessibility_node*nodes=NULL;
	const void*source_nodes=NULL,*source_text=NULL;
	size_t node_bytes=0,text_length=0,node_count;
	char*text=NULL;
	uint64_t snapshot_generation;
	int r;
	if((r=window_arg_blob(request,"nodes",&source_nodes,&node_bytes))&&r!=ENOENT)return r;
	if((r=window_arg_blob(request,"text",&source_text,&text_length))&&r!=ENOENT)return r;
	if(!client->win)RET(ENODEV);
	if(node_bytes%sizeof(*nodes))RET(EINVAL);
	node_count=node_bytes/sizeof(*nodes);
	if(node_count>WINDOW_ACCESSIBILITY_NODE_MAX||text_length>WINDOW_ACCESSIBILITY_TEXT_MAX)RET(E2BIG);
	/* Kept past the call, and read aligned: copies of what came. */
	if(node_count){
		if(unlikely(!(nodes=malloc(node_bytes))))RET(ENOMEM);
		memcpy(nodes,source_nodes,node_bytes);
	}
	if(text_length){
		if(unlikely(!(text=malloc(text_length)))){r=ENOMEM;goto out;}
		memcpy(text,source_text,text_length);
	}
	if((r=accessibility_validate_nodes(nodes,node_count,text,text_length))!=0)goto out;
	snapshot_generation=accessibility_next_generation(client->accessibility_snapshot_generation);
	free(client->accessibility_nodes);
	free(client->accessibility_text);
	client->accessibility_nodes=nodes;
	client->accessibility_text=text;
	client->accessibility_node_count=node_count;
	client->accessibility_text_length=text_length;
	client->accessibility_snapshot_generation=snapshot_generation;
	nodes=NULL,text=NULL;
	accessibility_emit(client,WINDOW_ACCESSIBILITY_CHANGE_UPDATED,snapshot_generation,0,0,0);
	window_reply_uint(request,"generation",snapshot_generation);
out:
	free(nodes);
	free(text);
	return r;
}

static void accessibility_reply_owner(window_request*request){
	window_device*windowdev=request->device;
	uint64_t generation;
	uint32_t windows=0;
	uintn_t flags;
	bool claimed;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	claimed=accessibility_owner_locked(request->client);
	generation=windowdev->accessibility_generation;
	for(window_client*entry=windowdev->clients;entry;entry=entry->next)
		if(entry->has_window&&!entry->closing)windows++;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	window_reply_bool(request,"claimed",claimed);
	window_reply_uint(request,"generation",generation);
	window_reply_uint(request,"windows",windows);
}

int window_method_accessibility_claim(window_request*request){
	window_client*client=request->client;
	window_device*windowdev=client->device;
	uintn_t flags;
	int r;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	if(!accessibility_privileged(client,request->call))r=EPERM;
	else if(windowdev->accessibility_owner&&windowdev->accessibility_owner!=client)r=EBUSY;
	else{
		windowdev->accessibility_owner=client;
		client->accessibility_owner=true;
		r=0;
	}
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(r)return r;
	accessibility_reply_owner(request);
	return 0;
}

int window_method_accessibility_release(window_request*request){
	window_device*windowdev=request->device;
	uintn_t flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	bool owner=accessibility_owner_live_locked(request->client,request->call);
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(!owner)RET(EPERM);
	window_device_accessibility_release_owner(request->client);
	return 0;
}

int window_method_accessibility_status(window_request*request){
	window_device*windowdev=request->device;
	uintn_t flags;
	bool owner;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	owner=accessibility_owner_live_locked(request->client,request->call);
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(!owner)RET(EPERM);
	accessibility_reply_owner(request);
	return 0;
}

/* A window of the scene, held, by its id or its place, for the owner, while the generation holds. */
static int accessibility_find_target(
	window_client*owner,uint32_t key,uint64_t generation,
	bool by_id,const ipcbus_kcall*call,window_client**result,uint32_t*actual_index
){
	window_device*windowdev=owner->device;
	window_client*target=NULL;
	uint32_t current=0;
	uintn_t flags;
	int r=0;
	*result=NULL;
	if(actual_index)*actual_index=0;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	if(!accessibility_owner_live_locked(owner,call))r=EPERM;
	else if(generation&&generation!=windowdev->accessibility_generation)r=EAGAIN;
	else for(window_client*entry=windowdev->clients;entry;entry=entry->next){
		if(!entry->has_window||entry->closing)continue;
		if(by_id?entry->window_id==key:current==key){target=entry;break;}
		current++;
	}
	if(!r&&!target)r=ENOENT;
	if(!r&&accessibility_behind_lock_locked(target))r=ENOENT;
	if(!r&&!accessibility_target_allowed(owner,target,call))r=EPERM;
	if(!r&&!window_client_get_locked(target))r=ENOENT,target=NULL;
	if(actual_index)*actual_index=current;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(r)return r;
	*result=target;
	return 0;
}

/* The window a request names by id, or by index when it has none. */
static int accessibility_find_named(
	window_request*request,uint64_t generation,window_client**result,uint32_t*actual_index
){
	uint32_t key;
	int r;
	if((r=window_arg_u32(request,"id",&key))==0)
		return accessibility_find_target(request->client,key,generation,true,request->call,result,actual_index);
	if(r!=ENOENT)return r;
	if((r=window_arg_require(window_arg_u32(request,"index",&key))))return r;
	return accessibility_find_target(request->client,key,generation,false,request->call,result,actual_index);
}

/* Lock a window another client owns; the owner's own is locked already. */
static int accessibility_lock(window_request*request,window_client*target,bool*locked){
	int r;
	*locked=false;
	if(target==request->client)return 0;
	if((r=mutex_lock(&target->control_lock))!=0)return r;
	*locked=true;
	return 0;
}

int window_method_accessibility_window(window_request*request){
	window_client*target=NULL;
	uint64_t generation=0;
	uint32_t index=0;
	bool locked;
	int r;
	if((r=window_arg_uint(request,"generation",UINT64_MAX,&generation))&&r!=ENOENT)return r;
	if((r=accessibility_find_named(request,generation,&target,&index))!=0)return r;
	if((r=accessibility_lock(request,target,&locked))==0){
		window_reply_uint(request,"index",index);
		window_reply_uint(request,"id",target->window_id);
		window_reply_int(request,"pid",target->owner_pid);
		window_reply_uint(request,"generation",target->device->accessibility_generation);
		window_reply_uint(request,"snapshotGeneration",target->accessibility_snapshot_generation);
		window_reply_uint(request,"nodes",target->accessibility_node_count);
		window_reply_uint(request,"textLength",target->accessibility_text_length);
		if(locked)mutex_unlock(&target->control_lock);
	}
	window_client_put(target);
	return r;
}

int window_method_accessibility_read(window_request*request){
	window_client*target=NULL;
	shmem_kmapping*node_mapping=NULL,*text_mapping=NULL;
	void*nodes=NULL,*text=NULL;
	size_t node_capacity=0,text_capacity=0;
	uint64_t generation,window_generation;
	bool locked;
	int r;
	if((r=window_arg_require(window_arg_uint(
		request,"windowGeneration",UINT64_MAX,&window_generation
	))))return r;
	if((r=window_arg_require(window_arg_uint(request,"generation",UINT64_MAX,&generation))))return r;
	if(!window_generation||!generation)RET(EINVAL);
	/* Either may be left out when the tree has none of it. */
	if((r=window_arg_shm(request,"nodes",true,&node_mapping,&nodes,&node_capacity))&&r!=ENOENT)goto out;
	if((r=window_arg_shm(request,"text",true,&text_mapping,&text,&text_capacity))&&r!=ENOENT)goto out;
	if((r=accessibility_find_named(request,window_generation,&target,NULL))!=0)goto out;
	if((r=accessibility_lock(request,target,&locked))==0){
		size_t node_bytes=target->accessibility_node_count*sizeof(*target->accessibility_nodes);
		window_reply_uint(request,"id",target->window_id);
		window_reply_uint(request,"windowGeneration",target->device->accessibility_generation);
		window_reply_uint(request,"generation",target->accessibility_snapshot_generation);
		window_reply_uint(request,"nodeCount",target->accessibility_node_count);
		window_reply_uint(request,"textLength",target->accessibility_text_length);
		if(generation!=target->accessibility_snapshot_generation)r=EAGAIN;
		else if(node_capacity<node_bytes||text_capacity<target->accessibility_text_length)r=ENOSPC;
		else{
			if(node_bytes)memcpy(nodes,target->accessibility_nodes,node_bytes);
			if(target->accessibility_text_length)
				memcpy(text,target->accessibility_text,target->accessibility_text_length);
		}
		if(locked)mutex_unlock(&target->control_lock);
	}
	window_client_put(target);
out:
	window_arg_shm_release(node_mapping);
	window_arg_shm_release(text_mapping);
	return r;
}

int window_method_accessibility_action(window_request*request){
	window_client*target=NULL;
	const struct window_accessibility_node*node=NULL;
	struct window_event event={0};
	uint64_t window_generation,generation,node_id,cookie=0;
	uint32_t id,action;
	int64_t value=0;
	bool locked;
	int r;
	if((r=window_arg_require(window_arg_u32(request,"id",&id)))||
		(r=window_arg_require(window_arg_uint(request,"windowGeneration",UINT64_MAX,&window_generation)))||
		(r=window_arg_require(window_arg_uint(request,"generation",UINT64_MAX,&generation)))||
		(r=window_arg_require(window_arg_uint(request,"node",UINT64_MAX,&node_id)))||
		(r=window_arg_require(window_arg_u32(request,"action",&action))))return r;
	if((r=window_arg_int(request,"value",&value))&&r!=ENOENT)return r;
	if((r=window_arg_uint(request,"cookie",UINT64_MAX,&cookie))&&r!=ENOENT)return r;
	if(action>=WINDOW_ACCESSIBILITY_ACTION_COUNT||!window_generation||!generation||!node_id)RET(EINVAL);
	if((r=accessibility_find_target(
		request->client,id,window_generation,true,request->call,&target,NULL
		))!=0)return r;
	if((r=accessibility_lock(request,target,&locked))==0){
		if(generation!=target->accessibility_snapshot_generation)r=EAGAIN;
		else{
			for(size_t index=0;index<target->accessibility_node_count;index++)
				if(target->accessibility_nodes[index].id==node_id){node=&target->accessibility_nodes[index];break;}
			if(!node)r=ENOENT;
			else if(!(node->actions&WINDOW_ACCESSIBILITY_ACTION_BIT(action)))r=ENOTSUP;
			else if(action>=WINDOW_ACCESSIBILITY_ACTION_INCREMENT&&
				!(node->flags&WINDOW_ACCESSIBILITY_NODE_NUMERIC))r=ENOTSUP;
			else if(node->state&(WINDOW_ACCESSIBILITY_STATE_DISABLED|WINDOW_ACCESSIBILITY_STATE_HIDDEN))r=EACCES;
			else event=(struct window_event){
				.version=WINDOW_ABI_VERSION,
				.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
				.flags=WINDOW_EVENT_HAS_TARGET,
				.window_id=target->window_id,
				.cookie=cookie,
				.accessibility={
					.generation=target->device->accessibility_generation,
					.snapshot_generation=generation,
					.node_id=node_id,
					.value=value,
					.action=action,
					.change=WINDOW_ACCESSIBILITY_CHANGE_UPDATED,
				},
			};
		}
		if(locked)mutex_unlock(&target->control_lock);
	}
	if(!r)window_client_queue_event_data(target,&event);
	window_client_put(target);
	return r;
}
