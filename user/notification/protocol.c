/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"protocol.h"
#include<errno.h>
#include<string.h>

static size_t notification_string_length(const char*text,size_t maximum){
	for(size_t length=0;length<=maximum;length++)if(!text[length])return length;
	return maximum+1;
}

void notification_message_init(notification_message*message){
	if(!message)return;
	memset(message,0,sizeof(*message));
	message->urgency=NOTIFICATION_URGENCY_NORMAL;
	message->timeout_ms=NOTIFICATION_TIMEOUT_DEFAULT;
	message->output=NOTIFICATION_OUTPUT_DEFAULT;
}

uint32_t notification_default_action(
	const notification_action*actions,uint32_t count
){
	if(!actions||count>NOTIFICATION_ACTION_MAX)return NOTIFICATION_ACTION_NONE;
	for(uint32_t index=0;index<count;index++)
		if(!strcmp(actions[index].name,NOTIFICATION_ACTION_DEFAULT))return index;
	return NOTIFICATION_ACTION_NONE;
}

int notification_message_validate(const notification_message*message){
	if(!message||message->flags&~NOTIFICATION_FLAGS_VALID||
		message->urgency>NOTIFICATION_URGENCY_CRITICAL||
		message->timeout_ms<NOTIFICATION_TIMEOUT_DEFAULT||
		message->timeout_ms>NOTIFICATION_TIMEOUT_MAX||
		message->action_count>NOTIFICATION_ACTION_MAX||
		notification_string_length(message->title,NOTIFICATION_TITLE_MAX)==0||
		notification_string_length(message->title,NOTIFICATION_TITLE_MAX)>NOTIFICATION_TITLE_MAX||
		notification_string_length(message->body,NOTIFICATION_BODY_MAX)>NOTIFICATION_BODY_MAX||
		notification_string_length(message->app,NOTIFICATION_APP_MAX)>NOTIFICATION_APP_MAX||
		notification_string_length(message->icon,NOTIFICATION_ICON_MAX)>NOTIFICATION_ICON_MAX||
		notification_string_length(message->app_icon,NOTIFICATION_ICON_MAX)>NOTIFICATION_ICON_MAX||
		notification_string_length(message->category,NOTIFICATION_CATEGORY_MAX)>NOTIFICATION_CATEGORY_MAX||
		notification_string_length(message->hint,NOTIFICATION_HINT_MAX)>NOTIFICATION_HINT_MAX){
		errno=EINVAL;
		return -1;
	}
	for(uint32_t index=0;index<message->action_count;index++){
		const notification_action*action=&message->actions[index];
		if(!notification_string_length(action->name,NOTIFICATION_ACTION_NAME_MAX)||
			notification_string_length(action->name,NOTIFICATION_ACTION_NAME_MAX)>NOTIFICATION_ACTION_NAME_MAX||
			!notification_string_length(action->label,NOTIFICATION_ACTION_LABEL_MAX)||
			notification_string_length(action->label,NOTIFICATION_ACTION_LABEL_MAX)>NOTIFICATION_ACTION_LABEL_MAX){
			errno=EINVAL;
			return -1;
		}
		for(uint32_t previous=0;previous<index;previous++)
			if(!strcmp(action->name,message->actions[previous].name)){errno=EINVAL;return -1;}
	}
	return 0;
}

static bool notification_reserved_clear(const notification_wire_header*header){
	for(size_t index=0;index<sizeof(header->reserved)/sizeof(header->reserved[0]);index++)
		if(header->reserved[index])return false;
	return true;
}

