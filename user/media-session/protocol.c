/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<string.h>
#include"media-session-private.h"

static const struct{
	const char*name;
	uint32_t value;
}states[]={
	{"playing",AUX_MEDIASESSION_STATE_PLAYING},
	{"paused",AUX_MEDIASESSION_STATE_PAUSED},
	{"stopped",AUX_MEDIASESSION_STATE_STOPPED},
};

static const struct{
	const char*name;
	uint32_t value;
}actions[]={
	{"play",AUX_MEDIASESSION_ACTION_PLAY},
	{"pause",AUX_MEDIASESSION_ACTION_PAUSE},
	{"stop",AUX_MEDIASESSION_ACTION_STOP},
	{"next",AUX_MEDIASESSION_ACTION_NEXT},
	{"previous",AUX_MEDIASESSION_ACTION_PREVIOUS},
};

static size_t bounded_length(const char*string,size_t maximum){
	size_t length=0;
	if(!string)return maximum+1U;
	while(length<=maximum&&string[length])length++;
	return length;
}

const char*media_session_state_name(uint32_t state){
	for(size_t i=0;i<sizeof(states)/sizeof(states[0]);i++)
		if(states[i].value==state)return states[i].name;
	return NULL;
}

uint32_t media_session_state_value(const char*name,size_t length){
	if(!name)return AUX_MEDIASESSION_STATE_UNKNOWN;
	for(size_t i=0;i<sizeof(states)/sizeof(states[0]);i++)
		if(strlen(states[i].name)==length&&
		   !memcmp(states[i].name,name,length))return states[i].value;
	return AUX_MEDIASESSION_STATE_UNKNOWN;
}

const char*media_session_action_name(uint32_t action){
	for(size_t i=0;i<sizeof(actions)/sizeof(actions[0]);i++)
		if(actions[i].value==action)return actions[i].name;
	return NULL;
}

uint32_t media_session_action_value(const char*name,size_t length){
	if(!name)return 0;
	for(size_t i=0;i<sizeof(actions)/sizeof(actions[0]);i++)
		if(strlen(actions[i].name)==length&&
		   !memcmp(actions[i].name,name,length))return actions[i].value;
	return 0;
}

void aux_mediasession_info_init(aux_mediasession_info*info,
	const char*title,uint32_t state,uint32_t actions){
	if(!info)return;
	memset(info,0,sizeof(*info));
	if(title)strlcpy(info->title,title,sizeof(info->title));
	info->state=state;
	info->actions=actions;
}

int media_session_info_validate(const aux_mediasession_info*info){
	size_t length;
	if(!info)return EINVAL;
	length=bounded_length(info->title,AUX_MEDIASESSION_TITLE_MAX);
	if(!length||length>AUX_MEDIASESSION_TITLE_MAX)return EINVAL;
	if(!media_session_state_name(info->state))return EINVAL;
	if(!info->actions||(info->actions&~AUX_MEDIASESSION_ACTION_ALL))return EINVAL;
	return 0;
}

static void info_fields(ipcbus_writer*writer,const aux_mediasession_info*info){
	ipcbus_write_key(writer,"title");
	ipcbus_write_string(writer,info->title);
	ipcbus_write_key(writer,"state");
	ipcbus_write_string(writer,media_session_state_name(info->state));
	ipcbus_write_key(writer,"actions");
	ipcbus_write_array_begin(writer);
	for(size_t i=0;i<sizeof(actions)/sizeof(actions[0]);i++)
		if(info->actions&actions[i].value)
			ipcbus_write_string(writer,actions[i].name);
	ipcbus_write_array_end(writer);
}

void media_session_info_write(ipcbus_writer*writer,
	const aux_mediasession_info*info){
	ipcbus_write_map_begin(writer);
	if(info)info_fields(writer,info);
	ipcbus_write_map_end(writer);
}

int media_session_info_read(ipcbus_view value,aux_mediasession_info*info){
	const char*title,*state;
	ipcbus_view list,item;
	size_t length,count;
	uint32_t actions_mask=0,action;
	if(!info||ipcbus_view_type(value)!=IPCBUS_TYPE_MAP)return EINVAL;
	memset(info,0,sizeof(*info));
	title=ipcbus_view_string(ipcbus_view_get(value,"title"),&length);
	if(!title||!length||length>AUX_MEDIASESSION_TITLE_MAX)return EINVAL;
	memcpy(info->title,title,length);
	info->title[length]=0;
	state=ipcbus_view_string(ipcbus_view_get(value,"state"),&length);
	info->state=media_session_state_value(state,length);
	if(!info->state)return EINVAL;
	list=ipcbus_view_get(value,"actions");
	if(ipcbus_view_type(list)!=IPCBUS_TYPE_ARRAY)return EINVAL;
	count=ipcbus_view_count(list);
	if(!count||count>sizeof(actions)/sizeof(actions[0]))return EINVAL;
	for(size_t i=0;i<count;i++){
		const char*name;
		item=ipcbus_view_at(list,i);
		name=ipcbus_view_string(item,&length);
		action=media_session_action_value(name,length);
		if(!action||(actions_mask&action))return EINVAL;
		actions_mask|=action;
	}
	info->actions=actions_mask;
	return 0;
}

void media_session_current_write(ipcbus_writer*writer,
	const media_session_owner*owner){
	ipcbus_write_map_begin(writer);
	if(owner){
		ipcbus_write_key(writer,"id");
		ipcbus_write_int(writer,(int64_t)owner->id);
		ipcbus_write_key(writer,"path");
		ipcbus_write_string(writer,owner->path);
		info_fields(writer,&owner->info);
	}
	ipcbus_write_map_end(writer);
}

int media_session_current_read(ipcbus_view value,
	aux_mediasession_current*current){
	const char*path;
	size_t length;
	int64_t id;
	if(!current||ipcbus_view_type(value)!=IPCBUS_TYPE_MAP)return EINVAL;
	memset(current,0,sizeof(*current));
	if(!ipcbus_view_count(value))return 0;
	if(!ipcbus_view_int(ipcbus_view_get(value,"id"),&id)||id<=0)return EPROTO;
	path=ipcbus_view_string(ipcbus_view_get(value,"path"),&length);
	if(!path||!length||length>=sizeof(current->path))return EPROTO;
	memcpy(current->path,path,length);
	current->path[length]=0;
	current->id=(uint64_t)id;
	if(media_session_info_read(value,&current->info))return EPROTO;
	current->present=true;
	return 0;
}
