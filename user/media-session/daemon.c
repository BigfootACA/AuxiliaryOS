/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<poll.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<linux/input.h>
#include"media-session-private.h"

enum{
	SERVICE_METHOD_CREATE,
	SERVICE_METHOD_FOCUS,
#ifdef MEDIA_SESSION_TEST
	SERVICE_METHOD_TEST_FAIL,
	SERVICE_METHOD_TEST_INPUT,
#endif
};

enum{
	SESSION_METHOD_CLOSE,
	SESSION_METHOD_PLAY,
	SESSION_METHOD_PAUSE,
	SESSION_METHOD_STOP,
	SESSION_METHOD_NEXT,
	SESSION_METHOD_PREVIOUS,
};

static void session_dispose(media_session_owner*owner){
	if(!owner)return;
	for(size_t i=0;i<MEDIA_SESSION_METHODS+1U;i++){
		if(owner->methods[i]>=0)ipcbus_close(owner->methods[i]);
		owner->methods[i]=-1;
	}
	if(owner->state_prop>=0)ipcbus_close(owner->state_prop);
	if(owner->events>=0)ipcbus_close(owner->events);
	if(owner->focus_watch>=0)ipcbus_close(owner->focus_watch);
	if(owner->lease_fd>=0)close(owner->lease_fd);
	owner->state_prop=owner->events=owner->focus_watch=owner->lease_fd=-1;
	memset(owner,0,sizeof(*owner));
	for(size_t i=0;i<MEDIA_SESSION_METHODS+1U;i++)owner->methods[i]=-1;
}

static void announce(media_session*service,const char*event,
	const char*path,uint64_t id){
	ipcbus_writer writer;
	if(!service||service->changed<0)return;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"event");
	ipcbus_write_string(&writer,event);
	ipcbus_write_key(&writer,"path");
	ipcbus_write_string(&writer,path?path:"");
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,(int64_t)id);
	ipcbus_write_map_end(&writer);
	(void)ipcbus_send_channel_writer(service->changed,&writer);
	ipcbus_writer_fini(&writer);
}

static void publish_current(media_session*service){
	ipcbus_writer writer;
	if(!service||service->current_prop<0)return;
	ipcbus_writer_init(&writer,NULL,0);
	media_session_current_write(&writer,service->current);
	(void)ipcbus_property_set_writer(service->current_prop,&writer);
	ipcbus_writer_fini(&writer);
}

static void choose_focus(media_session*service){
	media_session_owner*best=NULL;
	if(!service)return;
	for(size_t state=AUX_MEDIASESSION_STATE_PLAYING;
	    state<=AUX_MEDIASESSION_STATE_PAUSED;state++){
		for(size_t i=0;i<MEDIA_SESSION_MAX;i++){
			media_session_owner*owner=&service->sessions[i];
			if(!owner->used||owner->closing||!owner->audio_focus||
			   owner->info.state!=state)continue;
			if(!best||owner->last_active>best->last_active)best=owner;
		}
		if(best)break;
	}
	service->current=best;
}

static int focus_value(const char*state,size_t length,bool*active){
	bool value;
	if(!state)return EINVAL;
	if(length==6&&!memcmp(state,"active",6))value=true;
	else if((length==8&&!memcmp(state,"inactive",8))||
		(length==6&&!memcmp(state,"ducked",6))||
		(length==9&&!memcmp(state,"suspended",9)))value=false;
	else return EPROTO;
	*active=value;
	return 0;
}

static void focus_apply(media_session_owner*owner,bool active){
	media_session*service=owner->service;
	bool current=service->current==owner;
	owner->audio_focus=active;
	if(active&&(owner->info.state==AUX_MEDIASESSION_STATE_PLAYING||
	   owner->info.state==AUX_MEDIASESSION_STATE_PAUSED)){
		owner->last_active=++service->next_active;
		service->current=owner;
	}else if(!active&&current){
		service->current=NULL;
		choose_focus(service);
	}
	if(current!=(service->current==owner)){
		publish_current(service);
		announce(service,"Focus",service->current?service->current->path:"",
			service->current?service->current->id:0);
	}
}

