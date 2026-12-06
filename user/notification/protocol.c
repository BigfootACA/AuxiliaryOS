/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"protocol.h"
#include<errno.h>
#include<string.h>

static const char*const notification_urgency_names[]={"low","normal","critical"};
static const char*const notification_importance_names[]={"low","normal","high"};

static size_t notification_string_length(const char*text,size_t maximum){
	for(size_t length=0;length<=maximum;length++)if(!text[length])return length;
	return maximum+1;
}

void notification_channel_init(notification_channel*channel){
	if(!channel)return;
	memset(channel,0,sizeof(*channel));
	channel->importance=NOTIFICATION_IMPORTANCE_NORMAL;
}

void notification_policy_init(notification_policy*policy){
	if(!policy)return;
	memset(policy,0,sizeof(*policy));
	policy->dnd_allow_critical=true;
}

static int notification_channel_validate(const notification_channel*channel){
	if(!channel||channel->importance>NOTIFICATION_IMPORTANCE_HIGH||
		notification_string_length(channel->app,NOTIFICATION_APP_MAX)>NOTIFICATION_APP_MAX||
		notification_string_length(
			channel->category,NOTIFICATION_CATEGORY_MAX
		)>NOTIFICATION_CATEGORY_MAX){
		errno=EINVAL;
		return -1;
	}
	return 0;
}

const notification_channel*notification_policy_find_channel(
	const notification_policy*policy,const char*app,const char*category
){
	if(!policy||!app||!category||policy->count>NOTIFICATION_CHANNEL_MAX)return NULL;
	for(size_t index=0;index<policy->count;index++)
		if(!strcmp(policy->channels[index].app,app)&&
			!strcmp(policy->channels[index].category,category))
			return &policy->channels[index];
	return NULL;
}

int notification_policy_set_channel(
	notification_policy*policy,const notification_channel*channel
){
	const notification_channel*known;
	if(!policy||policy->count>NOTIFICATION_CHANNEL_MAX||
		notification_channel_validate(channel)<0){errno=EINVAL;return -1;}
	if((known=notification_policy_find_channel(
		policy,channel->app,channel->category
	))){
		*(notification_channel*)known=*channel;
		return 1;
	}
	if(policy->count>=NOTIFICATION_CHANNEL_MAX){
		if(!channel->privileged){errno=ENOSPC;return -1;}
		for(size_t index=0;index<policy->count;index++)
			if(!policy->channels[index].privileged){
				if(index+1U<policy->count)memmove(
					&policy->channels[index],&policy->channels[index+1U],
					(policy->count-index-1U)*sizeof(policy->channels[0])
				);
				policy->count--;
				break;
			}
		if(policy->count>=NOTIFICATION_CHANNEL_MAX){errno=ENOSPC;return -1;}
	}
	policy->channels[policy->count++]=*channel;
	return 1;
}

int notification_policy_remove_channel(
	notification_policy*policy,const char*app,const char*category
){
	if(!policy||!app||!category||policy->count>NOTIFICATION_CHANNEL_MAX){
		errno=EINVAL;
		return -1;
	}
	for(size_t index=0;index<policy->count;index++)
		if(!strcmp(policy->channels[index].app,app)&&
			!strcmp(policy->channels[index].category,category)){
			if(index+1U<policy->count)memmove(
				&policy->channels[index],&policy->channels[index+1U],
				(policy->count-index-1U)*sizeof(policy->channels[0])
			);
			policy->count--;
			memset(&policy->channels[policy->count],0,sizeof(policy->channels[0]));
			return 1;
		}
	errno=ENOENT;
	return -1;
}

