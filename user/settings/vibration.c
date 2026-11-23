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

typedef struct vibration_pattern_step{
	uint16_t duration_ms,gap_ms,percent;
}vibration_pattern_step;

static const vibration_pattern_step vibration_pattern[]={
	{120,70,100},
	{60,70,55},
	{120,0,100},
};

static struct{
	int bus;
	int64_t effect;
	char device[VIBRATION_PATH_MAX];
	char session[VIBRATION_PATH_MAX];
	char name[VIBRATION_NAME_MAX];
	uint64_t pattern_next;
	unsigned intensity,pattern_step;
	int error;
	bool available,pattern_active;
}vibration={.bus=-1,.effect=-1,
	.intensity=SETTINGS_VIBRATION_INTENSITY_DEFAULT};

static void vibration_copy(char*out,size_t size,const char*text){
	size_t length=text?strlen(text):0;
	if(!size)return;
	if(length>=size)length=size-1U;
	if(length)memcpy(out,text,length);
	out[length]=0;
}

static void vibration_release(void){
	unsigned intensity=vibration.intensity;
	if(vibration.bus>=0)(void)ipcbus_destroy(vibration.bus);
	memset(&vibration,0,sizeof(vibration));
	vibration.bus=vibration.effect=-1;
	vibration.intensity=intensity;
}

void settings_vibration_init(void){
	memset(&vibration,0,sizeof(vibration));
	vibration.bus=vibration.effect=-1;
	vibration.intensity=SETTINGS_VIBRATION_INTENSITY_DEFAULT;
	(void)settings_vibration_refresh();
}

void settings_vibration_destroy(void){
	vibration_release();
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

static int vibration_find(void){
	static char paths[16][VIBRATION_PATH_MAX];
	ipcbus_result list={.timeout_ms=VIBRATION_TIMEOUT_MS};
	size_t count=0;
	int r=0;
	if(ipcbus_list(vibration.bus,VIBRATION_INPUT_ROOT,&list)<0){
		r=errno;
		goto out;
	}
	if(list.status<0){r=-list.status;goto out;}
	for(size_t index=0;index<ipcbus_view_count(list.value)&&count<16U;index++){
		ipcbus_view row=ipcbus_view_at(list.value,index);
		ipcbus_result effects={.timeout_ms=VIBRATION_TIMEOUT_MS};
		const char*path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
		const char*name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
		int64_t kind;
		if(!path||!vibration_device_path(path)||!name||strcmp(name,"Effects")||
		   !ipcbus_view_int(ipcbus_view_get(row,"kind"),&kind)||kind!=IPCBUS_OBJ_PROPERTY)
			continue;
		if(ipcbus_read_property(vibration.bus,path,"Effects",&effects)<0)continue;
		if(effects.status>=0&&vibration_effects_rumble(effects.value)){
			bool seen=false;
			for(size_t at=0;at<count;at++)if(!strcmp(paths[at],path)){
				seen=true;
				break;
			}
			if(!seen)vibration_copy(paths[count++],sizeof(paths[0]),path);
		}
		ipcbus_result_release(vibration.bus,&effects);
	}
	if(!count){r=ENODEV;goto out;}
	vibration_copy(vibration.device,sizeof(vibration.device),paths[0]);
	{
		ipcbus_result info={.timeout_ms=VIBRATION_TIMEOUT_MS};
		if(ipcbus_read_property(vibration.bus,vibration.device,"Info",&info)>=0){
			const char*name=info.status>=0?ipcbus_view_string(
				ipcbus_view_get(info.value,"name"),NULL):NULL;
			if(name)vibration_copy(vibration.name,sizeof(vibration.name),name);
			ipcbus_result_release(vibration.bus,&info);
		}
	}
	if(!vibration.name[0])vibration_copy(vibration.name,sizeof(vibration.name),
		vibration.device);
out:
	ipcbus_result_release(vibration.bus,&list);
	return r;
}

static int vibration_open(void){
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=VIBRATION_TIMEOUT_MS};
	const char*path;
	int status;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	if(ipcbus_call_method_writer(vibration.bus,vibration.device,"Open",&writer,&reply)<0){
		int r=errno;
		ipcbus_writer_fini(&writer);
		errno=r;
		return -1;
	}
	ipcbus_writer_fini(&writer);
	status=reply.status;
	path=status>=0?ipcbus_view_string(ipcbus_view_get(reply.value,"path"),NULL):NULL;
	if(status>=0&&(!path||strlen(path)>=sizeof(vibration.session)))status=-EBADMSG;
	if(status>=0)vibration_copy(vibration.session,sizeof(vibration.session),path);
	ipcbus_result_release(vibration.bus,&reply);
	if(status<0){errno=-status;return -1;}
	vibration.available=true;
	vibration.effect=-1;
	return 0;
}

