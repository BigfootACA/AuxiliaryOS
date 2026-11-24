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
#define VIBRATION_RETRY_MS 1000U

typedef struct vibration_pattern_step{
	uint16_t duration_ms,gap_ms,percent;
}vibration_pattern_step;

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
	uint64_t pattern_next,poll_retry_at;
	unsigned intensity,pattern_step;
	int error;
	bool available,active,pattern_active,changed,discovery_failed;
}vibration={.discovery_bus=-1,.discovery_watch=-1,.session_bus=-1,
	.effect=-1,.intensity=SETTINGS_VIBRATION_INTENSITY_DEFAULT};

#ifdef SETTINGS_VIBRATION_TEST
static int vibration_test_watch_error,vibration_test_poll_error;
static bool vibration_test_clock_set;
static uint64_t vibration_test_clock;
unsigned settings_vibration_test_session_releases;

void settings_vibration_test_fail_watch(int error){
	vibration_test_watch_error=error;
}

void settings_vibration_test_fail_poll(int error){
	vibration_test_poll_error=error;
}

void settings_vibration_test_set_clock(uint64_t now){
	vibration_test_clock_set=true;
	vibration_test_clock=now;
}

void settings_vibration_test_clear_clock(void){
	vibration_test_clock_set=false;
}
#endif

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

static void vibration_release_method(const char*name,bool count){
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=VIBRATION_TIMEOUT_MS};
	if(vibration.session_bus<0||vibration.effect<0||!vibration.session[0])return;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,vibration.effect);
	if(count){
		ipcbus_write_key(&writer,"count");
		ipcbus_write_int(&writer,0);
	}
	ipcbus_write_map_end(&writer);
	if(!writer.error)(void)ipcbus_call_method_writer(
		vibration.session_bus,vibration.session,name,&writer,&reply
	);
	ipcbus_writer_fini(&writer);
	ipcbus_result_release(vibration.session_bus,&reply);
}

static int vibration_ensure_bus(void){
	if(vibration.discovery_bus<0&&(vibration.discovery_bus=ipcbus_create())<0){
		vibration.error=errno?:EIO;
		return -1;
	}
	if(vibration.discovery_watch>=0)return 0;
#ifdef SETTINGS_VIBRATION_TEST
	if(vibration_test_watch_error){
		vibration.error=vibration_test_watch_error;
		errno=vibration.error;
		return -1;
	}
#endif
	if((vibration.discovery_watch=ipcbus_watch_names(
		vibration.discovery_bus,VIBRATION_INPUT_ROOT,vibration_watch,NULL
	))<0){
		vibration.error=errno?:ENOMEM;
		errno=vibration.error;
		return -1;
	}
	return 0;
}

static void vibration_session_release(void){
	vibration.pattern_active=false;
	vibration.pattern_step=0;
	vibration.pattern_next=0;
	if(vibration.session_bus>=0&&vibration.effect>=0&&vibration.session[0]){
		vibration_release_method("PlayEffect",true);
		vibration_release_method("EraseEffect",false);
	}
	if(vibration.session_bus>=0){
#ifdef SETTINGS_VIBRATION_TEST
		settings_vibration_test_session_releases++;
#endif
		(void)ipcbus_destroy(vibration.session_bus);
	}
	vibration.session_bus=-1;
	vibration.effect=-1;
	vibration.session[0]=0;
	vibration.active=false;
}

static void vibration_failed(int error){
	vibration_session_release();
	vibration.error=error?:EIO;
	errno=vibration.error;
}

void settings_vibration_init(void){
	memset(&vibration,0,sizeof(vibration));
	vibration.discovery_bus=vibration.discovery_watch=vibration.session_bus=-1;
	vibration.effect=-1;
	vibration.intensity=SETTINGS_VIBRATION_INTENSITY_DEFAULT;
#ifdef SETTINGS_VIBRATION_TEST
	settings_vibration_test_session_releases=0;
#endif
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
	vibration.discovery_failed=false;
}

static int vibration_effects_rumble(ipcbus_view effects){
	ipcbus_view supported=ipcbus_view_get(effects,"supported");
	if(!supported.at||ipcbus_view_type(supported)!=IPCBUS_TYPE_ARRAY)return -EBADMSG;
	for(size_t index=0;index<ipcbus_view_count(supported);index++){
		int64_t code;
		if(!ipcbus_view_int(ipcbus_view_at(supported,index),&code))return -EBADMSG;
		if(code==FF_RUMBLE)return 1;
	}
	return 0;
}

static bool vibration_device_path(const char*path){
	static const char prefix[]=VIBRATION_INPUT_ROOT "/";
	const char*rest;
	if(!path||strncmp(path,prefix,sizeof(prefix)-1U))return false;
	rest=path+sizeof(prefix)-1U;
	return rest[0]&&!strchr(rest,'/');
}

