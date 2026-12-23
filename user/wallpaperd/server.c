/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wallpaperd.h"
#include<aux-log.h>
#include<conf.h>
#include<errno.h>
#include<poll.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<sys/random.h>
#include<unistd.h>

static bool wallpaper_id_valid(const char*id){
	if(!id||strlen(id)!=WALLPAPER_ID_LENGTH)return false;
	for(size_t index=0;index<WALLPAPER_ID_LENGTH;index++)
		if(!((id[index]>='0'&&id[index]<='9')||
			(id[index]>='a'&&id[index]<='f')))return false;
	return true;
}

static int wallpaper_new_id(char id[WALLPAPER_ID_LENGTH+1U]){
	static const char hex[]="0123456789abcdef";
	uint8_t random[WALLPAPER_ID_LENGTH/2U];
	if(getrandom(random,sizeof(random),0)!=(ssize_t)sizeof(random))return -1;
	for(size_t index=0;index<sizeof(random);index++){
		id[index*2U]=hex[random[index]>>4];
		id[index*2U+1U]=hex[random[index]&15U];
	}
	id[WALLPAPER_ID_LENGTH]=0;
	return 0;
}

static int32_t wallpaper_reply_error(ipcbus_call*call,int error){
	const char*name;
	if(error<=0)error=EIO;
	switch(error){
	case EACCES:name="org.auxiliaryos.wallpaper.Error.AccessDenied";break;
	case EINVAL:name="org.auxiliaryos.wallpaper.Error.InvalidArguments";break;
	case ESTALE:name="org.auxiliaryos.wallpaper.Error.Stale";break;
	case EBUSY:name="org.auxiliaryos.wallpaper.Error.Busy";break;
	case ENOSPC:name="org.auxiliaryos.wallpaper.Error.NoSpace";break;
	case EROFS:name="org.auxiliaryos.wallpaper.Error.ReadOnly";break;
	default:name="org.auxiliaryos.wallpaper.Error.Failed";break;
	}
	(void)ipcbus_reply_error(call,-error,name,strerror(error));
	return -error;
}

static int wallpaper_reply_writer(ipcbus_call*call,ipcbus_writer*writer){
	int32_t result;
	if(writer->error)result=wallpaper_reply_error(call,writer->error);
	else if(ipcbus_reply_writer(call,0,writer)<0)result=-errno;
	else result=0;
	ipcbus_writer_fini(writer);
	return result;
}

static void wallpaper_write_state(ipcbus_writer*writer,const wallpaper_record*record){
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"id");ipcbus_write_string(writer,record->id);
	if(record->image){
		ipcbus_write_key(writer,"kind");ipcbus_write_string(writer,"image");
		ipcbus_write_key(writer,"width");ipcbus_write_int(writer,record->width);
		ipcbus_write_key(writer,"height");ipcbus_write_int(writer,record->height);
	}else{
		ipcbus_write_key(writer,"kind");ipcbus_write_string(writer,"preset");
		ipcbus_write_key(writer,"preset");
		ipcbus_write_string(writer,shell_prefs_wallpaper_name(record->preset));
	}
	ipcbus_write_map_end(writer);
}

static int wallpaper_state_value(const wallpaper_record*record,ipcbus_value**out){
	ipcbus_writer writer;
	const void*data;
	size_t length;
	ipcbus_value*value;
	if(!record||!out){errno=EINVAL;return -1;}
	*out=NULL;ipcbus_writer_init(&writer,NULL,0);wallpaper_write_state(&writer,record);
	if(writer.error||ipcbus_writer_finish(&writer,&data,&length)){int saved=writer.error?:ENOMEM;ipcbus_writer_fini(&writer);errno=saved;return -1;}
	value=ipcbus_value_from_view(ipcbus_view_root(data,length,NULL));
	ipcbus_writer_fini(&writer);
	if(!value)return -1;
	*out=value;return 0;
}

static bool wallpaper_map_exact(ipcbus_view value,const char*const*keys,size_t count){
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP||ipcbus_view_count(value)!=count)return false;
	for(size_t index=0;index<count;index++)if(!ipcbus_view_get(value,keys[index]).at)return false;
	for(size_t index=0;index<ipcbus_view_count(value);index++){
		const char*key=ipcbus_view_key_at(value,index,NULL);bool found=false;
		for(size_t key_index=0;key_index<count;key_index++)if(!strcmp(key,keys[key_index])){found=true;break;}
		if(!found)return false;
	}
	return true;
}

static int wallpaper_authorize(ipcbus_call*call,const ipcbus_message*message){
	(void)call;
	/* Stage 1 trusts the host administrator; appuid A5 will add App roles. */
	if(!message||message->uid||message->tgid<=0||!message->bus)return EACCES;
	if(message->flags&IPCBUS_MSGF_NOREPLY)return EINVAL;
	return 0;
}