static int notification_header_validate(const notification_wire_header*header){
	size_t payload;
	if(header->magic!=NOTIFICATION_PROTOCOL_MAGIC||
		header->version!=NOTIFICATION_PROTOCOL_VERSION||
		header->size<sizeof(*header)||header->size>NOTIFICATION_FRAME_MAX||
		!notification_reserved_clear(header)){
		errno=EPROTO;
		return -1;
	}
	if(header->type==NOTIFICATION_PROTOCOL_LIST||
		header->type==NOTIFICATION_PROTOCOL_DISMISS||
		header->type==NOTIFICATION_PROTOCOL_ACTIVATE){
		if(header->size!=sizeof(*header)||header->flags||header->urgency||
			header->timeout_ms||header->title_length||header->body_length||
			header->app_length||header->icon_length||header->app_icon_length||
			header->category_length||header->hint_length||
			header->action_length||
			(header->type==NOTIFICATION_PROTOCOL_LIST?
			 (header->replace_id!=0||header->action_count!=0):
			 header->type==NOTIFICATION_PROTOCOL_DISMISS?
			 (!header->replace_id||header->action_count!=0):
			 (!header->replace_id||!header->action_count||
			  header->action_count>NOTIFICATION_ACTION_MAX))){
			errno=EPROTO;
			return -1;
		}
		return 0;
	}
	if(header->type!=NOTIFICATION_PROTOCOL_SUBMIT||
		header->flags&~NOTIFICATION_FLAGS_VALID||
		header->urgency>NOTIFICATION_URGENCY_CRITICAL||
		header->timeout_ms<NOTIFICATION_TIMEOUT_DEFAULT||
		header->timeout_ms>NOTIFICATION_TIMEOUT_MAX||
		header->action_count>NOTIFICATION_ACTION_MAX||
		!header->title_length||header->title_length>NOTIFICATION_TITLE_MAX||
		header->body_length>NOTIFICATION_BODY_MAX||
		header->app_length>NOTIFICATION_APP_MAX||
		header->icon_length>NOTIFICATION_ICON_MAX||
		header->app_icon_length>NOTIFICATION_ICON_MAX||
		header->category_length>NOTIFICATION_CATEGORY_MAX||
		header->hint_length>NOTIFICATION_HINT_MAX||
		header->action_length>NOTIFICATION_ACTION_MAX*(sizeof(notification_wire_action)+
			NOTIFICATION_ACTION_NAME_MAX+NOTIFICATION_ACTION_LABEL_MAX)||
		(!header->action_count)!=(!header->action_length)){
		errno=EPROTO;
		return -1;
	}
	payload=(size_t)header->title_length+header->body_length+header->app_length+
		header->icon_length+header->app_icon_length+header->category_length+
		header->hint_length+header->action_length;
	if(payload!=header->size-sizeof(*header)){
		errno=EPROTO;
		return -1;
	}
	return 0;
}

int notification_protocol_frame_length(
	const void*frame,size_t available,size_t*length
){
	notification_wire_header value;
	if(!frame||!length){errno=EINVAL;return -1;}
	if(available<sizeof(value)){errno=EAGAIN;return -1;}
	memcpy(&value,frame,sizeof(value));
	if(notification_header_validate(&value)<0)return -1;
	*length=value.size;
	return 0;
}