static int notification_policy_validate(const notification_policy*policy){
	if(!policy||policy->count>NOTIFICATION_CHANNEL_MAX){errno=EINVAL;return -1;}
	for(size_t index=0;index<policy->count;index++)
		if(notification_channel_validate(&policy->channels[index])<0)return -1;
	for(size_t index=0;index<policy->count;index++)
		for(size_t previous=0;previous<index;previous++)
			if(!strcmp(policy->channels[index].app,policy->channels[previous].app)&&
				!strcmp(policy->channels[index].category,policy->channels[previous].category)){
				errno=EINVAL;
				return -1;
			}
	return 0;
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

static int notification_actions_validate(const notification_action*actions,uint32_t count){
	if(count>NOTIFICATION_ACTION_MAX){errno=EINVAL;return -1;}
	for(uint32_t index=0;index<count;index++){
		const notification_action*action=&actions[index];
		if(!notification_string_length(action->name,NOTIFICATION_ACTION_NAME_MAX)||
			notification_string_length(action->name,NOTIFICATION_ACTION_NAME_MAX)>NOTIFICATION_ACTION_NAME_MAX||
			!notification_string_length(action->label,NOTIFICATION_ACTION_LABEL_MAX)||
			notification_string_length(action->label,NOTIFICATION_ACTION_LABEL_MAX)>NOTIFICATION_ACTION_LABEL_MAX){
			errno=EINVAL;
			return -1;
		}
		for(uint32_t previous=0;previous<index;previous++)
			if(!strcmp(action->name,actions[previous].name)){errno=EINVAL;return -1;}
	}
	return 0;
}

int notification_message_validate(const notification_message*message){
	if(!message||message->flags&~NOTIFICATION_FLAGS_VALID||
		message->urgency>NOTIFICATION_URGENCY_CRITICAL||
		message->timeout_ms<NOTIFICATION_TIMEOUT_DEFAULT||
		message->timeout_ms>NOTIFICATION_TIMEOUT_MAX||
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
	return notification_actions_validate(message->actions,message->action_count);
}

static void notification_write_string(ipcbus_writer*writer,const char*key,const char*value){
	if(!value[0])return;
	ipcbus_write_key(writer,key);
	ipcbus_write_string(writer,value);
}

static void notification_write_int(ipcbus_writer*writer,const char*key,int64_t value){
	ipcbus_write_key(writer,key);
	ipcbus_write_int(writer,value);
}

static void notification_write_actions(
	ipcbus_writer*writer,const notification_action*actions,uint32_t count
){
	if(!count)return;
	ipcbus_write_key(writer,"actions");
	ipcbus_write_array_begin(writer);
	for(uint32_t index=0;index<count;index++){
		ipcbus_write_map_begin(writer);
		notification_write_string(writer,"name",actions[index].name);
		notification_write_string(writer,"label",actions[index].label);
		ipcbus_write_map_end(writer);
	}
	ipcbus_write_array_end(writer);
}

static void notification_write_urgency(ipcbus_writer*writer,uint32_t urgency){
	if(urgency>NOTIFICATION_URGENCY_CRITICAL)urgency=NOTIFICATION_URGENCY_NORMAL;
	ipcbus_write_key(writer,"urgency");
	ipcbus_write_string(writer,notification_urgency_names[urgency]);
}

static void notification_write_importance(ipcbus_writer*writer,uint32_t importance){
	if(importance>NOTIFICATION_IMPORTANCE_HIGH)importance=NOTIFICATION_IMPORTANCE_NORMAL;
	ipcbus_write_key(writer,"importance");
	ipcbus_write_string(writer,notification_importance_names[importance]);
}

void notification_channel_write(ipcbus_writer*writer,const notification_channel*channel){
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"app");
	ipcbus_write_string(writer,channel->app);
	ipcbus_write_key(writer,"category");
	ipcbus_write_string(writer,channel->category);
	notification_write_importance(writer,channel->importance);
	if(channel->bypass_dnd){
		ipcbus_write_key(writer,"bypassDnd");
		ipcbus_write_bool(writer,true);
	}
	if(channel->privileged){
		ipcbus_write_key(writer,"privileged");
		ipcbus_write_bool(writer,true);
	}
	ipcbus_write_map_end(writer);
}

void notification_policy_write(ipcbus_writer*writer,const notification_policy*policy){
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"dnd");
	ipcbus_write_bool(writer,policy->dnd);
	ipcbus_write_key(writer,"dndAllowCritical");
	ipcbus_write_bool(writer,policy->dnd_allow_critical);
	ipcbus_write_key(writer,"channels");
	ipcbus_write_array_begin(writer);
	for(size_t index=0;index<policy->count;index++)
		notification_channel_write(writer,&policy->channels[index]);
	ipcbus_write_array_end(writer);
	ipcbus_write_map_end(writer);
}