static int wallpaper_parse_preset(ipcbus_view value,char expected_id[WALLPAPER_ID_LENGTH+1U],shell_prefs_wallpaper*preset){
	static const char*const keys[]={"expected_id","preset"};
	const char*id,*text;
	size_t id_length;
	if(!wallpaper_map_exact(value,keys,2)||
		!(id=ipcbus_view_string(ipcbus_view_get(value,"expected_id"),&id_length))||
		id_length!=WALLPAPER_ID_LENGTH||id_length>=WALLPAPER_ID_LENGTH+1U||
		!wallpaper_id_valid(id)||
		!(text=ipcbus_view_string(ipcbus_view_get(value,"preset"),NULL))||
		shell_prefs_parse_wallpaper(text,preset)<0){errno=EINVAL;return -1;}
	memcpy(expected_id,id,id_length);expected_id[id_length]=0;
	return 0;
}

/* Storage missing at startup may be there by now; a damaged record is set aside first. */
static int wallpaper_prepare_store(wallpaperd*state){
	wallpaper_record ignored;
	bool exists;
	if(state->store.dirfd<0){
		if(wallpaper_store_open(&state->store,state->state_dir,state->strict)<0){
			if(errno==EINVAL)errno=EIO;
			return -1;
		}
		if(wallpaper_store_load(&state->store,&ignored,&exists)<0)state->invalid_current=true;
	}
	return state->invalid_current?wallpaper_store_keep_invalid(&state->store):0;
}

static int32_t wallpaper_on_set_preset(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wallpaperd*state=userdata;
	char expected_id[WALLPAPER_ID_LENGTH+1U];
	shell_prefs_wallpaper preset;
	wallpaper_record candidate;
	ipcbus_value*property=NULL;
	ipcbus_writer reply;
	bool changed;
	int error;
	(void)bus;
	if(state->failed)return wallpaper_reply_error(call,EIO);
	if((error=wallpaper_authorize(call,message)))return wallpaper_reply_error(call,error);
	if(wallpaper_parse_preset(message->value,expected_id,&preset)<0)return wallpaper_reply_error(call,EINVAL);
	if(strcmp(expected_id,state->record.id))return wallpaper_reply_error(call,ESTALE);
	if(!state->invalid_current&&!state->unsaved&&!state->record.image&&state->record.preset==preset){
		ipcbus_writer_init(&reply,NULL,0);ipcbus_write_map_begin(&reply);
		ipcbus_write_key(&reply,"id");ipcbus_write_string(&reply,state->record.id);
		ipcbus_write_key(&reply,"changed");ipcbus_write_bool(&reply,false);ipcbus_write_map_end(&reply);
		return wallpaper_reply_writer(call,&reply);
	}
	candidate=state->record;candidate.image=false;candidate.width=candidate.height=0;candidate.preset=preset;
	if(wallpaper_new_id(candidate.id)<0||wallpaper_prepare_store(state)<0)
		return wallpaper_reply_error(call,errno);
	if(wallpaper_store_commit(&state->store,&candidate)<0){
		int saved=errno;
		if(state->store.uncertain)state->failed=true;
		return wallpaper_reply_error(call,saved);
	}
	if(wallpaper_state_value(&candidate,&property)<0){
		int saved=errno;
		state->failed=true;
		return wallpaper_reply_error(call,saved);
	}
	if(state->property_fault){
		errno=EIO;
		state->failed=true;
	}
	if(state->failed||ipcbus_property_set(state->state_property,property)<0){
		int saved=errno;state->failed=true;ipcbus_value_free(property);
		return wallpaper_reply_error(call,saved);
	}
	ipcbus_value_free(property);
	state->record=candidate;state->invalid_current=state->unsaved=false;changed=true;
	{
		ipcbus_value*event=ipcbus_value_map();
		if(event){
			(void)ipcbus_value_set(event,"kind",ipcbus_value_string("changed"));
			(void)ipcbus_value_set(event,"id",ipcbus_value_string(state->record.id));
			(void)ipcbus_send_channel(state->events,event);
			ipcbus_value_free(event);
		}
	}
	ipcbus_writer_init(&reply,NULL,0);ipcbus_write_map_begin(&reply);
	ipcbus_write_key(&reply,"id");ipcbus_write_string(&reply,state->record.id);
	ipcbus_write_key(&reply,"changed");ipcbus_write_bool(&reply,changed);ipcbus_write_map_end(&reply);
	return wallpaper_reply_writer(call,&reply);
}

