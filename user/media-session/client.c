/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<string.h>
#include<unistd.h>
#include"media-session-private.h"

static int call_method(int bus,const char*path,const char*name,
	ipcbus_writer*writer,ipcbus_result*result){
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

static int empty_call(int bus,const char*path,const char*name){
	ipcbus_writer writer;
	ipcbus_result result={0};
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	if(call_method(bus,path,name,&writer,&result))return -1;
	ipcbus_result_release(bus,&result);
	return 0;
}

static bool session_path(const char*path){
	size_t prefix=strlen(AUX_MEDIASESSION_PATH "/");
	return path&&!strncmp(path,AUX_MEDIASESSION_PATH "/",prefix)&&path[prefix];
}

static bool audio_path(const char*path){
	static const char prefix[]="/system/audio/streams/";
	return path&&!strncmp(path,prefix,sizeof(prefix)-1U)&&
		path[sizeof(prefix)-1U]&&strlen(path)<AUX_MEDIASESSION_AUDIO_MAX;
}

int aux_mediasession_open(int bus,const char*audio,
	const aux_mediasession_info*info,aux_mediasession*session){
	ipcbus_writer writer;
	ipcbus_result result={0};
	const char*path;
	int64_t id;
	int lease[2]={-1,-1};
	int error;
	if(!session||!info||!audio_path(audio))return errno=EINVAL,-1;
	if((error=media_session_info_validate(info)))return errno=error,-1;
	memset(session,0,sizeof(*session));
	session->lease=-1;
	if(pipe2(lease,O_CLOEXEC)<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"lease");
	ipcbus_write_fd(&writer,lease[0]);
	ipcbus_write_key(&writer,"audio");
	ipcbus_write_string(&writer,audio);
	ipcbus_write_key(&writer,"title");
	ipcbus_write_string(&writer,info->title);
	ipcbus_write_key(&writer,"state");
	ipcbus_write_string(&writer,media_session_state_name(info->state));
	ipcbus_write_key(&writer,"actions");
	ipcbus_write_array_begin(&writer);
	for(uint32_t action=AUX_MEDIASESSION_ACTION_PLAY;action&
	   AUX_MEDIASESSION_ACTION_ALL;action<<=1)
		if(info->actions&action)
			ipcbus_write_string(&writer,media_session_action_name(action));
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	if(call_method(bus,AUX_MEDIASESSION_PATH,"Create",&writer,&result))goto fail_result;
	path=ipcbus_view_string(ipcbus_view_get(result.value,"path"),NULL);
	if(!session_path(path)||strlen(path)>=sizeof(session->path)||
	   !ipcbus_view_int(ipcbus_view_get(result.value,"id"),&id)||id<=0){
		ipcbus_result_release(bus,&result);
		errno=EPROTO;
		goto fail;
	}
	strlcpy(session->path,path,sizeof(session->path));
	session->id=(uint64_t)id;
	session->lease=lease[1];
	session->active=true;
	lease[1]=-1;
	ipcbus_result_release(bus,&result);
	close(lease[0]);
	return 0;
fail_result:
	ipcbus_result_release(bus,&result);
fail:
	error=errno;
	if(lease[0]>=0)close(lease[0]);
	if(lease[1]>=0)close(lease[1]);
	errno=error;
	return -1;
}

int aux_mediasession_update(int bus,aux_mediasession*session,
	const aux_mediasession_info*info){
	ipcbus_writer writer;
	int error;
	if(!session||!session->active||!info)return errno=EINVAL,-1;
	if((error=media_session_info_validate(info)))return errno=error,-1;
	ipcbus_writer_init(&writer,NULL,0);
	media_session_info_write(&writer,info);
	if(writer.error){
		error=writer.error;
		ipcbus_writer_fini(&writer);
		return errno=error,-1;
	}
	error=ipcbus_write_property_writer(bus,session->path,"State",&writer);
	ipcbus_writer_fini(&writer);
	return error;
}

int aux_mediasession_close(int bus,aux_mediasession*session){
	int error=0;
	if(!session||!session->active)return errno=EINVAL,-1;
	if(empty_call(bus,session->path,"Close")){
		error=errno;
		if(error==ENOENT)error=0;
	}
	if(session->lease>=0)close(session->lease);
	memset(session,0,sizeof(*session));
	session->lease=-1;
	if(error)return errno=error,-1;
	return 0;
}

void aux_mediasession_disconnect(aux_mediasession*session){
	if(!session)return;
	if(session->lease>=0)close(session->lease);
	memset(session,0,sizeof(*session));
	session->lease=-1;
}

int aux_mediasession_current_get(int bus,aux_mediasession_current*current){
	ipcbus_result result={0};
	int error;
	if(!current)return errno=EINVAL,-1;
	if(ipcbus_read_property(bus,AUX_MEDIASESSION_PATH,"Current",&result)<0)
		return -1;
	error=media_session_current_read(result.value,current);
	ipcbus_result_release(bus,&result);
	if(error)return errno=error,-1;
	if(current->present&&!session_path(current->path))return errno=EPROTO,-1;
	return 0;
}

int aux_mediasession_set_focus(int bus,const char*path){
	ipcbus_writer writer;
	ipcbus_result result={0};
	if(!path)path="";
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"path");
	ipcbus_write_string(&writer,path);
	ipcbus_write_map_end(&writer);
	if(call_method(bus,AUX_MEDIASESSION_PATH,"SetFocus",&writer,&result))
		return -1;
	ipcbus_result_release(bus,&result);
	return 0;
}

int aux_mediasession_control(int bus,const char*path,uint32_t action){
	const char*name;
	if(!path||!*path||!action||(action&(action-1U))||
	   (action&~AUX_MEDIASESSION_ACTION_ALL)||
	   !(name=media_session_action_name(action)))return errno=EINVAL,-1;
	switch(action){
		case AUX_MEDIASESSION_ACTION_PLAY:name="Play";break;
		case AUX_MEDIASESSION_ACTION_PAUSE:name="Pause";break;
		case AUX_MEDIASESSION_ACTION_STOP:name="Stop";break;
		case AUX_MEDIASESSION_ACTION_NEXT:name="Next";break;
		case AUX_MEDIASESSION_ACTION_PREVIOUS:name="Previous";break;
		default:return errno=EINVAL,-1;
	}
	return empty_call(bus,path,name);
}

int aux_mediasession_watch_events(int bus,const char*path,
	ipcbus_event_cb callback,void*userdata){
	if(!path||!callback)return errno=EINVAL,-1;
	return ipcbus_subscribe(bus,path,"Events",callback,userdata);
}