void notification_message_write(ipcbus_writer*writer,const notification_message*message){
	ipcbus_write_map_begin(writer);
	notification_write_string(writer,"title",message->title);
	notification_write_string(writer,"body",message->body);
	notification_write_string(writer,"app",message->app);
	notification_write_string(writer,"icon",message->icon);
	notification_write_string(writer,"appIcon",message->app_icon);
	notification_write_string(writer,"category",message->category);
	notification_write_string(writer,"hint",message->hint);
	notification_write_urgency(writer,message->urgency);
	if(message->timeout_ms!=NOTIFICATION_TIMEOUT_DEFAULT)
		notification_write_int(writer,"timeout",message->timeout_ms);
	if(message->flags&NOTIFICATION_FLAG_TRANSIENT){
		ipcbus_write_key(writer,"transient");
		ipcbus_write_bool(writer,true);
	}
	if(message->flags&NOTIFICATION_FLAG_WAIT){
		ipcbus_write_key(writer,"wait");
		ipcbus_write_bool(writer,true);
	}
	if(message->flags&NOTIFICATION_FLAG_PORTAL){
		ipcbus_write_key(writer,"portal");ipcbus_write_bool(writer,true);
	}
	if(message->replace_id)notification_write_int(writer,"replaceId",message->replace_id);
	if(message->output!=NOTIFICATION_OUTPUT_DEFAULT)
		notification_write_int(writer,"output",message->output);
	notification_write_actions(writer,message->actions,message->action_count);
	ipcbus_write_map_end(writer);
}

void notification_summary_write(ipcbus_writer*writer,const notification_summary*summary){
	ipcbus_write_map_begin(writer);
	notification_write_int(writer,"id",summary->id);
	notification_write_int(writer,"created",(int64_t)summary->created_ms);
	notification_write_string(writer,"title",summary->title);
	notification_write_string(writer,"body",summary->body);
	notification_write_string(writer,"app",summary->app);
	notification_write_string(writer,"icon",summary->icon);
	notification_write_string(writer,"appIcon",summary->app_icon);
	notification_write_urgency(writer,summary->urgency);
	notification_write_importance(writer,summary->importance);
	if(summary->heads_up){
		ipcbus_write_key(writer,"headsUp");
		ipcbus_write_bool(writer,true);
	}
	if(summary->flags&NOTIFICATION_FLAG_TRANSIENT){
		ipcbus_write_key(writer,"transient");
		ipcbus_write_bool(writer,true);
	}
	if(summary->flags&NOTIFICATION_FLAG_PORTAL){
		ipcbus_write_key(writer,"portal");ipcbus_write_bool(writer,true);
	}
	notification_write_int(writer,"output",summary->output);
	notification_write_actions(writer,summary->actions,summary->action_count);
	ipcbus_write_map_end(writer);
}

/* A string the map may leave out, which then stays as it was: -1 for one too long or not a string. */
static int notification_read_string(ipcbus_view map,const char*key,char*text,size_t capacity){
	ipcbus_view value=ipcbus_view_get(map,key);
	const char*string;
	size_t length;
	if(!value.at)return 0;
	if(!(string=ipcbus_view_string(value,&length))||length>=capacity||memchr(string,0,length)){
		errno=EINVAL;
		return -1;
	}
	memcpy(text,string,length),text[length]=0;
	return 0;
}

static int notification_read_int(
	ipcbus_view map,const char*key,int64_t minimum,int64_t maximum,int64_t*number
){
	ipcbus_view value=ipcbus_view_get(map,key);
	if(!value.at)return 0;
	if(!ipcbus_view_int(value,number)||*number<minimum||*number>maximum){errno=EINVAL;return -1;}
	return 1;
}

static int notification_read_flag(ipcbus_view map,const char*key,uint32_t flag,uint32_t*flags){
	ipcbus_view value=ipcbus_view_get(map,key);
	bool set;
	if(!value.at)return 0;
	if(!ipcbus_view_bool(value,&set)){errno=EINVAL;return -1;}
	if(set)*flags|=flag;
	else *flags&=~flag;
	return 0;
}