static int focus_read(media_session_owner*owner,bool*active);

static void focus_event(int bus,int subscription,const ipcbus_message*msg,
	void*private){
	media_session_owner*owner=private;
	const char*state;
	size_t length;
	bool active;
	int error;
	(void)bus;(void)subscription;
	if(!owner||!owner->used)return;
	// the stream went; drop the binding so its path can be used again
	if(msg->type==IPCBUS_MSG_HANGUP){
		owner->closing=true;
		return;
	}
	// events were lost or the property came back: resync, do not guess
	if(msg->type==IPCBUS_MSG_LOST||msg->type==IPCBUS_MSG_UP){
		if(focus_read(owner,&active))active=false;
	}else{
		state=ipcbus_view_string(msg->value,&length);
		if((error=focus_value(state,length,&active)))return;
	}
	focus_apply(owner,active);
}

static int focus_read(media_session_owner*owner,bool*active){
	ipcbus_result result={0};
	const char*state;
	size_t length;
	int error;
	if(ipcbus_read_property(owner->service->bus,owner->audio,"Focus",
	   &result)<0)return errno;
	state=ipcbus_view_string(result.value,&length);
	error=focus_value(state,length,active);
	ipcbus_result_release(owner->service->bus,&result);
	return error;
}

static int set_focus(media_session*service,media_session_owner*owner){
	bool changed;
	if(!service)return EINVAL;
	changed=service->current!=owner;
	service->current=owner;
	publish_current(service);
	if(changed)announce(service,"Focus",owner?owner->path:"",owner?owner->id:0);
	return 0;
}

static void session_remove(media_session*service,media_session_owner*owner){
	char path[AUX_MEDIASESSION_PATH_MAX];
	uint64_t id;
	bool focus;
	if(!service||!owner||!owner->used)return;
	strlcpy(path,owner->path,sizeof(path));
	id=owner->id;
	focus=service->current==owner;
	if(focus)service->current=NULL;
	session_dispose(owner);
	if(service->count)service->count--;
	if(focus)choose_focus(service);
	publish_current(service);
	announce(service,"Removed",path,id);
	if(focus)announce(service,"Focus",
		service->current?service->current->path:"",
		service->current?service->current->id:0);
}

static int session_action(media_session_owner*owner,uint32_t action,
	const char*source){
	ipcbus_writer writer;
	const char*name;
	if(!owner||!owner->used||owner->closing||!owner->service)return -EINVAL;
	if(!(owner->info.actions&action))return -ENOTSUP;
	if(!(name=media_session_action_name(action)))return -EINVAL;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"action");
	ipcbus_write_string(&writer,name);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,(int64_t)owner->id);
	ipcbus_write_key(&writer,"path");
	ipcbus_write_string(&writer,owner->path);
	ipcbus_write_key(&writer,"source");
	ipcbus_write_string(&writer,source?source:"control");
	ipcbus_write_map_end(&writer);
	if(owner->events<0||ipcbus_send_channel_to_writer(owner->events,
	   owner->owner_bus,&writer)<0){
		int error=errno?:ENOTCONN;
		ipcbus_writer_fini(&writer);
		return -error;
	}
	ipcbus_writer_fini(&writer);
	return 0;
}

void media_session_key(media_session*service,uint16_t code){
	media_session_owner*owner;
	uint32_t action=0;
	if(!service||!(owner=service->current))return;
	switch(code){
		case KEY_PLAYPAUSE:
			action=owner->info.state==AUX_MEDIASESSION_STATE_PLAYING?
				AUX_MEDIASESSION_ACTION_PAUSE:
				AUX_MEDIASESSION_ACTION_PLAY;
			break;
		case KEY_NEXTSONG:action=AUX_MEDIASESSION_ACTION_NEXT;break;
		case KEY_PREVIOUSSONG:action=AUX_MEDIASESSION_ACTION_PREVIOUS;break;
		case KEY_STOPCD:action=AUX_MEDIASESSION_ACTION_STOP;break;
		default:return;
	}
	(void)session_action(owner,action,"key");
}

