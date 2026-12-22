/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<string.h>
#include<linux/input.h>
#include"media-session-private.h"

#define INPUT_COLLECTION "/kernel/input"
#define INPUT_PAGE_LIMIT 64
#define INPUT_PAGE_MAX 8
#define INPUT_OBJECT_MAX 64U

void media_session_input_collection_event(int bus,int subscription,
	const ipcbus_message*msg,void*private){
	media_session*service=private;
	(void)bus;(void)subscription;
	if(!service||!msg)return;
	if(msg->type==IPCBUS_MSG_UP||msg->type==IPCBUS_MSG_EVENT||
	   msg->type==IPCBUS_MSG_LOST||
	   msg->type==IPCBUS_MSG_HANGUP){
		service->next_input_scan=0;
		service->input_retry_ms=0;
	}
}

/*
 * After a scan: a failed one is tried again, each time later, until the
 * wait passes the most it may be. Then, as after a good one, only a change
 * of the devices starts another.
 */
void media_session_input_scanned(media_session*service,bool failed,
	uint64_t now){
	unsigned retry=0;
	service->input_scans++;
	if(failed)retry=service->input_retry_ms?service->input_retry_ms*2U:
		MEDIA_SESSION_INPUT_RETRY_MS;
	if(retry>MEDIA_SESSION_INPUT_RETRY_MAX_MS)retry=0;
	service->input_retry_ms=retry;
	service->next_input_scan=retry?now+(uint64_t)retry*1000000ULL:UINT64_MAX;
}

static bool media_key(unsigned code){
	return code==KEY_PLAYPAUSE||code==KEY_NEXTSONG||
		code==KEY_PREVIOUSSONG||code==KEY_STOPCD;
}

static int empty_call(int bus,const char*path,const char*name){
	ipcbus_writer writer;
	ipcbus_result result={0};
	int r,status;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	result.timeout_ms=2000;
	r=ipcbus_call_method_writer(bus,path,name,&writer,&result);
	ipcbus_writer_fini(&writer);
	if(r<0)return -1;
	status=result.status;
	if(status<0)errno=-status;
	ipcbus_result_release(bus,&result);
	return status<0?-1:0;
}

static int list_objects(int bus,char objects[][MEDIA_SESSION_INPUT_OBJECT_MAX],
	size_t capacity,size_t*count){
	char path[MEDIA_SESSION_INPUT_OBJECT_MAX]={0};
	int64_t generation=0;
	size_t used=0;
	for(unsigned page=0;page<INPUT_PAGE_MAX;page++){
		ipcbus_writer writer;
		ipcbus_result result={0};
		ipcbus_view entries,next;
		const char*value;
		int64_t next_generation;
		int r;
		size_t length;
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		if(path[0]){
			ipcbus_write_key(&writer,"cursor");
			ipcbus_write_map_begin(&writer);
			ipcbus_write_key(&writer,"generation");
			ipcbus_write_int(&writer,generation);
			ipcbus_write_key(&writer,"path");
			ipcbus_write_string(&writer,path);
			ipcbus_write_map_end(&writer);
		}
		ipcbus_write_key(&writer,"limit");
		ipcbus_write_int(&writer,INPUT_PAGE_LIMIT);
		ipcbus_write_map_end(&writer);
		result.timeout_ms=2000;
		r=ipcbus_call_method_writer(bus,INPUT_COLLECTION,"ListPage",
			&writer,&result);
		ipcbus_writer_fini(&writer);
		if(r<0)return -1;
		if(result.status<0){
			errno=-result.status;
			ipcbus_result_release(bus,&result);
			return -1;
		}
		entries=ipcbus_view_get(result.value,"entries");
		if(ipcbus_view_type(entries)!=IPCBUS_TYPE_ARRAY){
			ipcbus_result_release(bus,&result);
			return errno=EPROTO,-1;
		}
		for(size_t i=0;i<ipcbus_view_count(entries)&&used<capacity;i++){
			ipcbus_view entry=ipcbus_view_at(entries,i);
			value=ipcbus_view_string(ipcbus_view_get(entry,"path"),&length);
			if(!value||!length||length>=MEDIA_SESSION_INPUT_OBJECT_MAX){
				ipcbus_result_release(bus,&result);
				return errno=EPROTO,-1;
			}
			memcpy(objects[used],value,length);
			objects[used][length]=0;
			used++;
		}
		next=ipcbus_view_get(result.value,"next");
		if(ipcbus_view_is_null(next)||!next.at){
			ipcbus_result_release(bus,&result);
			*count=used;
			return 0;
		}
		if(!ipcbus_view_int(ipcbus_view_get(next,"generation"),
		   &next_generation)||next_generation<0){
			ipcbus_result_release(bus,&result);
			return errno=EPROTO,-1;
		}
		value=ipcbus_view_string(ipcbus_view_get(next,"path"),&length);
		if(!value||!length||length>=sizeof(path)){
			ipcbus_result_release(bus,&result);
			return errno=EPROTO,-1;
		}
		memcpy(path,value,length);
		path[length]=0;
		generation=next_generation;
		ipcbus_result_release(bus,&result);
	}
	*count=used;
	return 0;
}