int notification_protocol_encode(
	const notification_message*message,void*frame,size_t capacity,size_t*length
){
	notification_wire_header header;
	uint8_t*cursor=frame;
	size_t title_length,body_length,app_length,icon_length,app_icon_length;
	size_t category_length,hint_length;
	size_t action_length=0,total;
	if(!frame||!length||notification_message_validate(message)<0)return -1;
	title_length=strlen(message->title),body_length=strlen(message->body);
	app_length=strlen(message->app),category_length=strlen(message->category);
	icon_length=strlen(message->icon),app_icon_length=strlen(message->app_icon);
	hint_length=strlen(message->hint);
	for(uint32_t index=0;index<message->action_count;index++)
		action_length+=sizeof(notification_wire_action)+strlen(message->actions[index].name)+
			strlen(message->actions[index].label);
	total=sizeof(header)+title_length+body_length+app_length+icon_length+
		app_icon_length+category_length+hint_length+action_length;
	if(capacity<total){errno=ENOSPC;return -1;}
	header=(notification_wire_header){
		.magic=NOTIFICATION_PROTOCOL_MAGIC,
		.version=NOTIFICATION_PROTOCOL_VERSION,
		.type=NOTIFICATION_PROTOCOL_SUBMIT,
		.size=(uint32_t)total,
		.flags=message->flags,
		.urgency=message->urgency,
		.timeout_ms=message->timeout_ms,
		.output=message->output,
		.replace_id=message->replace_id,
		.title_length=(uint16_t)title_length,
		.body_length=(uint16_t)body_length,
		.app_length=(uint16_t)app_length,
		.icon_length=(uint16_t)icon_length,
		.app_icon_length=(uint16_t)app_icon_length,
		.category_length=(uint16_t)category_length,
		.hint_length=(uint16_t)hint_length,
		.action_count=(uint16_t)message->action_count,
		.action_length=(uint32_t)action_length,
	};
	memcpy(cursor,&header,sizeof(header)),cursor+=sizeof(header);
	memcpy(cursor,message->title,title_length),cursor+=title_length;
	memcpy(cursor,message->body,body_length),cursor+=body_length;
	memcpy(cursor,message->app,app_length),cursor+=app_length;
	memcpy(cursor,message->icon,icon_length),cursor+=icon_length;
	memcpy(cursor,message->app_icon,app_icon_length),cursor+=app_icon_length;
	memcpy(cursor,message->category,category_length),cursor+=category_length;
	memcpy(cursor,message->hint,hint_length),cursor+=hint_length;
	for(uint32_t index=0;index<message->action_count;index++){
		const notification_action*action=&message->actions[index];
		notification_wire_action wire={
			.name_length=(uint16_t)strlen(action->name),
			.label_length=(uint16_t)strlen(action->label),
		};
		memcpy(cursor,&wire,sizeof(wire)),cursor+=sizeof(wire);
		memcpy(cursor,action->name,wire.name_length),cursor+=wire.name_length;
		memcpy(cursor,action->label,wire.label_length),cursor+=wire.label_length;
	}
	*length=total;
	return 0;
}

static int notification_copy_field(
	char*destination,size_t capacity,const uint8_t**cursor,size_t length
){
	if(length>=capacity||memchr(*cursor,0,length)){errno=EPROTO;return -1;}
	memcpy(destination,*cursor,length),destination[length]=0,*cursor+=length;
	return 0;
}

int notification_protocol_decode(
	const void*frame,size_t length,notification_message*message
){
	notification_wire_header value;
	const notification_wire_header*header=&value;
	const uint8_t*cursor,*action_end;
	if(!frame||!message){errno=EINVAL;return -1;}
	if(length<sizeof(value)){errno=EPROTO;return -1;}
	memcpy(&value,frame,sizeof(value));
	if(notification_header_validate(header)<0)return -1;
	if(header->type!=NOTIFICATION_PROTOCOL_SUBMIT){errno=EPROTO;return -1;}
	if(length!=header->size){errno=EPROTO;return -1;}
	notification_message_init(message);
	message->flags=header->flags;
	message->urgency=(notification_urgency)header->urgency;
	message->timeout_ms=header->timeout_ms;
	message->output=header->output;
	message->replace_id=header->replace_id;
	message->action_count=header->action_count;
	cursor=(const uint8_t*)frame+sizeof(*header);
	if(notification_copy_field(message->title,sizeof(message->title),&cursor,header->title_length)<0||
		notification_copy_field(message->body,sizeof(message->body),&cursor,header->body_length)<0||
		notification_copy_field(message->app,sizeof(message->app),&cursor,header->app_length)<0||
		notification_copy_field(message->icon,sizeof(message->icon),&cursor,header->icon_length)<0||
		notification_copy_field(message->app_icon,sizeof(message->app_icon),&cursor,header->app_icon_length)<0||
		notification_copy_field(message->category,sizeof(message->category),&cursor,header->category_length)<0||
		notification_copy_field(message->hint,sizeof(message->hint),&cursor,header->hint_length)<0)return -1;
	action_end=cursor+header->action_length;
	for(uint32_t index=0;index<message->action_count;index++){
		notification_wire_action action;
		if((size_t)(action_end-cursor)<sizeof(action)){errno=EPROTO;return -1;}
		memcpy(&action,cursor,sizeof(action)),cursor+=sizeof(action);
		if(!action.name_length||!action.label_length||
			action.name_length>NOTIFICATION_ACTION_NAME_MAX||
			action.label_length>NOTIFICATION_ACTION_LABEL_MAX||
			(size_t)(action_end-cursor)<(size_t)action.name_length+action.label_length){
			errno=EPROTO;
			return -1;
		}
		if(notification_copy_field(
			message->actions[index].name,sizeof(message->actions[index].name),
			&cursor,action.name_length
		)<0||notification_copy_field(
			message->actions[index].label,sizeof(message->actions[index].label),
			&cursor,action.label_length
		)<0)return -1;
	}
	if(cursor!=action_end){errno=EPROTO;return -1;}
	return notification_message_validate(message);
}