static int find_session(media_session*service,const char*path,size_t length,
	media_session_owner**out){
	if(!service||!path||!out||length>=AUX_MEDIASESSION_PATH_MAX)return EINVAL;
	for(size_t i=0;i<MEDIA_SESSION_MAX;i++){
		media_session_owner*owner=&service->sessions[i];
		if(owner->used&&!owner->closing&&
		   strlen(owner->path)==length&&!memcmp(owner->path,path,length)){
			*out=owner;
			return 0;
		}
	}
	return ENOENT;
}

static int32_t session_state_review(int bus,int prop,ipcbus_call*call,
	const ipcbus_message*msg,void*private);
static int32_t session_method_close(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private);
static int32_t session_method_play(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private);
static int32_t session_method_pause(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private);
static int32_t session_method_stop(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private);
static int32_t session_method_next(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private);
static int32_t session_method_previous(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private);

static int session_create_objects(media_session_owner*owner){
	static const struct{const char*name;ipcbus_method_cb callback;}methods[]={
		{"Close",session_method_close},
		{"Play",session_method_play},
		{"Pause",session_method_pause},
		{"Stop",session_method_stop},
		{"Next",session_method_next},
		{"Previous",session_method_previous},
	};
	ipcbus_writer writer;
	for(size_t i=0;i<MEDIA_SESSION_METHODS+1U;i++)owner->methods[i]=-1;
	ipcbus_writer_init(&writer,NULL,0);
	media_session_info_write(&writer,&owner->info);
	if(writer.error){
		int error=writer.error;
		ipcbus_writer_fini(&writer);
		return error;
	}
	owner->state_prop=ipcbus_create_property_writer(owner->service->bus,
		owner->path,"State",IPCBUS_PROP_REVIEW,&writer,
		session_state_review,owner);
	ipcbus_writer_fini(&writer);
	if(owner->state_prop<0)return errno;
#ifdef MEDIA_SESSION_TEST
	if(owner->service->test_fail==1){
		owner->service->test_fail=0;
		return EIO;
	}
#endif
	owner->events=ipcbus_create_channel(owner->service->bus,owner->path,
		"Events");
	if(owner->events<0)return errno;
#ifdef MEDIA_SESSION_TEST
	if(owner->service->test_fail==2){
		owner->service->test_fail=0;
		return EIO;
	}
#endif
	if(ipcbus_chmod(owner->state_prop,0666)<0||
	   ipcbus_chmod(owner->events,0444)<0)return errno;
	for(size_t i=0;i<sizeof(methods)/sizeof(methods[0]);i++){
		owner->methods[i]=ipcbus_create_method(owner->service->bus,
			owner->path,methods[i].name,methods[i].callback,owner);
		if(owner->methods[i]<0||ipcbus_chmod(owner->methods[i],0555)<0)
			return errno;
	}
	owner->focus_watch=ipcbus_watch_property(owner->service->bus,
		owner->audio,"Focus",focus_event,owner);
	if(owner->focus_watch<0)return errno;
	return 0;
}

static uint64_t new_session_id(media_session*service){
	uint64_t first=service->next_id;
	do{
		uint64_t id=++service->next_id;
		bool used=false;
		if(!id)continue;
		for(size_t i=0;i<MEDIA_SESSION_MAX;i++)
			if(service->sessions[i].used&&service->sessions[i].id==id){
				used=true;
				break;
			}
		if(!used)return id;
	}while(service->next_id!=first);
	return 0;
}

