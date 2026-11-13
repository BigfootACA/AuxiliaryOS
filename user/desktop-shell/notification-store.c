/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-store.h"
#include<errno.h>
#include<string.h>

static void desktop_shell_notification_copy(
	desktop_shell_notification*destination,const notification_summary*source
){
	memset(destination,0,sizeof(*destination));
	destination->created_ms=source->created_ms;
	destination->id=source->id;
	destination->flags=source->flags;
	destination->urgency=source->urgency;
	destination->importance=source->importance;
	destination->action_count=source->action_count;
	destination->heads_up=source->heads_up;
	strlcpy(destination->title,source->title,sizeof(destination->title));
	strlcpy(destination->body,source->body,sizeof(destination->body));
	strlcpy(destination->app,source->app,sizeof(destination->app));
	strlcpy(destination->icon,source->icon,sizeof(destination->icon));
	strlcpy(destination->app_icon,source->app_icon,sizeof(destination->app_icon));
	memcpy(destination->actions,source->actions,sizeof(destination->actions));
}

static bool desktop_shell_notification_equal(
	const desktop_shell_notification*left,
	const desktop_shell_notification*right
){
	if(left->created_ms!=right->created_ms||left->id!=right->id||
		left->flags!=right->flags||left->urgency!=right->urgency||
		left->importance!=right->importance||left->heads_up!=right->heads_up||
		left->action_count!=right->action_count||
		strcmp(left->title,right->title)||strcmp(left->body,right->body)||
		strcmp(left->app,right->app)||strcmp(left->icon,right->icon)||
		strcmp(left->app_icon,right->app_icon))return false;
	for(uint32_t index=0;index<left->action_count;index++)
		if(strcmp(left->actions[index].name,right->actions[index].name)||
			strcmp(left->actions[index].label,right->actions[index].label))return false;
	return true;
}

static bool desktop_shell_notification_contains(
	const desktop_shell_notification*items,size_t count,uint32_t id
){
	for(size_t index=0;index<count;index++)if(items[index].id==id)return true;
	return false;
}

static bool desktop_shell_summary_contains(
	const notification_summary*items,size_t count,uint32_t id
){
	for(size_t index=0;index<count;index++)if(items[index].id==id)return true;
	return false;
}

void desktop_shell_notification_store_init(
	desktop_shell_notification_store*store
){
	if(store)memset(store,0,sizeof(*store));
}

int desktop_shell_notification_store_merge(
	desktop_shell_notification_store*store,
	const notification_summary*items,size_t count,bool*changed
){
	size_t next_count=0;
	bool different;
	if(!store||!changed||store->count>DESKTOP_SHELL_NOTIFICATION_CAPACITY||
		(!items&&count)||count>NOTIFICATION_SNAPSHOT_MAX){
		errno=EINVAL;
		return -1;
	}
	for(size_t index=0;index<count;index++)
		if(items[index].action_count>NOTIFICATION_ACTION_MAX){errno=EINVAL;return -1;}
	memset(store->scratch,0,sizeof(store->scratch));
	for(size_t index=0;index<count&&next_count<DESKTOP_SHELL_NOTIFICATION_CAPACITY;index++){
		if(!items[index].id||desktop_shell_notification_contains(
			store->scratch,next_count,items[index].id
		))continue;
		desktop_shell_notification_copy(&store->scratch[next_count++],&items[index]);
	}
	for(size_t index=0;index<store->count&&next_count<DESKTOP_SHELL_NOTIFICATION_CAPACITY;index++){
		desktop_shell_notification*notification;
		if(desktop_shell_summary_contains(items,count,store->items[index].id))continue;
		notification=&store->scratch[next_count++];
		*notification=store->items[index];
		notification->action_count=0;
		memset(notification->actions,0,sizeof(notification->actions));
	}
	different=store->count!=next_count;
	for(size_t index=0;!different&&index<next_count;index++)
		different=!desktop_shell_notification_equal(&store->items[index],&store->scratch[index]);
	memcpy(store->items,store->scratch,sizeof(store->items));
	memset(store->scratch,0,sizeof(store->scratch));
	store->count=next_count;
	*changed=different;
	return 0;
}

int desktop_shell_notification_store_dismiss(
	desktop_shell_notification_store*store,uint32_t id
){
	size_t index;
	if(!store||!id){errno=EINVAL;return -1;}
	for(index=0;index<store->count;index++)if(store->items[index].id==id)break;
	if(index==store->count){errno=ENOENT;return -1;}
	if(index+1U<store->count)memmove(
		&store->items[index],&store->items[index+1U],
		(store->count-index-1U)*sizeof(store->items[0])
	);
	memset(&store->items[--store->count],0,sizeof(store->items[0]));
	return 1;
}

void desktop_shell_notification_store_clear(
	desktop_shell_notification_store*store
){
	if(store)memset(store,0,sizeof(*store));
}
