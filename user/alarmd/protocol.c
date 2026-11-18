/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"alarmd.h"
#include<errno.h>
#include<string.h>

static bool alarmd_text_valid(const char*text,size_t length){
	if(!text||!length)return true;
	for(size_t index=0;index<length;index++)
		if((unsigned char)text[index]<0x20||text[index]==0x7f)return false;
	return true;
}

int alarmd_alarm_validate(const alarmd_alarm*alarm){
	if(!alarm)return EINVAL;
	size_t name_length=strnlen(alarm->name,sizeof(alarm->name));
	size_t label_length=strnlen(alarm->label,sizeof(alarm->label));
	if(!name_length||name_length>ALARMD_NAME_MAX||label_length>ALARMD_LABEL_MAX||
		alarm->unix_sec<0||alarm->owner_uid>INT64_MAX||
		!alarmd_text_valid(alarm->name,name_length)||
		!alarmd_text_valid(alarm->label,label_length))return EINVAL;
	return 0;
}

void alarmd_alarm_write(ipcbus_writer*writer,const alarmd_alarm*alarm){
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"id");ipcbus_write_int(writer,(int64_t)alarm->id);
	ipcbus_write_key(writer,"name");ipcbus_write_string(writer,alarm->name);
	ipcbus_write_key(writer,"label");ipcbus_write_string(writer,alarm->label);
	ipcbus_write_key(writer,"owner");ipcbus_write_int(writer,(int64_t)alarm->owner_uid);
	ipcbus_write_key(writer,"unix_sec");ipcbus_write_int(writer,alarm->unix_sec);
	ipcbus_write_key(writer,"created_unix_sec");ipcbus_write_int(writer,alarm->created_unix_sec);
	ipcbus_write_key(writer,"sequence");ipcbus_write_int(writer,(int64_t)alarm->sequence);
	ipcbus_write_map_end(writer);
}

static int alarmd_read_string(ipcbus_view map,const char*key,char*text,size_t capacity){
	ipcbus_view value=ipcbus_view_get(map,key);
	const char*string;
	size_t length;
	if(!value.at)return 0;
	if(!(string=ipcbus_view_string(value,&length))||length>=capacity||memchr(string,0,length)||
		!alarmd_text_valid(string,length)){
		errno=EINVAL;
		return -1;
	}
	memcpy(text,string,length),text[length]=0;
	return 0;
}

static int alarmd_read_int(ipcbus_view map,const char*key,int64_t*number){
	ipcbus_view value=ipcbus_view_get(map,key);
	if(!value.at||!ipcbus_view_int(value,number)){errno=EINVAL;return -1;}
	return 0;
}

int alarmd_alarm_read(ipcbus_view value,alarmd_alarm*alarm){
	int64_t number;
	memset(alarm,0,sizeof(*alarm));
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	if(alarmd_read_int(value,"id",&number)||number<=0){errno=EINVAL;return -1;}
	alarm->id=(uint64_t)number;
	if(alarmd_read_int(value,"unix_sec",&alarm->unix_sec)||alarmd_read_int(value,"created_unix_sec",&alarm->created_unix_sec)||
		alarmd_read_int(value,"sequence",&number)){errno=EINVAL;return -1;}
	alarm->sequence=(uint64_t)number;
	if(alarmd_read_string(value,"name",alarm->name,sizeof(alarm->name))||
		alarmd_read_string(value,"label",alarm->label,sizeof(alarm->label))||
		alarmd_read_int(value,"owner",&number)||number<0)return -1;
	alarm->owner_uid=(uint64_t)number;
	return alarmd_alarm_validate(alarm);
}

static int alarmd_client_call(int bus,const char*path,const char*name,ipcbus_writer*writer,ipcbus_result*result){
	int status;
	if(writer->error){
		errno=writer->error;
		ipcbus_writer_fini(writer);
		return -1;
	}
	status=ipcbus_call_method_writer(bus,path,name,writer,result);
	ipcbus_writer_fini(writer);
	if(status<0)return -1;
	if(result->status<0){
		errno=-result->status;
		ipcbus_result_release(bus,result);
		return -1;
	}
	return 0;
}

int alarmd_client_set(int bus,const char*path,const alarmd_alarm*alarm,uint64_t*id){
	ipcbus_writer writer;
	ipcbus_result result={0};
	ipcbus_view value;
	int64_t number;
	if(bus<0||!path||alarmd_alarm_validate(alarm)){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,alarm->name);
	ipcbus_write_key(&writer,"label");ipcbus_write_string(&writer,alarm->label);
	ipcbus_write_key(&writer,"unix_sec");ipcbus_write_int(&writer,alarm->unix_sec);
	ipcbus_write_map_end(&writer);
	if(alarmd_client_call(bus,path,"Set",&writer,&result)<0)return -1;
	value=result.value;
	if(!ipcbus_view_int(ipcbus_view_get(value,"id"),&number)||number<=0){
		ipcbus_result_release(bus,&result);
		errno=EPROTO;
		return -1;
	}
	if(id)*id=(uint64_t)number;
	ipcbus_result_release(bus,&result);
	return 0;
}