static int stream_owned_by(media_session*service,const char*path,
	const ipcbus_message*msg){
	ipcbus_result result={0};
	int64_t uid,bus;
	int r;
	if(ipcbus_read_property(service->bus,path,"OwnerUid",&result)<0)
		return -EACCES;
	r=!ipcbus_view_int(result.value,&uid)||uid<0||uid>UINT32_MAX;
	ipcbus_result_release(service->bus,&result);
	if(r)return -EACCES;
	memset(&result,0,sizeof(result));
	if(ipcbus_read_property(service->bus,path,"OwnerBus",&result)<0)
		return -EACCES;
	r=!ipcbus_view_int(result.value,&bus)||bus<0;
	ipcbus_result_release(service->bus,&result);
	if(r)return -EACCES;
	return (uid_t)uid==msg->uid&&(uint64_t)bus==msg->bus?0:-EACCES;
}

static int32_t service_method_create(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private){
	media_session*service=private;
	media_session_owner*owner=NULL;
	media_session_owner*focus;
	aux_mediasession_info info;
	ipcbus_writer writer;
	const char*audio;
	size_t audio_length;
	bool audio_focus=false;
	int lease=-1,error;
	size_t same_uid=0;
	(void)bus;(void)call;
	if(!msg||ipcbus_view_type(msg->value)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((error=media_session_info_read(msg->value,&info)))return -error;
	audio=ipcbus_view_string(ipcbus_view_get(msg->value,"audio"),
		&audio_length);
	if(!audio||audio_length<=strlen("/system/audio/streams/")||
	   audio_length>=AUX_MEDIASESSION_AUDIO_MAX||
	   strncmp(audio,"/system/audio/streams/",strlen("/system/audio/streams/")))
		return -EINVAL;
	lease=ipcbus_view_take_fd(ipcbus_view_get(msg->value,"lease"));
	if(lease<0)return -EINVAL;
	if(stream_owned_by(service,audio,msg)){
		close(lease);
		return -EACCES;
	}
	if(service->count>=MEDIA_SESSION_MAX){
		close(lease);
		return -ENOSPC;
	}
	for(size_t i=0;i<MEDIA_SESSION_MAX;i++)
		if(service->sessions[i].used&&
		   service->sessions[i].owner_uid==msg->uid)same_uid++;
	for(size_t i=0;i<MEDIA_SESSION_MAX;i++)
		if(service->sessions[i].used&&
		   strlen(service->sessions[i].audio)==audio_length&&
		   !memcmp(service->sessions[i].audio,audio,audio_length)){
			close(lease);
			return -EBUSY;
		}
	if(same_uid>=MEDIA_SESSION_PER_UID){
		close(lease);
		return -ENOSPC;
	}
	for(size_t i=0;i<MEDIA_SESSION_MAX;i++)
		if(!service->sessions[i].used){owner=&service->sessions[i];break;}
	if(!owner){
		close(lease);
		return -ENOSPC;
	}
	memset(owner,0,sizeof(*owner));
	owner->used=true;
	owner->service=service;
	owner->lease_fd=lease;
	owner->state_prop=owner->events=owner->focus_watch=-1;
	for(size_t i=0;i<MEDIA_SESSION_METHODS+1U;i++)owner->methods[i]=-1;
	owner->id=new_session_id(service);
	if(!owner->id){
		session_dispose(owner);
		return -EAGAIN;
	}
	owner->owner_bus=msg->bus;
	owner->owner_uid=msg->uid;
	owner->owner_pid=msg->pid;
	owner->info=info;
	memcpy(owner->audio,audio,audio_length);
	owner->audio[audio_length]=0;
	if((error=focus_read(owner,&audio_focus))){
		session_dispose(owner);
		return -error;
	}
	owner->audio_focus=audio_focus;
	snprintf(owner->path,sizeof(owner->path),AUX_MEDIASESSION_PATH "/%llu",
		(unsigned long long)owner->id);
	if((error=session_create_objects(owner))){
		session_dispose(owner);
		return -error;
	}
	service->count++;
	focus=service->current;
	if(owner->audio_focus&&owner->info.state==AUX_MEDIASESSION_STATE_PLAYING){
		owner->last_active=++service->next_active;
		service->current=owner;
	}else if(owner->audio_focus&&
	   owner->info.state==AUX_MEDIASESSION_STATE_PAUSED){
		owner->last_active=++service->next_active;
		if(!service->current)service->current=owner;
	}
	publish_current(service);
	announce(service,"Added",owner->path,owner->id);
	if(focus!=service->current)
		announce(service,"Focus",owner->path,owner->id);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,(int64_t)owner->id);
	ipcbus_write_key(&writer,"path");
	ipcbus_write_string(&writer,owner->path);
	ipcbus_write_map_end(&writer);
	if(writer.error){
		error=writer.error;
		ipcbus_writer_fini(&writer);
		owner->closing=true;
		return -error;
	}
	error=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	return error<0?-errno:0;
}