static int vibration_error_rank(int error){
	if(error==EACCES||error==EPERM)return 4;
	if(error==ENODEV||error==ENOENT||error==ESTALE)return 3;
	if(error==EBADMSG||error==EINVAL||error==EIO)return 2;
	return 1;
}

static void vibration_note_error(int*current,int error){
	if(!error)return;
	if(!*current||vibration_error_rank(error)>vibration_error_rank(*current))
		*current=error;
}

static void vibration_info_name(const char*path,char*out,size_t size){
	ipcbus_result info={.timeout_ms=VIBRATION_TIMEOUT_MS};
	const char*text;
	out[0]=0;
	if(ipcbus_read_property(vibration.discovery_bus,path,"Info",&info)<0){
		ipcbus_result_release(vibration.discovery_bus,&info);
		return;
	}
	if(info.status>=0){
		text=ipcbus_view_string(ipcbus_view_get(info.value,"name"),NULL);
		if(text)vibration_copy(out,size,text);
	}
	ipcbus_result_release(vibration.discovery_bus,&info);
}

static int vibration_open_device(const char*path,char*out,size_t size){
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=VIBRATION_TIMEOUT_MS};
	const char*opened;
	int status;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	if(ipcbus_call_method_writer(vibration.session_bus,path,"Open",&writer,&reply)<0){
		int saved=errno?:EIO;
		ipcbus_writer_fini(&writer);
		ipcbus_result_release(vibration.session_bus,&reply);
		errno=saved;
		return -1;
	}
	ipcbus_writer_fini(&writer);
	status=reply.status;
	opened=status>=0?ipcbus_view_string(ipcbus_view_get(reply.value,"path"),NULL):NULL;
	if(status>=0&&(!opened||strlen(opened)>=size))status=-EBADMSG;
	if(status>=0)vibration_copy(out,size,opened);
	ipcbus_result_release(vibration.session_bus,&reply);
	if(status<0){errno=-status;return -1;}
	return 0;
}

static int vibration_scan(bool open,bool*selected_seen){
	ipcbus_list_cursor cursor={0};
	char first_path[VIBRATION_PATH_MAX]={0},first_name[VIBRATION_NAME_MAX]={0};
	bool found=false,selected=false;
	int best=0;
	if(selected_seen)*selected_seen=false;
	if(vibration_ensure_bus()<0){
		vibration.available=false;
		return -1;
	}
	vibration.discovery_failed=false;
	if(open&&vibration.session_bus<0&&(vibration.session_bus=ipcbus_create())<0){
		vibration.error=errno?:EIO;
		vibration.available=false;
		return -1;
	}
	for(;;){
		ipcbus_result page={.timeout_ms=VIBRATION_TIMEOUT_MS};
		int r=ipcbus_list_page(
			vibration.discovery_bus,VIBRATION_INPUT_ROOT,&cursor,&page
		);
		if(r<0||page.status<0||(page.flags&IPCBUS_MSGF_ERROR)){
			int saved=errno?:EIO;
			vibration_note_error(&best,saved);
			ipcbus_result_release(vibration.discovery_bus,&page);
			vibration.discovery_failed=true;
			vibration.available=false;
			vibration.error=best;
			if(open&&vibration.session_bus>=0){
				(void)ipcbus_destroy(vibration.session_bus);
				vibration.session_bus=-1;
			}
			errno=vibration.error;
			return -1;
		}
		for(size_t index=0;index<ipcbus_view_count(page.value);index++){
			ipcbus_view row=ipcbus_view_at(page.value,index);
			ipcbus_result effects={.timeout_ms=VIBRATION_TIMEOUT_MS};
			const char*path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
			const char*row_name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
			int64_t kind;
			int supported;
			if(!path||!vibration_device_path(path)||!row_name||
			   strcmp(row_name,"Effects")||
			   !ipcbus_view_int(ipcbus_view_get(row,"kind"),&kind)||
			   kind!=IPCBUS_OBJ_PROPERTY)continue;
			if(ipcbus_read_property(
				vibration.discovery_bus,path,"Effects",&effects
			)<0){
				vibration_note_error(&best,errno?:EIO);
				ipcbus_result_release(vibration.discovery_bus,&effects);
				continue;
			}
			if(effects.status<0){
				vibration_note_error(&best,-effects.status);
				ipcbus_result_release(vibration.discovery_bus,&effects);
				continue;
			}
			supported=vibration_effects_rumble(effects.value);
			if(supported<0){
				vibration_note_error(&best,-supported);
				ipcbus_result_release(vibration.discovery_bus,&effects);
				continue;
			}
			if(!supported){
				ipcbus_result_release(vibration.discovery_bus,&effects);
				continue;
			}
			found=true;
			if(!first_path[0]){
				vibration_copy(first_path,sizeof(first_path),path);
				vibration_info_name(path,first_name,sizeof(first_name));
				if(!first_name[0])vibration_copy(
					first_name,sizeof(first_name),path
				);
			}
			if(vibration.device[0]&&!strcmp(path,vibration.device))selected=true;
			if(open&&!vibration.active){
				char session[VIBRATION_PATH_MAX]={0};
				if(vibration_open_device(path,session,sizeof(session))<0)
					vibration_note_error(&best,errno?:EIO);
				else{
					vibration_copy(
						vibration.device,sizeof(vibration.device),path
					);
					vibration_info_name(
						path,first_name,sizeof(first_name)
					);
					if(!first_name[0])vibration_copy(
						first_name,sizeof(first_name),path
					);
					vibration_copy(
						vibration.name,sizeof(vibration.name),first_name
					);
					vibration_copy(
						vibration.session,sizeof(vibration.session),session
					);
					vibration.effect=-1;
					vibration.pattern_active=false;
					vibration.active=true;
					vibration.available=true;
					vibration.error=0;
					if(selected_seen)*selected_seen=true;
					ipcbus_result_release(
						vibration.discovery_bus,&effects
					);
					ipcbus_result_release(
						vibration.discovery_bus,&page
					);
					return 0;
				}
			}
			ipcbus_result_release(vibration.discovery_bus,&effects);
		}
		ipcbus_result_release(vibration.discovery_bus,&page);
		if(cursor.done)break;
	}
	if(open&&!vibration.active&&vibration.session_bus>=0){
		(void)ipcbus_destroy(vibration.session_bus);
		vibration.session_bus=-1;
		vibration.session[0]=0;
	}
	vibration.available=found;
	if(found){
		if(!vibration.device[0]||!selected){
			vibration_copy(vibration.device,sizeof(vibration.device),first_path);
			vibration_copy(vibration.name,sizeof(vibration.name),first_name);
		}
		if(open&&!vibration.active)vibration.error=best?:EIO;
		else vibration.error=0;
	}else{
		vibration.error=best?:ENODEV;
	}
	if(selected_seen)*selected_seen=selected;
	if(vibration.error)errno=vibration.error;
	return 0;
}