static int object_has_media_keys(int bus,const char*object,bool*out){
	ipcbus_writer writer;
	ipcbus_result result={0};
	ipcbus_view row,codes;
	bool found=false;
	int r;
	*out=false;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"name");
	ipcbus_write_string(&writer,"SupportedEvents");
	ipcbus_write_map_end(&writer);
	result.timeout_ms=2000;
	r=ipcbus_call_method_writer(bus,object,"Snapshot",&writer,&result);
	ipcbus_writer_fini(&writer);
	if(r<0)return -1;
	if(result.status<0){
		ipcbus_result_release(bus,&result);
		return errno=-result.status,-1;
	}
	if(ipcbus_view_type(result.value)!=IPCBUS_TYPE_ARRAY){
		ipcbus_result_release(bus,&result);
		return errno=EPROTO,-1;
	}
	for(size_t i=0;i<ipcbus_view_count(result.value)&&!found;i++){
		int64_t type,code;
		row=ipcbus_view_at(result.value,i);
		if(!ipcbus_view_int(ipcbus_view_get(row,"type"),&type)||
		   type!=EV_KEY)continue;
		codes=ipcbus_view_get(row,"codes");
		if(ipcbus_view_type(codes)!=IPCBUS_TYPE_ARRAY)continue;
		for(size_t n=0;n<ipcbus_view_count(codes);n++)
			if(ipcbus_view_int(ipcbus_view_at(codes,n),&code)&&
			   code>=0&&code<=KEY_MAX&&media_key((unsigned)code)){
				found=true;
				break;
		}
	}
	ipcbus_result_release(bus,&result);
	*out=found;
	return 0;
}

int media_session_input_object_find(int bus,char*object,size_t size){
	static char objects[INPUT_OBJECT_MAX][MEDIA_SESSION_INPUT_OBJECT_MAX];
	size_t count=0;
	if(!bus||!object||!size)return errno=EINVAL,-1;
	if(list_objects(bus,objects,INPUT_OBJECT_MAX,&count)<0)return -1;
	for(size_t i=0;i<count;i++){
		bool media;
		if(object_has_media_keys(bus,objects[i],&media)<0)continue;
		if(media){
			if(strlen(objects[i])>=size)return errno=ENAMETOOLONG,-1;
			strlcpy(object,objects[i],size);
			return 0;
		}
	}
	return errno=ENODEV,-1;
}

static void input_event(int bus,int subscription,const ipcbus_message*msg,
	void*private){
	media_session_input*input=private;
	int64_t type,code,value;
	(void)bus;(void)subscription;
	if(!input||!input->used)return;
	if(msg->type==IPCBUS_MSG_HANGUP){
		input->removed=true;
		return;
	}
	// keys were dropped, not the device: resync and keep this session
	if(msg->type==IPCBUS_MSG_LOST){
		input->lost=true;
		return;
	}
	if(msg->type!=IPCBUS_MSG_EVENT)return;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"type"),&type)||
	   !ipcbus_view_int(ipcbus_view_get(msg->value,"code"),&code)||
	   !ipcbus_view_int(ipcbus_view_get(msg->value,"value"),&value)||
	   type!=EV_KEY||value!=1||code<0||code>KEY_MAX)return;
	if(media_key((unsigned)code))
		media_session_key(input->service,(uint16_t)code);
}

static int configure_session(media_session_input*input){
	ipcbus_writer writer;
	int error;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"clock");
	ipcbus_write_string(&writer,"monotonic");
	ipcbus_write_key(&writer,"event_masks");
	ipcbus_write_array_begin(&writer);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"type");
	ipcbus_write_int(&writer,EV_KEY);
	ipcbus_write_key(&writer,"codes");
	ipcbus_write_array_begin(&writer);
	ipcbus_write_int(&writer,KEY_PLAYPAUSE);
	ipcbus_write_int(&writer,KEY_NEXTSONG);
	ipcbus_write_int(&writer,KEY_PREVIOUSSONG);
	ipcbus_write_int(&writer,KEY_STOPCD);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	error=ipcbus_write_property_writer(input->service->bus,input->path,
		"Configuration",&writer);
	ipcbus_writer_fini(&writer);
	return error;
}