static int notification_read_bool(ipcbus_view map,const char*key,bool*value){
	ipcbus_view item=ipcbus_view_get(map,key);
	if(!item.at)return 0;
	if(!ipcbus_view_bool(item,value)){errno=EINVAL;return -1;}
	return 1;
}

static int notification_read_urgency(ipcbus_view map,uint32_t*urgency){
	ipcbus_view value=ipcbus_view_get(map,"urgency");
	const char*name;
	if(!value.at)return 0;
	if((name=ipcbus_view_string(value,NULL)))
		for(uint32_t index=0;index<=NOTIFICATION_URGENCY_CRITICAL;index++)
			if(!strcmp(name,notification_urgency_names[index])){*urgency=index;return 0;}
	errno=EINVAL;
	return -1;
}

static int notification_read_importance(ipcbus_view map,uint32_t*importance){
	ipcbus_view value=ipcbus_view_get(map,"importance");
	const char*name;
	if(!value.at)return 0;
	if((name=ipcbus_view_string(value,NULL)))
		for(uint32_t index=0;index<=NOTIFICATION_IMPORTANCE_HIGH;index++)
			if(!strcmp(name,notification_importance_names[index])){
				*importance=index;
				return 0;
			}
	errno=EINVAL;
	return -1;
}

int notification_channel_read(ipcbus_view value,notification_channel*channel){
	uint32_t importance=NOTIFICATION_IMPORTANCE_NORMAL;
	notification_channel_init(channel);
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP||
		!ipcbus_view_get(value,"app").at||!ipcbus_view_get(value,"category").at||
		!ipcbus_view_get(value,"importance").at||
		notification_read_string(value,"app",channel->app,sizeof(channel->app))<0||
		notification_read_string(
			value,"category",channel->category,sizeof(channel->category)
		)<0||notification_read_importance(value,&importance)<0||
		notification_read_bool(value,"bypassDnd",&channel->bypass_dnd)<0||
		notification_read_bool(value,"privileged",&channel->privileged)<0){
		errno=EINVAL;
		return -1;
	}
	channel->importance=(notification_importance)importance;
	return notification_channel_validate(channel);
}

int notification_policy_read(ipcbus_view value,notification_policy*policy){
	ipcbus_view channels;
	size_t length;
	if(!policy){errno=EINVAL;return -1;}
	notification_policy_init(policy);
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP||
		notification_read_bool(value,"dnd",&policy->dnd)<0||
		notification_read_bool(
			value,"dndAllowCritical",&policy->dnd_allow_critical
		)<0){
		errno=EINVAL;
		return -1;
	}
	channels=ipcbus_view_get(value,"channels");
	if(!channels.at)return notification_policy_validate(policy);
	if(ipcbus_view_type(channels)!=IPCBUS_TYPE_ARRAY){
		errno=EINVAL;
		return -1;
	}
	length=ipcbus_view_count(channels);
	if(length>NOTIFICATION_CHANNEL_MAX){errno=EINVAL;return -1;}
	for(size_t index=0;index<length;index++)
		if(notification_channel_read(
			ipcbus_view_at(channels,index),&policy->channels[index]
		)<0)return -1;
	policy->count=length;
	return notification_policy_validate(policy);
}

static int notification_read_actions(ipcbus_view map,notification_action*actions,uint32_t*count){
	ipcbus_view list=ipcbus_view_get(map,"actions");
	size_t length;
	*count=0;
	if(!list.at)return 0;
	length=ipcbus_view_count(list);
	if(ipcbus_view_type(list)!=IPCBUS_TYPE_ARRAY||length>NOTIFICATION_ACTION_MAX){errno=EINVAL;return -1;}
	for(size_t index=0;index<length;index++){
		ipcbus_view item=ipcbus_view_at(list,index);
		notification_action*action=&actions[index];
		memset(action,0,sizeof(*action));
		if(ipcbus_view_type(item)!=IPCBUS_TYPE_MAP||
			notification_read_string(item,"name",action->name,sizeof(action->name))<0||
			notification_read_string(item,"label",action->label,sizeof(action->label))<0){
			errno=EINVAL;
			return -1;
		}
	}
	*count=(uint32_t)length;
	return notification_actions_validate(actions,*count);
}

