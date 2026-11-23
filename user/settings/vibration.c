/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"vibration.h"
#include<errno.h>
#include<linux/input.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<ipcbus.h>

#ifndef SETTINGS_VIBRATION_ROOT
#define SETTINGS_VIBRATION_ROOT "/kernel/input"
#endif

#define VIBRATION_INPUT_ROOT SETTINGS_VIBRATION_ROOT
#define VIBRATION_PATH_MAX 96U
#define VIBRATION_NAME_MAX 64U
#define VIBRATION_TIMEOUT_MS 1000
#define VIBRATION_SINGLE_MS 180U
#define VIBRATION_CANDIDATES 16U

typedef struct vibration_pattern_step{
	uint16_t duration_ms,gap_ms,percent;
}vibration_pattern_step;

typedef struct vibration_candidate{
	char path[VIBRATION_PATH_MAX],name[VIBRATION_NAME_MAX];
}vibration_candidate;

static const vibration_pattern_step vibration_pattern[]={
	{120,70,100},
	{60,70,55},
	{120,0,100},
};

static struct{
	int discovery_bus,discovery_watch,session_bus;
	int64_t effect;
	char device[VIBRATION_PATH_MAX];
	char session[VIBRATION_PATH_MAX];
	char name[VIBRATION_NAME_MAX];
	vibration_candidate candidates[VIBRATION_CANDIDATES];
	uint64_t pattern_next;
	size_t candidate_count;
	unsigned intensity,pattern_step;
	int error;
	bool available,active,pattern_active,changed;
}vibration={.discovery_bus=-1,.discovery_watch=-1,.session_bus=-1,
	.effect=-1,.intensity=SETTINGS_VIBRATION_INTENSITY_DEFAULT};

static void vibration_copy(char*out,size_t size,const char*text){
	size_t length=text?strlen(text):0;
	if(!size)return;
	if(length>=size)length=size-1U;
	if(length)memcpy(out,text,length);
	out[length]=0;
}

static void vibration_watch(int bus,int watch,const ipcbus_message*message,
	void*userdata){
	(void)bus;(void)watch;(void)message;(void)userdata;
	vibration.changed=true;
}

static int vibration_ensure_bus(void){
	if(vibration.discovery_bus>=0)return 0;
	if((vibration.discovery_bus=ipcbus_create())<0){
		vibration.error=errno;
		return -1;
	}
	vibration.discovery_watch=ipcbus_watch_names(
		vibration.discovery_bus,VIBRATION_INPUT_ROOT,vibration_watch,NULL
	);
	return 0;
}

static void vibration_session_release(void){
	vibration.pattern_active=false;
	vibration.pattern_step=0;
	vibration.pattern_next=0;
	if(vibration.session_bus>=0&&vibration.effect>=0&&vibration.session[0]){
		ipcbus_writer writer;
		ipcbus_result reply={.timeout_ms=VIBRATION_TIMEOUT_MS};
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"id");
		ipcbus_write_int(&writer,vibration.effect);
		ipcbus_write_map_end(&writer);
		(void)ipcbus_call_method_writer(
			vibration.session_bus,vibration.session,"EraseEffect",&writer,&reply
		);
		ipcbus_writer_fini(&writer);
		ipcbus_result_release(vibration.session_bus,&reply);
	}
	if(vibration.session_bus>=0)(void)ipcbus_destroy(vibration.session_bus);
	vibration.session_bus=-1;
	vibration.effect=-1;
	vibration.session[0]=0;
	vibration.active=false;
}

static void vibration_failed(int error){
	int saved=error?:EIO;
	vibration_session_release();
	vibration.available=false;
	vibration.error=saved;
	errno=saved;
}

void settings_vibration_init(void){
	memset(&vibration,0,sizeof(vibration));
	vibration.discovery_bus=vibration.discovery_watch=vibration.session_bus=-1;
	vibration.effect=-1;
	vibration.intensity=SETTINGS_VIBRATION_INTENSITY_DEFAULT;
	if(vibration_ensure_bus()<0)return;
	(void)settings_vibration_refresh();
}

void settings_vibration_destroy(void){
	vibration_session_release();
	if(vibration.discovery_watch>=0)
		(void)ipcbus_close(vibration.discovery_watch);
	if(vibration.discovery_bus>=0)(void)ipcbus_destroy(vibration.discovery_bus);
	vibration.discovery_watch=vibration.discovery_bus=-1;
	vibration.available=false;
	vibration.changed=false;
}