static int32_t service_method_focus(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private){
	media_session*service=private;
	media_session_owner*owner=NULL;
	const char*path;
	size_t length;
	(void)bus;(void)call;
	if(msg->uid)return -EACCES;
	path=ipcbus_view_string(ipcbus_view_get(msg->value,"path"),&length);
	if(!path)return -EINVAL;
	if(!length)return -set_focus(service,NULL);
	if(length>=AUX_MEDIASESSION_PATH_MAX)return -EINVAL;
	if(find_session(service,path,length,&owner))return -ENOENT;
	if(!owner->audio_focus)return -EACCES;
	owner->last_active=++service->next_active;
	return -set_focus(service,owner);
}

#ifdef MEDIA_SESSION_TEST
static int32_t service_method_test_fail(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private){
	media_session*service=private;
	int64_t value;
	(void)bus;(void)call;
	if(msg->uid)return -EACCES;
	if(!ipcbus_view_int(msg->value,&value)||value<0||value>2)
		return -EINVAL;
	service->test_fail=(unsigned)value;
	return 0;
}

static int32_t service_method_test_input(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private){
	media_session*service=private;
	ipcbus_writer writer;
	size_t count=0;
	int r;
	(void)bus;
	if(msg->uid)return -EACCES;
	for(size_t i=0;i<MEDIA_SESSION_INPUT_MAX;i++)
		if(service->inputs[i].used)count++;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"count");
	ipcbus_write_int(&writer,(int64_t)count);
	ipcbus_write_key(&writer,"path");
	ipcbus_write_string(&writer,count?service->inputs[0].path:"");
	ipcbus_write_key(&writer,"scans");
	ipcbus_write_int(&writer,service->input_scans);
	ipcbus_write_map_end(&writer);
	r=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	return r<0?-errno:0;
}
#endif

static int32_t session_method_close(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private){
	media_session_owner*owner=private;
	(void)bus;(void)call;
	if(!owner||!owner->used)return -EINVAL;
	if(msg->bus!=owner->owner_bus||msg->uid!=owner->owner_uid)
		return -EACCES;
	owner->closing=true;
	return 0;
}

static int32_t session_method_action(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private,uint32_t action){
	media_session_owner*owner=private;
	(void)bus;(void)call;
	if(!owner||!owner->used)return -EINVAL;
	if(msg->uid&&msg->bus!=owner->owner_bus)return -EACCES;
	return session_action(owner,action,"control");
}

#define ACTION_METHOD(name,action) \
	static int32_t session_method_##name(int bus,ipcbus_call*call, \
		const ipcbus_message*msg,void*private){ \
		return session_method_action(bus,call,msg,private,action); \
	}
ACTION_METHOD(play,AUX_MEDIASESSION_ACTION_PLAY)
ACTION_METHOD(pause,AUX_MEDIASESSION_ACTION_PAUSE)
ACTION_METHOD(stop,AUX_MEDIASESSION_ACTION_STOP)
ACTION_METHOD(next,AUX_MEDIASESSION_ACTION_NEXT)
ACTION_METHOD(previous,AUX_MEDIASESSION_ACTION_PREVIOUS)