int alarmd_client_cancel(int bus,const char*path,uint64_t id){
	ipcbus_writer writer;
	ipcbus_result result={0};
	if(bus<0||!path||!id){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,(int64_t)id);
	ipcbus_write_map_end(&writer);
	return alarmd_client_call(bus,path,"Cancel",&writer,&result);
}

int alarmd_client_list(int bus,const char*path,alarmd_alarm*alarms,size_t capacity,size_t*count){
	ipcbus_writer writer;
	ipcbus_result result={0};
	size_t length;
	if(bus<0||!path||!count||(capacity&&!alarms)){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);ipcbus_write_map_end(&writer);
	if(alarmd_client_call(bus,path,"List",&writer,&result)<0)return -1;
	if(ipcbus_view_type(result.value)!=IPCBUS_TYPE_ARRAY){
		ipcbus_result_release(bus,&result);
		errno=EPROTO;
		return -1;
	}
	length=ipcbus_view_count(result.value);
	if(length>capacity)length=capacity;
	for(size_t index=0;index<length;index++)
		if(alarmd_alarm_read(ipcbus_view_at(result.value,index),&alarms[index])<0){
			ipcbus_result_release(bus,&result);
			return -1;
		}
	ipcbus_result_release(bus,&result);
	*count=length;
	return 0;
}

int alarmd_client_watch(int bus,const char*path,ipcbus_event_cb callback,void*userdata){
	if(bus<0||!path||!callback){errno=EINVAL;return -1;}
	return ipcbus_subscribe(bus,path,"Events",callback,userdata);
}

typedef struct alarmd_async_call{
	alarmd_alarm*alarms;
	size_t capacity;
	size_t*count;
	uint64_t*id;
}alarmd_async_call;

static void alarmd_client_done(int bus,int async,const ipcbus_message*message,void*userdata){
	alarmd_async_call*state=userdata;
	(void)bus,(void)async;
	if(message->error||message->status<0){free(state);return;}
	if(state->id){
		int64_t value;
		if(ipcbus_view_int(ipcbus_view_get(message->value,"id"),&value)&&value>0)
			*state->id=(uint64_t)value;
	}
	if(state->count){
		size_t length=ipcbus_view_type(message->value)==IPCBUS_TYPE_ARRAY?
			ipcbus_view_count(message->value):0;
		if(length>state->capacity)length=state->capacity;
		for(size_t index=0;index<length;index++)
			(void)alarmd_alarm_read(ipcbus_view_at(message->value,index),&state->alarms[index]);
		*state->count=length;
	}
	free(state);
}

static int alarmd_client_call_async(
	int bus,const char*path,const char*name,ipcbus_writer*writer,alarmd_async_call*state
){
	int call;
	if(writer->error){
		errno=writer->error;
		ipcbus_writer_fini(writer);
		free(state);
		return -1;
	}
	call=ipcbus_call_method_async_writer(bus,path,name,writer,0,alarmd_client_done,state);
	ipcbus_writer_fini(writer);
	if(call<0){free(state);return -1;}
	return call;
}

int alarmd_client_set_async(int bus,const char*path,const alarmd_alarm*alarm,uint64_t*id){
	ipcbus_writer writer;
	alarmd_async_call*state;
	if(bus<0||!path||alarmd_alarm_validate(alarm)){errno=EINVAL;return -1;}
	if(!(state=calloc(1,sizeof(*state))))return -1;
	state->id=id;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,alarm->name);
	ipcbus_write_key(&writer,"label");ipcbus_write_string(&writer,alarm->label);
	ipcbus_write_key(&writer,"unix_sec");ipcbus_write_int(&writer,alarm->unix_sec);
	ipcbus_write_map_end(&writer);
	return alarmd_client_call_async(bus,path,"Set",&writer,state);
}

int alarmd_client_cancel_async(int bus,const char*path,uint64_t id){
	ipcbus_writer writer;
	alarmd_async_call*state;
	if(bus<0||!path||!id){errno=EINVAL;return -1;}
	if(!(state=calloc(1,sizeof(*state))))return -1;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,(int64_t)id);
	ipcbus_write_map_end(&writer);
	return alarmd_client_call_async(bus,path,"Cancel",&writer,state);
}

int alarmd_client_list_async(int bus,const char*path,alarmd_alarm*alarms,size_t capacity,size_t*count){
	ipcbus_writer writer;
	alarmd_async_call*state;
	if(bus<0||!path||!count||(capacity&&!alarms)){errno=EINVAL;return -1;}
	if(!(state=calloc(1,sizeof(*state))))return -1;
	state->alarms=alarms,state->capacity=capacity,state->count=count;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);ipcbus_write_map_end(&writer);
	return alarmd_client_call_async(bus,path,"List",&writer,state);
}