static bool vibration_effects_rumble(ipcbus_view effects){
	ipcbus_view supported=ipcbus_view_get(effects,"supported");
	for(size_t index=0;index<ipcbus_view_count(supported);index++){
		int64_t code;
		if(ipcbus_view_int(ipcbus_view_at(supported,index),&code)&&code==FF_RUMBLE)
			return true;
	}
	return false;
}

static bool vibration_device_path(const char*path){
	static const char prefix[]=VIBRATION_INPUT_ROOT "/";
	const char*rest;
	if(!path||strncmp(path,prefix,sizeof(prefix)-1U))return false;
	rest=path+sizeof(prefix)-1U;
	return rest[0]&&!strchr(rest,'/');
}

static int vibration_error_rank(int error){
	if(error==EACCES||error==EPERM)return 3;
	if(error==ENODEV||error==ENOENT||error==ESTALE)return 2;
	return 1;
}

static void vibration_note_error(int*current,int error){
	if(!error)return;
	if(!*current||vibration_error_rank(error)>vibration_error_rank(*current))
		*current=error;
}

static bool vibration_candidate_exists(const char*path){
	for(size_t index=0;index<vibration.candidate_count;index++)
		if(!strcmp(vibration.candidates[index].path,path))return true;
	return false;
}

static void vibration_candidate_add(const char*path,const char*name){
	if(vibration.candidate_count>=VIBRATION_CANDIDATES||
	   vibration_candidate_exists(path))return;
	vibration_copy(vibration.candidates[vibration.candidate_count].path,
		sizeof(vibration.candidates[0].path),path);
	vibration_copy(vibration.candidates[vibration.candidate_count].name,
		sizeof(vibration.candidates[0].name),name&&name[0]?name:path);
	vibration.candidate_count++;
}

static int vibration_scan(void){
	ipcbus_result list={.timeout_ms=VIBRATION_TIMEOUT_MS};
	int scan_error=0;
	if(vibration_ensure_bus()<0)return -1;
	vibration.candidate_count=0;
	if(ipcbus_list(vibration.discovery_bus,VIBRATION_INPUT_ROOT,&list)<0){
		vibration.error=errno;
		vibration.available=false;
		return -1;
	}
	if(list.status<0){
		vibration.error=-list.status;
		vibration.available=false;
		ipcbus_result_release(vibration.discovery_bus,&list);
		return -1;
	}
	for(size_t index=0;index<ipcbus_view_count(list.value);index++){
		ipcbus_view row=ipcbus_view_at(list.value,index);
		ipcbus_result effects={.timeout_ms=VIBRATION_TIMEOUT_MS};
		const char*path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
		const char*name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
		int64_t kind;
		if(!path||!vibration_device_path(path)||!name||strcmp(name,"Effects")||
		   !ipcbus_view_int(ipcbus_view_get(row,"kind"),&kind)||kind!=IPCBUS_OBJ_PROPERTY)
			continue;
		if(ipcbus_read_property(vibration.discovery_bus,path,"Effects",&effects)<0){
			vibration_note_error(&scan_error,errno);
			ipcbus_result_release(vibration.discovery_bus,&effects);
			continue;
		}
		if(effects.status<0){
			vibration_note_error(&scan_error,-effects.status);
			ipcbus_result_release(vibration.discovery_bus,&effects);
			continue;
		}
		if(vibration_effects_rumble(effects.value)){
			char candidate_name[VIBRATION_NAME_MAX]={0};
			ipcbus_result info={.timeout_ms=VIBRATION_TIMEOUT_MS};
			if(ipcbus_read_property(vibration.discovery_bus,path,"Info",&info)>=0){
				const char*text=info.status>=0?ipcbus_view_string(
					ipcbus_view_get(info.value,"name"),NULL):NULL;
				if(text)vibration_copy(candidate_name,sizeof(candidate_name),text);
				ipcbus_result_release(vibration.discovery_bus,&info);
			}
			vibration_candidate_add(path,candidate_name);
		}
		ipcbus_result_release(vibration.discovery_bus,&effects);
	}
	ipcbus_result_release(vibration.discovery_bus,&list);
	if(!vibration.candidate_count){
		vibration.available=false;
		vibration.error=scan_error?:ENODEV;
		errno=vibration.error;
		return -1;
	}
	vibration.available=true;
	vibration.error=0;
	if(!vibration.active){
		vibration_copy(vibration.device,sizeof(vibration.device),
			vibration.candidates[0].path);
		vibration_copy(vibration.name,sizeof(vibration.name),
			vibration.candidates[0].name);
	}
	return 0;
}