static int resync_session(media_session_input*input){
	ipcbus_writer writer;
	ipcbus_result result={0};
	int r,status;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"types");
	ipcbus_write_array_begin(&writer);
	ipcbus_write_int(&writer,EV_KEY);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	result.timeout_ms=2000;
	r=ipcbus_call_method_writer(input->service->bus,input->path,"Resync",
		&writer,&result);
	ipcbus_writer_fini(&writer);
	if(r<0)return -1;
	status=result.status;
	ipcbus_result_release(input->service->bus,&result);
	if(status<0)return errno=-status,-1;
	return 0;
}

static int open_session(media_session*service,const char*object,
	media_session_input*input){
	ipcbus_writer writer;
	ipcbus_result result={0};
	const char*path;
	bool have_session=false;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	result.timeout_ms=2000;
	r=ipcbus_call_method_writer(service->bus,object,"Open",&writer,&result);
	ipcbus_writer_fini(&writer);
	if(r<0)return -1;
	if(result.status<0){errno=-result.status;r=-1;goto out;}
	path=ipcbus_view_string(ipcbus_view_get(result.value,"path"),NULL);
	if(!path||!*path||strlen(path)>=sizeof(input->path)){
		errno=EPROTO;
		r=-1;
		goto out;
	}
	strlcpy(input->path,path,sizeof(input->path));
	strlcpy(input->object,object,sizeof(input->object));
	have_session=true;
	input->subscription=ipcbus_subscribe(service->bus,input->path,"Events",
		input_event,input);
	if(input->subscription<0){r=-1;goto out;}
	if(configure_session(input)){
		r=-1;
		goto fail_session;
	}
	input->used=true;
	input->removed=false;
	have_session=false;
	r=0;
	goto out;
fail_session:
	ipcbus_close(input->subscription);
	input->subscription=-1;
	have_session=true;
out:
	if(have_session)(void)empty_call(service->bus,input->path,"Revoke");
	if(r<0)input->path[0]=input->object[0]=0;
	ipcbus_result_release(service->bus,&result);
	return r;
}

int media_session_inputs_scan(media_session*service){
	static char objects[INPUT_OBJECT_MAX][MEDIA_SESSION_INPUT_OBJECT_MAX];
	size_t count=0;
	int error=0;
	if(!service||service->bus<0)return errno=EINVAL,-1;
	if(list_objects(service->bus,objects,INPUT_OBJECT_MAX,&count)<0)
		return -1;
	for(size_t i=0;i<count;i++){
		media_session_input*input=NULL;
		bool media=false,tracked=false;
		for(size_t n=0;n<MEDIA_SESSION_INPUT_MAX;n++)
			if(service->inputs[n].used&&
			   !strcmp(service->inputs[n].object,objects[i])){
				tracked=true;
				break;
			}
		if(tracked)continue;
		if(object_has_media_keys(service->bus,objects[i],&media)<0){
			error=errno;
			continue;
		}
		if(!media)continue;
		for(size_t n=0;n<MEDIA_SESSION_INPUT_MAX;n++)
			if(!service->inputs[n].used){input=&service->inputs[n];break;}
		if(!input)break;
		memset(input,0,sizeof(*input));
		input->subscription=-1;
		input->service=service;
		if(open_session(service,objects[i],input)<0){
			error=errno?:EIO;
			memset(input,0,sizeof(*input));
			input->subscription=-1;
		}
	}
	return error?errno=error,-1:0;
}

void media_session_inputs_reap(media_session*service){
	if(!service)return;
	for(size_t i=0;i<MEDIA_SESSION_INPUT_MAX;i++){
		media_session_input*input=&service->inputs[i];
		if(!input->used)continue;
		if(input->lost){
			input->lost=false;
			if(resync_session(input)<0)input->removed=true;
		}
		if(!input->removed&&input->subscription>=0)continue;
		if(input->subscription>=0)(void)ipcbus_close(input->subscription);
		(void)empty_call(service->bus,input->path,"Revoke");
		memset(input,0,sizeof(*input));
		input->subscription=-1;
		// only the session may be gone, and its place is free
		service->next_input_scan=0;
	}
}

void media_session_inputs_close(media_session*service){
	if(!service)return;
	for(size_t i=0;i<MEDIA_SESSION_INPUT_MAX;i++){
		media_session_input*input=&service->inputs[i];
		if(!input->used)continue;
		if(input->subscription>=0)(void)ipcbus_close(input->subscription);
		(void)empty_call(service->bus,input->path,"Revoke");
		memset(input,0,sizeof(*input));
		input->subscription=-1;
	}
}