static int32_t session_state_review(int bus,int prop,ipcbus_call*call,
	const ipcbus_message*msg,void*private){
	media_session_owner*owner=private;
	media_session*service;
	aux_mediasession_info info;
	bool focus;
	int error;
	(void)bus;(void)prop;
	if(!call)return 0;
	if(!owner||!owner->used)return -EINVAL;
	if(msg->bus!=owner->owner_bus||msg->uid!=owner->owner_uid)
		return -EACCES;
	if((error=media_session_info_read(msg->value,&info)))return -error;
	service=owner->service;
	focus=service->current==owner;
	owner->info=info;
	if(info.state==AUX_MEDIASESSION_STATE_PLAYING&&owner->audio_focus){
		owner->last_active=++service->next_active;
		service->current=owner;
	}else if(info.state==AUX_MEDIASESSION_STATE_PAUSED&&owner->audio_focus){
		if(!service->current)service->current=owner;
		if(service->current==owner)owner->last_active=++service->next_active;
	}else if((info.state==AUX_MEDIASESSION_STATE_STOPPED||
		 !owner->audio_focus)&&
		 service->current==owner){
		service->current=NULL;
		choose_focus(service);
	}
	publish_current(service);
	announce(service,"Updated",owner->path,owner->id);
	if(focus!=(service->current==owner))
		announce(service,"Focus",service->current?service->current->path:"",
			service->current?service->current->id:0);
	return 0;
}

static int setup_method(media_session*service,const char*name,
	ipcbus_method_cb callback,size_t index){
	service->methods[index]=ipcbus_create_method(service->bus,
		AUX_MEDIASESSION_PATH,name,callback,service);
	if(service->methods[index]<0)return errno;
	return ipcbus_chmod(service->methods[index],0555)<0?errno:0;
}