int notification_protocol_request_encode(
	uint16_t type,uint32_t output,uint32_t id,notification_wire_header*request
){
	if(!request||(type!=NOTIFICATION_PROTOCOL_LIST&&
		type!=NOTIFICATION_PROTOCOL_DISMISS)||
		(type==NOTIFICATION_PROTOCOL_LIST?id!=0:id==0)){
		errno=EINVAL;
		return -1;
	}
	*request=(notification_wire_header){
		.magic=NOTIFICATION_PROTOCOL_MAGIC,
		.version=NOTIFICATION_PROTOCOL_VERSION,
		.type=type,
		.size=sizeof(*request),
		.output=output,
		.replace_id=id,
	};
	return 0;
}

int notification_protocol_request_decode(
	const void*frame,size_t length,uint16_t*type,uint32_t*output,
	uint32_t*id,uint32_t*action_index
){
	notification_wire_header request;
	if(!frame||!type||!output||!id||!action_index){errno=EINVAL;return -1;}
	if(length!=sizeof(request)){errno=EPROTO;return -1;}
	memcpy(&request,frame,sizeof(request));
	if(notification_header_validate(&request)<0||
		(request.type!=NOTIFICATION_PROTOCOL_LIST&&
		 request.type!=NOTIFICATION_PROTOCOL_DISMISS&&
		 request.type!=NOTIFICATION_PROTOCOL_ACTIVATE))return -1;
	*type=request.type,*output=request.output,*id=request.replace_id;
	*action_index=request.type==NOTIFICATION_PROTOCOL_ACTIVATE?
		(uint32_t)request.action_count-1U:NOTIFICATION_ACTION_NONE;
	return 0;
}

int notification_protocol_activate_encode(
	uint32_t output,uint32_t id,uint32_t action_index,
	notification_wire_header*request
){
	if(!request||!id||action_index>=NOTIFICATION_ACTION_MAX){errno=EINVAL;return -1;}
	*request=(notification_wire_header){
		.magic=NOTIFICATION_PROTOCOL_MAGIC,
		.version=NOTIFICATION_PROTOCOL_VERSION,
		.type=NOTIFICATION_PROTOCOL_ACTIVATE,
		.size=sizeof(*request),
		.output=output,
		.replace_id=id,
		.action_count=(uint16_t)(action_index+1U),
	};
	return 0;
}