int notification_output_read(ipcbus_view request,uint32_t*output){
	int64_t number;
	int result;
	*output=NOTIFICATION_OUTPUT_DEFAULT;
	if(!request.at||ipcbus_view_is_null(request))return 0;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	if((result=notification_read_int(request,"output",0,UINT32_MAX,&number))<0)return -1;
	if(result)*output=(uint32_t)number;
	return 0;
}

int notification_message_read(ipcbus_view value,notification_message*message){
	uint32_t urgency=NOTIFICATION_URGENCY_NORMAL;
	int64_t number;
	int result;
	notification_message_init(message);
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	if(notification_read_string(value,"title",message->title,sizeof(message->title))<0||
		notification_read_string(value,"body",message->body,sizeof(message->body))<0||
		notification_read_string(value,"app",message->app,sizeof(message->app))<0||
		notification_read_string(value,"icon",message->icon,sizeof(message->icon))<0||
		notification_read_string(value,"appIcon",message->app_icon,sizeof(message->app_icon))<0||
		notification_read_string(value,"category",message->category,sizeof(message->category))<0||
		notification_read_string(value,"hint",message->hint,sizeof(message->hint))<0||
		notification_read_urgency(value,&urgency)<0||
		notification_read_flag(value,"transient",NOTIFICATION_FLAG_TRANSIENT,&message->flags)<0||
		notification_read_flag(value,"wait",NOTIFICATION_FLAG_WAIT,&message->flags)<0||
		notification_read_flag(value,"portal",NOTIFICATION_FLAG_PORTAL,&message->flags)<0||
		notification_read_actions(value,message->actions,&message->action_count)<0||
		notification_output_read(value,&message->output)<0)return -1;
	message->urgency=(notification_urgency)urgency;
	if((result=notification_read_int(
		value,"timeout",NOTIFICATION_TIMEOUT_DEFAULT,NOTIFICATION_TIMEOUT_MAX,&number
	))<0)return -1;
	if(result)message->timeout_ms=(int32_t)number;
	if((result=notification_read_int(value,"replaceId",0,UINT32_MAX,&number))<0)return -1;
	if(result)message->replace_id=(uint32_t)number;
	return notification_message_validate(message);
}

int notification_summary_read(ipcbus_view value,notification_summary*summary){
	int64_t number;
	memset(summary,0,sizeof(*summary));
	summary->urgency=NOTIFICATION_URGENCY_NORMAL;
	summary->importance=NOTIFICATION_IMPORTANCE_NORMAL;
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP||
		notification_read_int(value,"id",1,UINT32_MAX,&number)<=0){errno=EPROTO;return -1;}
	summary->id=(uint32_t)number;
	if(notification_read_int(value,"created",0,INT64_MAX,&number)>0)summary->created_ms=(uint64_t)number;
	if(notification_read_int(value,"output",0,UINT32_MAX,&number)<=0){errno=EPROTO;return -1;}
	summary->output=(uint32_t)number;
	if(notification_read_string(value,"title",summary->title,sizeof(summary->title))<0||
		notification_read_string(value,"body",summary->body,sizeof(summary->body))<0||
		notification_read_string(value,"app",summary->app,sizeof(summary->app))<0||
		notification_read_string(value,"icon",summary->icon,sizeof(summary->icon))<0||
		notification_read_string(value,"appIcon",summary->app_icon,sizeof(summary->app_icon))<0||
		notification_read_urgency(value,&summary->urgency)<0||
		notification_read_importance(value,&summary->importance)<0||
		notification_read_bool(value,"headsUp",&summary->heads_up)<0||
		notification_read_flag(value,"transient",NOTIFICATION_FLAG_TRANSIENT,&summary->flags)<0||
		notification_read_flag(value,"portal",NOTIFICATION_FLAG_PORTAL,&summary->flags)<0||
		notification_read_actions(value,summary->actions,&summary->action_count)<0||
		!summary->title[0]){
		errno=EPROTO;
		return -1;
	}
	return 0;
}