int media_session_init(media_session*service){
	ipcbus_writer writer;
	int error;
	if(!service)return errno=EINVAL,-1;
	memset(service,0,sizeof(*service));
	service->bus=service->changed=service->current_prop=service->input_watch=-1;
	for(size_t i=0;i<sizeof(service->methods)/sizeof(service->methods[0]);i++)
		service->methods[i]=-1;
	for(size_t i=0;i<MEDIA_SESSION_MAX;i++){
		service->sessions[i].lease_fd=service->sessions[i].focus_watch=-1;
		service->sessions[i].state_prop=service->sessions[i].events=-1;
		for(size_t j=0;j<MEDIA_SESSION_METHODS+1U;j++)
			service->sessions[i].methods[j]=-1;
	}
	for(size_t i=0;i<MEDIA_SESSION_INPUT_MAX;i++)
		service->inputs[i].subscription=-1;
	service->bus=ipcbus_create();
	if(service->bus<0)goto fail;
	// devices coming and going only, not the events of every session under it
	service->input_watch=ipcbus_subscribe(service->bus,"/kernel/input",
		"Changed",media_session_input_collection_event,service);
	if(service->input_watch<0)goto fail;
	if(ipcbus_set_mode(service->bus,0)<0)goto fail;
	service->changed=ipcbus_create_channel(service->bus,
		AUX_MEDIASESSION_PATH,"Changed");
	if(service->changed<0||ipcbus_chmod(service->changed,0444)<0)goto fail;
	ipcbus_writer_init(&writer,NULL,0);
	media_session_current_write(&writer,NULL);
	service->current_prop=ipcbus_create_property_writer(service->bus,
		AUX_MEDIASESSION_PATH,"Current",IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	ipcbus_writer_fini(&writer);
	if(service->current_prop<0||ipcbus_chmod(service->current_prop,0444)<0)
		goto fail;
	if((error=setup_method(service,"Create",service_method_create,
	   SERVICE_METHOD_CREATE))){errno=error;goto fail;}
	if((error=setup_method(service,"SetFocus",service_method_focus,
	   SERVICE_METHOD_FOCUS))){errno=error;goto fail;}
#ifdef MEDIA_SESSION_TEST
	if((error=setup_method(service,"TestFail",service_method_test_fail,
	   SERVICE_METHOD_TEST_FAIL))){errno=error;goto fail;}
	if((error=setup_method(service,"TestInput",service_method_test_input,
	   SERVICE_METHOD_TEST_INPUT))){errno=error;goto fail;}
#endif
	return 0;
fail:
	error=errno;
	media_session_fini(service);
	return errno=error,-1;
}

static uint64_t now_ns(void){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000000000ULL+(uint64_t)now.tv_nsec;
}

// how long to wait, NULL without end: no later than the next input scan
static struct timespec*wait_time(const media_session*service,int timeout_ms,
	struct timespec*out){
	uint64_t wait=timeout_ms<0?UINT64_MAX:(uint64_t)timeout_ms*1000000ULL;
	if(service->next_input_scan!=UINT64_MAX){
		uint64_t now=now_ns();
		uint64_t left=service->next_input_scan>now?
			service->next_input_scan-now:0;
		if(left<wait)wait=left;
	}
	if(wait==UINT64_MAX)return NULL;
	out->tv_sec=(time_t)(wait/1000000000ULL);
	out->tv_nsec=(long)(wait%1000000000ULL);
	return out;
}

int media_session_poll(media_session*service,int timeout_ms){
	struct timespec wait;
	struct pollfd fds[1+MEDIA_SESSION_MAX];
	media_session_owner*leases[MEDIA_SESSION_MAX];
	size_t count=0,leases_count=0;
	int ready;
	if(!service||service->bus<0)return errno=EINVAL,-1;
	fds[count++]=(struct pollfd){.fd=service->bus,.events=POLLIN};
	for(size_t i=0;i<MEDIA_SESSION_MAX;i++){
		media_session_owner*owner=&service->sessions[i];
		if(!owner->used||owner->closing||owner->lease_fd<0)continue;
		leases[leases_count++]=owner;
		/* the lease says only that its owner is there: its close, not data */
		fds[count++]=(struct pollfd){.fd=owner->lease_fd,
			.events=0};
	}
	ready=ppoll(fds,count,wait_time(service,timeout_ms,&wait),
		service->wait_mask);
	if(ready<0)return errno==EINTR?0:-1;
	if(ready){
		if(fds[0].revents&(POLLERR|POLLHUP|POLLNVAL))return errno=EIO,-1;
		if(fds[0].revents&POLLIN&&ipcbus_poll(service->bus,0)<0&&
		   errno!=EINTR)return -1;
		for(size_t i=0;i<leases_count;i++)
			if(fds[1+i].revents&(POLLERR|POLLHUP|POLLNVAL))
				leases[i]->closing=true;
	}
	media_session_inputs_reap(service);
	if(service->next_input_scan!=UINT64_MAX&&
	   service->next_input_scan<=now_ns()){
		bool failed=media_session_inputs_scan(service)<0;
		media_session_input_scanned(service,failed,now_ns());
	}
	for(size_t i=0;i<MEDIA_SESSION_MAX;i++)
		if(service->sessions[i].used&&service->sessions[i].closing)
			session_remove(service,&service->sessions[i]);
	return 0;
}

void media_session_fini(media_session*service){
	if(!service)return;
	media_session_inputs_close(service);
	if(service->input_watch>=0)ipcbus_close(service->input_watch);
	for(size_t i=0;i<MEDIA_SESSION_MAX;i++)
		if(service->sessions[i].used)session_dispose(&service->sessions[i]);
	for(size_t i=0;i<sizeof(service->methods)/sizeof(service->methods[0]);i++)
		if(service->methods[i]>=0)ipcbus_close(service->methods[i]);
	if(service->current_prop>=0)ipcbus_close(service->current_prop);
	if(service->changed>=0)ipcbus_close(service->changed);
	if(service->bus>=0)ipcbus_destroy(service->bus);
	memset(service,0,sizeof(*service));
	service->bus=service->changed=service->current_prop=service->input_watch=-1;
	for(size_t i=0;i<sizeof(service->methods)/sizeof(service->methods[0]);i++)
		service->methods[i]=-1;
}