static int wallpaper_seed(int bus,wallpaper_record*record){
	ipcbus_value*value=NULL;
	const char*text;
	shell_prefs_wallpaper preset=SHELL_PREFS_WALLPAPER_AUTO;
	if(conf_get(bus,CONF_NAMESPACE_SYSTEM,"/desktop/shell",&value)==0){
		text=ipcbus_value_as_string(ipcbus_value_get(value,"wallpaper"),NULL);
		if(text)shell_prefs_parse_wallpaper(text,&preset);
	}
	ipcbus_value_free(value);
	memset(record,0,sizeof(*record));record->preset=preset;
	return wallpaper_new_id(record->id);
}

int wallpaperd_open(wallpaperd*state,int bus,const char*state_dir,bool strict){
	wallpaper_record loaded;
	ipcbus_value*value=NULL;
	bool exists=false;
	int saved;
	if(!state||bus<0||!state_dir){errno=EINVAL;return -1;}
	memset(state,0,sizeof(*state));state->store.dirfd=-1;state->bus=bus;state->state_property=state->events=state->set_preset=-1;state->owns_bus=true;
	state->state_dir=state_dir;state->strict=strict;
	if(wallpaper_store_open(&state->store,state_dir,strict)<0){
		aux_log(AUX_LOG_WARN,"wallpaperd","%s: %s; not saving",state_dir,strerror(errno));
		state->unsaved=true;
		if(wallpaper_seed(bus,&state->record)<0)goto fail;
	}else if(wallpaper_store_load(&state->store,&loaded,&exists)<0){
		aux_log(AUX_LOG_WARN,"wallpaperd","current record invalid; using auto");
		state->invalid_current=true;
		memset(&state->record,0,sizeof(state->record));
		state->record.preset=SHELL_PREFS_WALLPAPER_AUTO;
		if(wallpaper_new_id(state->record.id)<0)goto fail;
	}else if(exists)state->record=loaded;
	else{
		if(wallpaper_seed(bus,&state->record)<0)goto fail;
		if(wallpaper_store_commit(&state->store,&state->record)<0){
			aux_log(AUX_LOG_WARN,"wallpaperd","initial record: %s; not saved",strerror(errno));
			state->unsaved=true;
		}
	}
	if(wallpaper_state_value(&state->record,&value)<0)goto fail;
	if(ipcbus_set_mode(bus,0400)<0||
		(state->state_property=ipcbus_create_property(bus,WALLPAPER_BUS_PATH,"State",IPCBUS_PROP_READONLY,value,NULL,NULL))<0){
		ipcbus_value_free(value);goto fail;
	}
	ipcbus_value_free(value);value=NULL;
	if((state->events=ipcbus_create_channel(bus,WALLPAPER_BUS_PATH,"Events"))<0||
		ipcbus_set_mode(bus,0100)<0||
		(state->set_preset=ipcbus_create_method(bus,WALLPAPER_BUS_PATH,"SetPreset",wallpaper_on_set_preset,state))<0)goto fail;
	(void)ipcbus_chmod(state->state_property,0400);(void)ipcbus_chmod(state->events,0400);(void)ipcbus_chmod(state->set_preset,0100);
	return 0;
fail:
	saved=errno;wallpaperd_close(state);errno=saved;return -1;
}

void wallpaperd_close(wallpaperd*state){
	if(!state)return;
	if(state->set_preset>=0)ipcbus_close(state->set_preset);
	if(state->events>=0)ipcbus_close(state->events);
	if(state->state_property>=0)ipcbus_close(state->state_property);
	wallpaper_store_close(&state->store);
	if(state->owns_bus&&state->bus>=0)ipcbus_destroy(state->bus);
	memset(state,0,sizeof(*state));state->bus=state->state_property=state->events=state->set_preset=-1;
}

int wallpaperd_step(wallpaperd*state,int timeout_ms){
	struct pollfd ready;
	if(!state||state->bus<0){errno=EINVAL;return -1;}
	ready=(struct pollfd){.fd=state->bus,.events=POLLIN};
	if(poll(&ready,1,timeout_ms)<0){if(errno==EINTR)return 0;return -1;}
	if(ready.revents&(POLLERR|POLLHUP|POLLNVAL)){errno=ECONNRESET;return -1;}
	if(ready.revents&POLLIN&&ipcbus_poll(state->bus,0)<0&&errno!=EINTR)return -1;
	if(state->failed){errno=EIO;return -1;}
	return 0;
}

int wallpaperd_run(wallpaperd*state,volatile sig_atomic_t*stopping){
	if(!state||!stopping){errno=EINVAL;return -1;}
	while(!*stopping)if(wallpaperd_step(state,-1)<0)return -1;
	return 0;
}