int settings_vibration_refresh(void){
	int r;
	vibration_release();
	if((vibration.bus=ipcbus_create())<0){
		vibration.error=errno;
		return -1;
	}
	if((r=vibration_find()))goto fail;
	if(vibration_open()<0){r=errno;goto fail;}
	vibration.error=0;
	return 0;
fail:
	vibration_release();
	vibration.error=r?:EIO;
	errno=vibration.error;
	return -1;
}

bool settings_vibration_available(void){
	return vibration.available;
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
	if(ipcbus_call_method_writer(vibration.bus,vibration.session,name,writer,reply)<0)
		return -1;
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
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"type");ipcbus_write_int(&writer,FF_RUMBLE);
	ipcbus_write_key(&writer,"direction");ipcbus_write_int(&writer,0);
	if(vibration.effect>=0){
		ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,vibration.effect);
	}
	ipcbus_write_key(&writer,"replay");ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"length_ms");ipcbus_write_int(&writer,duration_ms);
	ipcbus_write_map_end(&writer);
	ipcbus_write_key(&writer,"parameters");ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"strong");ipcbus_write_int(&writer,magnitude);
	ipcbus_write_key(&writer,"weak");ipcbus_write_int(&writer,magnitude);
	ipcbus_write_map_end(&writer);
	ipcbus_write_map_end(&writer);
	if(writer.error){
		int saved=writer.error;
		ipcbus_writer_fini(&writer);
		errno=saved;
		return -1;
	}
	if(vibration_call("UploadEffect",&writer,&reply)<0){
		int saved=errno;
		ipcbus_writer_fini(&writer);
		ipcbus_result_release(vibration.bus,&reply);
		errno=saved;
		return -1;
	}
	{
		int64_t id;
		if(!ipcbus_view_int(ipcbus_view_get(reply.value,"id"),&id)||id<0){
			ipcbus_writer_fini(&writer);
			ipcbus_result_release(vibration.bus,&reply);
			errno=EBADMSG;
			return -1;
		}
		vibration.effect=id;
	}
	ipcbus_writer_fini(&writer);
	ipcbus_result_release(vibration.bus,&reply);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,vibration.effect);
	ipcbus_write_key(&writer,"count");ipcbus_write_int(&writer,1);
	ipcbus_write_map_end(&writer);
	if(writer.error){
		int saved=writer.error;
		ipcbus_writer_fini(&writer);
		errno=saved;
		return -1;
	}
	memset(&reply,0,sizeof(reply));
	reply.timeout_ms=VIBRATION_TIMEOUT_MS;
	r=vibration_call("PlayEffect",&writer,&reply);
	{
		int saved=errno;
		ipcbus_writer_fini(&writer);
		ipcbus_result_release(vibration.bus,&reply);
		errno=saved;
	}
	return r;
}

int settings_vibration_play_single(void){
	if(!vibration.available){errno=ENODEV;return -1;}
	vibration.pattern_active=false;
	return vibration_pulse(VIBRATION_SINGLE_MS,vibration.intensity);
}

int settings_vibration_play_pattern(uint64_t now_ms){
	if(!vibration.available){errno=ENODEV;return -1;}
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