int settings_vibration_refresh(void){
	int r=vibration_scan();
	if(vibration.active&&(r<0||!vibration_candidate_exists(vibration.device))){
		vibration_session_release();
		vibration.available=false;
		vibration.error=r<0?vibration.error:ENOENT;
		errno=vibration.error;
		return -1;
	}
	return r;
}

static int vibration_open_device(const vibration_candidate*candidate,
	char*path,size_t path_size){
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=VIBRATION_TIMEOUT_MS};
	const char*opened;
	int status;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	if(ipcbus_call_method_writer(
		vibration.session_bus,candidate->path,"Open",&writer,&reply
	)<0){
		int saved=errno;
		ipcbus_writer_fini(&writer);
		ipcbus_result_release(vibration.session_bus,&reply);
		errno=saved;
		return -1;
	}
	ipcbus_writer_fini(&writer);
	status=reply.status;
	opened=status>=0?ipcbus_view_string(ipcbus_view_get(reply.value,"path"),NULL):NULL;
	if(status>=0&&(!opened||strlen(opened)>=path_size))status=-EBADMSG;
	if(status>=0)vibration_copy(path,path_size,opened);
	ipcbus_result_release(vibration.session_bus,&reply);
	if(status<0){errno=-status;return -1;}
	return 0;
}

int settings_vibration_activate(void){
	int saved=0;
	if(vibration.active)return 0;
	vibration_session_release();
	if(vibration_scan()<0)return -1;
	if((vibration.session_bus=ipcbus_create())<0){
		vibration.error=errno;
		vibration.available=false;
		return -1;
	}
	for(size_t index=0;index<vibration.candidate_count;index++){
		char session[VIBRATION_PATH_MAX]={0};
		if(vibration_open_device(&vibration.candidates[index],session,
		   sizeof(session))==0){
			vibration_copy(vibration.device,sizeof(vibration.device),
				vibration.candidates[index].path);
			vibration_copy(vibration.name,sizeof(vibration.name),
				vibration.candidates[index].name);
			vibration_copy(vibration.session,sizeof(vibration.session),session);
			vibration.effect=-1;
			vibration.pattern_active=false;
			vibration.active=true;
			vibration.available=true;
			vibration.error=0;
			return 0;
		}
		saved=errno;
	}
	(void)ipcbus_destroy(vibration.session_bus);
	vibration.session_bus=-1;
	vibration.session[0]=0;
	vibration.available=false;
	vibration.error=saved?:EIO;
	errno=vibration.error;
	return -1;
}

void settings_vibration_suspend(void){
	vibration_session_release();
}

int settings_vibration_poll(void){
	bool was_available=vibration.available;
	int r;
	if(vibration_ensure_bus()<0)return 1;
	if(ipcbus_poll(vibration.discovery_bus,0)<0&&errno!=EINTR)return 1;
	if(!vibration.changed)return 0;
	vibration.changed=false;
	if(vibration.active){
		char device[VIBRATION_PATH_MAX];
		vibration_copy(device,sizeof(device),vibration.device);
		r=vibration_scan();
		if(r<0||!vibration_candidate_exists(device)){
			int saved=r<0?vibration.error:ENOENT;
			vibration_session_release();
			vibration.available=false;
			vibration.error=saved;
			return 1;
		}
		return 0;
	}
	r=vibration_scan();
	if(r<0)return 1;
	return was_available!=vibration.available||was_available;
}

bool settings_vibration_available(void){
	return vibration.available;
}

bool settings_vibration_active(void){
	return vibration.active;
}

int settings_vibration_error(void){
	return vibration.error;
}

const char*settings_vibration_device_name(void){
	return vibration.name;
}

unsigned settings_vibration_intensity(void){
	return vibration.intensity;
}

int settings_vibration_set_intensity(unsigned intensity){
	if(!intensity||intensity>100U){errno=EINVAL;return -1;}
	vibration.intensity=intensity;
	return 0;
}

static uint16_t vibration_magnitude(unsigned percent){
	if(!percent)return 0;
	if(percent>100U)percent=100U;
	return (uint16_t)((uint32_t)percent*UINT16_MAX/100U);
}