int settings_vibration_refresh(void){
	bool seen=false;
	int r=vibration_scan(false,&seen);
	if(r<0){
		if(vibration.active)vibration_session_release();
		vibration.available=false;
		return -1;
	}
	if(vibration.active&&!seen){
		vibration_session_release();
		if(!vibration.available)vibration.error=ENODEV;
	}
	return 0;
}

int settings_vibration_activate(void){
	if(vibration.active)return 0;
	vibration_session_release();
	if(vibration_scan(true,NULL)<0){
		vibration.available=false;
		return -1;
	}
	if(!vibration.active){
		if(!vibration.error)vibration.error=ENODEV;
		errno=vibration.error;
		return -1;
	}
	return 0;
}

void settings_vibration_suspend(void){
	vibration_session_release();
}

int settings_vibration_poll(void){
	uint64_t now=settings_vibration_now_ms();
	bool was_available=vibration.available;
	int was_error=vibration.error;
	bool seen=false;
	int polled,r;
	if(now<vibration.poll_retry_at)return 0;
	if(vibration_ensure_bus()<0){
		vibration.discovery_failed=true;
		vibration.poll_retry_at=now+VIBRATION_RETRY_MS;
		if(vibration.active)vibration_session_release();
		vibration.available=false;
		return 1;
	}
#ifdef SETTINGS_VIBRATION_TEST
	if(vibration_test_poll_error){
		errno=vibration_test_poll_error;
		vibration_test_poll_error=0;
		polled=-1;
	}else
#endif
		polled=ipcbus_poll(vibration.discovery_bus,0);
	if(polled<0){
		int saved=errno;
		if(saved==EINTR)return 0;
		if(vibration.discovery_watch>=0){
			(void)ipcbus_close(vibration.discovery_watch);
			vibration.discovery_watch=-1;
		}
		vibration.discovery_failed=true;
		vibration.error=saved?:EIO;
		vibration.poll_retry_at=now+VIBRATION_RETRY_MS;
		if(vibration.active)vibration_session_release();
		vibration.available=false;
		return 1;
	}
	if(vibration.discovery_failed){
		r=vibration_scan(false,NULL);
		if(r<0){
			vibration.poll_retry_at=now+VIBRATION_RETRY_MS;
			return 1;
		}
		return 1;
	}
	if(!vibration.changed)return 0;
	vibration.changed=false;
	if(vibration.active){
		r=vibration_scan(false,&seen);
		if(r<0||!seen){
			int saved=r<0?vibration.error:(vibration.available?0:ENODEV);
			vibration_session_release();
			if(r<0)vibration.available=false;
			vibration.error=saved;
			return 1;
		}
		return 0;
	}
	r=vibration_scan(false,NULL);
	if(r<0){
		vibration.poll_retry_at=now+VIBRATION_RETRY_MS;
		return 1;
	}
	return was_available!=vibration.available||was_error!=vibration.error;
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
#ifdef SETTINGS_VIBRATION_TEST
	if(vibration_test_clock_set)return vibration_test_clock;
#endif
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}
