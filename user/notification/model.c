/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-private.h"
#include<errno.h>
#include<limits.h>
#include<string.h>

static uint32_t notification_default_timeout(notification_urgency urgency){
	switch(urgency){
	case NOTIFICATION_URGENCY_LOW:return 4000;
	case NOTIFICATION_URGENCY_NORMAL:return 5000;
	case NOTIFICATION_URGENCY_CRITICAL:return 0;
	}
	return 5000;
}

int notification_model_init(notification_model*model,uint32_t default_output){
	if(!model||default_output>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	memset(model,0,sizeof(*model));
	model->next_id=1,model->default_output=default_output;
	notification_policy_init(&model->policy);
	return 0;
}

static void notification_model_remove(notification_model*model,size_t index){
	if(index+1<model->count)
		memmove(&model->items[index],&model->items[index+1],
			(model->count-index-1)*sizeof(model->items[0]));
	model->count--;
	memset(&model->items[model->count],0,sizeof(model->items[0]));
}

size_t notification_model_expire(notification_model*model,uint64_t now_ms){
	size_t removed=0,index=0;
	if(!model)return 0;
	while(index<model->count){
		uint64_t expiry=model->items[index].expires_ms;
		if(expiry!=UINT64_MAX&&expiry<=now_ms){
			notification_model_remove(model,index),removed++;
			continue;
		}
		index++;
	}
	return removed;
}

static size_t notification_model_find(const notification_model*model,uint32_t id){
	for(size_t index=0;index<model->count;index++)if(model->items[index].id==id)return index;
	return SIZE_MAX;
}

bool notification_model_contains(const notification_model*model,uint32_t id){
	return model&&id&&notification_model_find(model,id)!=SIZE_MAX;
}

bool notification_model_popup(const notification_model*model,uint32_t id){
	size_t index;
	if(!model||!id||(index=notification_model_find(model,id))==SIZE_MAX)return false;
	return model->items[index].popup;
}

static unsigned notification_eviction_class(const notification_item*item){
	if(item->message.flags&NOTIFICATION_FLAG_TRANSIENT)return 0;
	if(item->message.urgency!=NOTIFICATION_URGENCY_CRITICAL)return 1;
	return 2;
}

static size_t notification_model_eviction(const notification_model*model){
	size_t candidate=0;
	for(size_t index=1;index<model->count;index++){
		unsigned current_class=notification_eviction_class(&model->items[index]);
		unsigned candidate_class=notification_eviction_class(&model->items[candidate]);
		if(current_class<candidate_class||
			(current_class==candidate_class&&
			 model->items[index].sequence<model->items[candidate].sequence))candidate=index;
	}
	return candidate;
}

static uint32_t notification_model_allocate_id(notification_model*model){
	for(size_t attempt=0;attempt<=NOTIFICATION_QUEUE_MAX;attempt++){
		uint32_t id=model->next_id++;
		if(!model->next_id)model->next_id=1;
		if(id&&notification_model_find(model,id)==SIZE_MAX)return id;
	}
	return 0;
}

static uint64_t notification_expiry(const notification_message*message,uint64_t now_ms){
	uint32_t timeout=message->timeout_ms==NOTIFICATION_TIMEOUT_DEFAULT?
		notification_default_timeout(message->urgency):(uint32_t)message->timeout_ms;
	if(!timeout)return UINT64_MAX;
	if(now_ms>UINT64_MAX-timeout)return UINT64_MAX-1;
	return now_ms+timeout;
}

static bool notification_model_heads_up_allowed(
	notification_model*model,const char*app,uint64_t now_ms
){
	notification_heads_up_slot*free_slot=NULL,*oldest=NULL;
	if(!model||!app)return false;
	for(size_t index=0;index<ARRAY_SIZE(model->heads_up_slots);index++){
		notification_heads_up_slot*slot=&model->heads_up_slots[index];
		if(!slot->valid){
			if(!free_slot)free_slot=slot;
			continue;
		}
		if(!strcmp(slot->app,app)){
			if(now_ms<slot->last_ms||now_ms-slot->last_ms<
				NOTIFICATION_HEADS_UP_RATE_INTERVAL_MS)return false;
			slot->last_ms=now_ms;
			return true;
		}
		if(!oldest||slot->last_ms<oldest->last_ms)oldest=slot;
	}
	if(!free_slot)free_slot=oldest;
	if(!free_slot)return false;
	strlcpy(free_slot->app,app,sizeof(free_slot->app));
	free_slot->last_ms=now_ms;
	free_slot->valid=true;
	return true;
}

static void notification_model_delivery(
	notification_model*model,const notification_message*message,
	uint64_t now_ms,bool rate_limit,
	notification_importance*importance,bool*heads_up,bool*popup
){
	const notification_channel*known;
	notification_channel channel;
	bool bypass=false;
	known=notification_policy_find_channel(
		&model->policy,message->app,message->category
	);
	if(!known){
		notification_channel_init(&channel);
		strlcpy(channel.app,message->app,sizeof(channel.app));
		strlcpy(channel.category,message->category,sizeof(channel.category));
		/* A channel starts no higher than the app asks; only the user raises it. */
		channel.importance=message->urgency==NOTIFICATION_URGENCY_LOW?
			NOTIFICATION_IMPORTANCE_LOW:NOTIFICATION_IMPORTANCE_NORMAL;
		*importance = channel.importance;
		*heads_up = channel.importance == NOTIFICATION_IMPORTANCE_HIGH ||
			(channel.importance == NOTIFICATION_IMPORTANCE_NORMAL &&
			 message->urgency == NOTIFICATION_URGENCY_CRITICAL);
		*popup = channel.importance != NOTIFICATION_IMPORTANCE_LOW &&
			(!model->policy.dnd ||
			 (model->policy.dnd_allow_critical &&
			  message->urgency == NOTIFICATION_URGENCY_CRITICAL));
	}else{
		*importance=known->importance,bypass=known->bypass_dnd;
		*heads_up=*importance==NOTIFICATION_IMPORTANCE_HIGH||
			(*importance==NOTIFICATION_IMPORTANCE_NORMAL&&
			 message->urgency==NOTIFICATION_URGENCY_CRITICAL);
		*popup=*importance!=NOTIFICATION_IMPORTANCE_LOW&&
			(!model->policy.dnd||bypass||
			 (model->policy.dnd_allow_critical&&
			  message->urgency==NOTIFICATION_URGENCY_CRITICAL));
	}
	if(!*popup)*heads_up=false;
	if(*heads_up&&rate_limit&&
		!notification_model_heads_up_allowed(model,message->app,now_ms))
		*heads_up=false;
}

int notification_model_submit(
	notification_model*model,const notification_message*message,
	uint64_t now_ms,uint32_t*id
){
	notification_item item;
	notification_importance importance;
	size_t index=SIZE_MAX;
	uint32_t assigned;
	bool heads_up,popup;
	if(!model||notification_message_validate(message)<0)return -1;
	if(message->flags&NOTIFICATION_FLAG_WAIT){errno=EINVAL;return -1;}
	(void)notification_model_expire(model,now_ms);
	notification_model_delivery(model,message,now_ms,true,&importance,&heads_up,&popup);
	if(message->replace_id)index=notification_model_find(model,message->replace_id);
	assigned=index==SIZE_MAX?notification_model_allocate_id(model):message->replace_id;
	if(!assigned){errno=ENOSPC;return -1;}
	item=(notification_item){
		.message=*message,
		.created_ms=now_ms,
		.expires_ms=notification_expiry(message,now_ms),
		.sequence=++model->sequence,
		.id=assigned,
		.importance=importance,
		.heads_up=heads_up,
		.popup=popup,
	};
	if(item.message.output==NOTIFICATION_OUTPUT_DEFAULT)item.message.output=model->default_output;
	if(index!=SIZE_MAX)model->items[index]=item;
	else if(model->count<NOTIFICATION_QUEUE_MAX)model->items[model->count++]=item;
	else model->items[notification_model_eviction(model)]=item;
	if(id)*id=assigned;
	return 0;
}

size_t notification_model_reclassify(notification_model*model){
	size_t changed=0;
	if(!model)return 0;
	for(size_t index=0;index<model->count;index++){
		notification_item*item=&model->items[index];
		notification_importance importance;
		bool heads_up,popup;
		notification_model_delivery(model,&item->message,0,false,&importance,&heads_up,&popup);
		if(item->importance!=importance||item->heads_up!=heads_up||item->popup!=popup)changed++;
		item->importance=importance,item->heads_up=heads_up,item->popup=popup;
	}
	return changed;
}

int notification_model_dismiss(notification_model*model,uint32_t id){
	size_t index;
	if(!model||!id){errno=EINVAL;return -1;}
	index=notification_model_find(model,id);
	if(index==SIZE_MAX){errno=ENOENT;return -1;}
	notification_model_remove(model,index);
	return 1;
}

int notification_model_dismiss_output(
	notification_model*model,uint32_t output,uint32_t id
){
	size_t index;
	if(!model||!id){errno=EINVAL;return -1;}
	index=notification_model_find(model,id);
	if(index==SIZE_MAX||model->items[index].message.output!=output){errno=ENOENT;return -1;}
	notification_model_remove(model,index);
	return 1;
}

size_t notification_model_snapshot(
	const notification_model*model,uint32_t output,
	notification_summary*items,size_t capacity
){
	size_t indices[NOTIFICATION_QUEUE_MAX],count=0;
	if(!model||(!items&&capacity))return 0;
	for(size_t index=0;index<model->count;index++){
		const notification_item*item=&model->items[index];
		size_t position=count;
		if(item->message.output!=output||
			item->message.flags&NOTIFICATION_FLAG_TRANSIENT)continue;
		while(position&&model->items[indices[position-1]].sequence<item->sequence){
			indices[position]=indices[position-1];
			position--;
		}
		indices[position]=index;
		count++;
	}
	for(size_t index=0;index<count&&index<capacity;index++){
		const notification_item*item=&model->items[indices[index]];
		notification_summary*summary=&items[index];
		memset(summary,0,sizeof(*summary));
		summary->created_ms=item->created_ms;
		summary->id=item->id;
		summary->flags=item->message.flags;
		summary->urgency=(uint32_t)item->message.urgency;
		summary->importance=item->importance;
		summary->heads_up=item->heads_up;
		summary->output=item->message.output;
		summary->action_count=item->message.action_count;
		strlcpy(summary->title,item->message.title,sizeof(summary->title));
		strlcpy(summary->body,item->message.body,sizeof(summary->body));
		strlcpy(summary->app,item->message.app,sizeof(summary->app));
		strlcpy(summary->icon,item->message.icon,sizeof(summary->icon));
		strlcpy(summary->app_icon,item->message.app_icon,sizeof(summary->app_icon));
		memcpy(summary->actions,item->message.actions,sizeof(summary->actions));
	}
	return count;
}

int notification_model_timeout(
	const notification_model*model,uint64_t now_ms,int*timeout_ms
){
	uint64_t nearest=UINT64_MAX;
	if(!model||!timeout_ms){errno=EINVAL;return -1;}
	for(size_t index=0;index<model->count;index++)
		if(model->items[index].expires_ms<nearest)nearest=model->items[index].expires_ms;
	if(nearest==UINT64_MAX){*timeout_ms=-1;return 0;}
	if(nearest<=now_ms){*timeout_ms=0;return 0;}
	nearest-=now_ms;
	*timeout_ms=nearest>INT_MAX?INT_MAX:(int)nearest;
	return 0;
}