static int vibration_call(const char*name,ipcbus_writer*writer,
	ipcbus_result*reply){
	int status;
	if(ipcbus_call_method_writer(vibration.session_bus,vibration.session,name,
	   writer,reply)<0)return -1;
	status=reply->status;
	if(status>=0)return 0;
	errno=-status;
	return -1;
}

static int vibration_pulse(uint16_t duration_ms,unsigned percent){
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=VIBRATION_TIMEOUT_MS};
	uint16_t magnitude=vibration_magnitude(percent);
	int r;
	if(!vibration.active){errno=ENODEV;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"type");ipcbus_write_int(&writer,FF_RUMBLE);
	ipcbus_write_key(&writer,"direction");ipcbus_write_int(&writer,0);
	if(vibration.effect>=0){
		ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,vibration.effect);
	}
	ipcbus_write_key(&writer,"replay");ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"length_ms");ipcbus_write_int(&writer,duration_ms);
	ipcbus_write_key(&writer,"delay_ms");ipcbus_write_int(&writer,0);
	ipcbus_write_map_end(&writer);
	ipcbus_write_key(&writer,"parameters");ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"strong");ipcbus_write_int(&writer,magnitude);
	ipcbus_write_key(&writer,"weak");ipcbus_write_int(&writer,magnitude);
	ipcbus_write_map_end(&writer);
	ipcbus_write_map_end(&writer);
	if(writer.error){
		r=writer.error;
		ipcbus_writer_fini(&writer);
		vibration_failed(r);
		return -1;
	}
	if(vibration_call("UploadEffect",&writer,&reply)<0){
		r=errno;
		ipcbus_writer_fini(&writer);
		ipcbus_result_release(vibration.session_bus,&reply);
		vibration_failed(r);
		return -1;
	}
	{
		int64_t id;
		if(!ipcbus_view_int(ipcbus_view_get(reply.value,"id"),&id)||id<0){
			ipcbus_writer_fini(&writer);
			ipcbus_result_release(vibration.session_bus,&reply);
			vibration_failed(EBADMSG);
			return -1;
		}
		vibration.effect=id;
	}
	ipcbus_writer_fini(&writer);
	ipcbus_result_release(vibration.session_bus,&reply);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,vibration.effect);
	ipcbus_write_key(&writer,"count");ipcbus_write_int(&writer,1);
	ipcbus_write_map_end(&writer);
	if(writer.error){
		r=writer.error;
		ipcbus_writer_fini(&writer);
		vibration_failed(r);
		return -1;
	}
	memset(&reply,0,sizeof(reply));
	reply.timeout_ms=VIBRATION_TIMEOUT_MS;
	r=vibration_call("PlayEffect",&writer,&reply);
	{
		int saved=errno;
		ipcbus_writer_fini(&writer);
		ipcbus_result_release(vibration.session_bus,&reply);
		if(r<0){
			vibration_failed(saved);
			return -1;
		}
	}
	return 0;
}

int settings_vibration_play_single(void){
	if(!vibration.active){errno=ENODEV;return -1;}
	vibration.pattern_active=false;
	vibration.pattern_step=0;
	vibration.pattern_next=0;
	return vibration_pulse(VIBRATION_SINGLE_MS,vibration.intensity);
}

int settings_vibration_play_pattern(uint64_t now_ms){
	if(!vibration.active){errno=ENODEV;return -1;}
	vibration.pattern_active=true;
	vibration.pattern_step=0;
	vibration.pattern_next=now_ms;
	return settings_vibration_tick(now_ms);
}

int settings_vibration_tick(uint64_t now_ms){
	const vibration_pattern_step*step;
	unsigned percent;
	int r;
	if(!vibration.pattern_active)return 0;
	if(!vibration.active){
		vibration.pattern_active=false;
		errno=ENODEV;
		return -1;
	}
	if((int64_t)(now_ms-vibration.pattern_next)<0)return 1;
	step=&vibration_pattern[vibration.pattern_step];
	percent=(vibration.intensity*step->percent+50U)/100U;
	if(!percent)percent=1;
	if((r=vibration_pulse(step->duration_ms,percent))<0){
		vibration.pattern_active=false;
		return r;
	}
	vibration.pattern_step++;
	if(vibration.pattern_step>=sizeof(vibration_pattern)/sizeof(vibration_pattern[0])){
		vibration.pattern_active=false;
		vibration.pattern_next=0;
		return 0;
	}else vibration.pattern_next=now_ms+step->duration_ms+step->gap_ms;
	return 1;
}

uint64_t settings_vibration_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}