static int notification_summary_validate(const notification_summary*summary){
	if(!summary||!summary->id||summary->flags&~NOTIFICATION_FLAGS_STORED||
		summary->urgency>NOTIFICATION_URGENCY_CRITICAL||
		summary->action_count>NOTIFICATION_ACTION_MAX||
		notification_string_length(summary->title,NOTIFICATION_TITLE_MAX)==0||
		notification_string_length(summary->title,NOTIFICATION_TITLE_MAX)>NOTIFICATION_TITLE_MAX||
		notification_string_length(summary->body,NOTIFICATION_BODY_MAX)>NOTIFICATION_BODY_MAX||
		notification_string_length(summary->app,NOTIFICATION_APP_MAX)>NOTIFICATION_APP_MAX||
		notification_string_length(summary->icon,NOTIFICATION_ICON_MAX)>NOTIFICATION_ICON_MAX||
		notification_string_length(summary->app_icon,NOTIFICATION_ICON_MAX)>NOTIFICATION_ICON_MAX){
		errno=EPROTO;
		return -1;
	}
	for(uint32_t index=0;index<summary->action_count;index++){
		const notification_action*action=&summary->actions[index];
		if(!notification_string_length(action->name,NOTIFICATION_ACTION_NAME_MAX)||
			notification_string_length(action->name,NOTIFICATION_ACTION_NAME_MAX)>NOTIFICATION_ACTION_NAME_MAX||
			!notification_string_length(action->label,NOTIFICATION_ACTION_LABEL_MAX)||
			notification_string_length(action->label,NOTIFICATION_ACTION_LABEL_MAX)>NOTIFICATION_ACTION_LABEL_MAX){
			errno=EPROTO;
			return -1;
		}
		for(uint32_t previous=0;previous<index;previous++)
			if(!strcmp(action->name,summary->actions[previous].name)){
				errno=EPROTO;
				return -1;
			}
	}
	for(size_t index=0;index<sizeof(summary->reserved);index++)
		if(summary->reserved[index]){errno=EPROTO;return -1;}
	return 0;
}

int notification_protocol_snapshot_encode(
	uint32_t output,const notification_summary*items,size_t count,
	void*frame,size_t capacity,size_t*length
){
	notification_wire_snapshot_header header;
	size_t total;
	if(!frame||!length||output==NOTIFICATION_OUTPUT_DEFAULT||
		count>NOTIFICATION_SNAPSHOT_MAX||(!items&&count)){
		errno=EINVAL;
		return -1;
	}
	for(size_t index=0;index<count;index++){
		if(notification_summary_validate(&items[index])<0)return -1;
		if(items[index].output!=output){errno=EINVAL;return -1;}
	}
	total=sizeof(header)+count*sizeof(*items);
	if(capacity<total){errno=ENOSPC;return -1;}
	header=(notification_wire_snapshot_header){
		.magic=NOTIFICATION_PROTOCOL_MAGIC,
		.version=NOTIFICATION_PROTOCOL_VERSION,
		.type=NOTIFICATION_PROTOCOL_SNAPSHOT,
		.size=(uint32_t)total,
		.output=output,
		.count=(uint32_t)count,
	};
	memcpy(frame,&header,sizeof(header));
	if(count)memmove((uint8_t*)frame+sizeof(header),items,count*sizeof(*items));
	*length=total;
	return 0;
}

int notification_protocol_snapshot_decode(
	const void*frame,size_t length,uint32_t*output,
	notification_summary*items,size_t capacity,size_t*count
){
	notification_wire_snapshot_header header;
	const uint8_t*cursor;
	size_t expected;
	if(!frame||!count||(!items&&capacity)){errno=EINVAL;return -1;}
	if(length<sizeof(header)){errno=EPROTO;return -1;}
	memcpy(&header,frame,sizeof(header));
	if(header.magic!=NOTIFICATION_PROTOCOL_MAGIC||
		header.version!=NOTIFICATION_PROTOCOL_VERSION||
		header.type!=NOTIFICATION_PROTOCOL_SNAPSHOT||
		header.output==NOTIFICATION_OUTPUT_DEFAULT||
		header.count>NOTIFICATION_SNAPSHOT_MAX){errno=EPROTO;return -1;}
	for(size_t index=0;index<sizeof(header.reserved)/sizeof(header.reserved[0]);index++)
		if(header.reserved[index]){errno=EPROTO;return -1;}
	expected=sizeof(header)+(size_t)header.count*sizeof(notification_summary);
	if(header.size!=expected||length!=expected){errno=EPROTO;return -1;}
	cursor=(const uint8_t*)frame+sizeof(header);
	for(size_t index=0;index<header.count;index++){
		notification_summary summary;
		memcpy(&summary,cursor+index*sizeof(summary),sizeof(summary));
		if(notification_summary_validate(&summary)<0)return -1;
		if(summary.output!=header.output){errno=EPROTO;return -1;}
		if(index<capacity)items[index]=summary;
	}
	if(output)*output=header.output;
	*count=header.count;
	return 0;
}

int notification_protocol_reply_encode(
	int status,uint32_t id,notification_wire_reply*reply
){
	if(!reply||status<0||(status==0&&!id)){errno=EINVAL;return -1;}
	*reply=(notification_wire_reply){
		.magic=NOTIFICATION_PROTOCOL_MAGIC,
		.version=NOTIFICATION_PROTOCOL_VERSION,
		.type=NOTIFICATION_PROTOCOL_REPLY,
		.size=sizeof(*reply),
		.status=status,
		.id=id,
	};
	return 0;
}

int notification_protocol_reply_decode(
	const notification_wire_reply*reply,int*status,uint32_t*id
){
	if(!reply||!status||!id){errno=EINVAL;return -1;}
	if(reply->magic!=NOTIFICATION_PROTOCOL_MAGIC||
		reply->version!=NOTIFICATION_PROTOCOL_VERSION||
		reply->type!=NOTIFICATION_PROTOCOL_REPLY||reply->size!=sizeof(*reply)||
		reply->status<0||(reply->status==0&&!reply->id)){
		errno=EPROTO;
		return -1;
	}
	for(size_t index=0;index<sizeof(reply->reserved)/sizeof(reply->reserved[0]);index++)
		if(reply->reserved[index]){errno=EPROTO;return -1;}
	*status=reply->status,*id=reply->id;
	return 0;
}

int notification_protocol_close_encode(
	uint32_t id,notification_close_reason reason,uint32_t action_index,
	notification_wire_close*event
){
	if(!event||!id||reason>NOTIFICATION_CLOSE_ACTION||
		(reason==NOTIFICATION_CLOSE_ACTION? action_index>=NOTIFICATION_ACTION_MAX:
		 action_index!=NOTIFICATION_ACTION_NONE)){
		errno=EINVAL;
		return -1;
	}
	*event=(notification_wire_close){
		.magic=NOTIFICATION_PROTOCOL_MAGIC,
		.version=NOTIFICATION_PROTOCOL_VERSION,
		.type=NOTIFICATION_PROTOCOL_CLOSE,
		.size=sizeof(*event),
		.id=id,
		.reason=(uint32_t)reason,
		.action_index=action_index,
	};
	return 0;
}

int notification_protocol_close_decode(
	const notification_wire_close*event,uint32_t*id,
	notification_close_reason*reason,uint32_t*action_index
){
	if(!event||!id||!reason||!action_index||
		event->magic!=NOTIFICATION_PROTOCOL_MAGIC||
		event->version!=NOTIFICATION_PROTOCOL_VERSION||
		event->type!=NOTIFICATION_PROTOCOL_CLOSE||event->size!=sizeof(*event)||
		!event->id||event->reason>NOTIFICATION_CLOSE_ACTION||
		(event->reason==NOTIFICATION_CLOSE_ACTION?
		 event->action_index>=NOTIFICATION_ACTION_MAX:
		 event->action_index!=NOTIFICATION_ACTION_NONE)||
		event->reserved[0]||event->reserved[1]){
		errno=EPROTO;
		return -1;
	}
	*id=event->id,*reason=(notification_close_reason)event->reason;
	*action_index=event->action_index;
	return 0;
}
