/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Applies the saved settings below /storage/android-data through the methods of the Android
 * userdata object, and maps its VHDX files once it is mounted and vhdx-scan is on, or on a Scan.
 */
#define TAG "android-data"
#include"follow.h"
#include<aux-log.h>
#include<conf.h>
#include<errno.h>
#include<ipcbus.h>
#include<poll.h>
#include<stdio.h>
#include<string.h>

#define OBJECT "/system/storage/AndroidData"
#define SETTINGS "/storage/android-data"
#define RETRY_MS 200
#define RETRY_MAX 25U

static const char*const names[FOLLOW_OPTIONS]={
	[FOLLOW_VHDX_SCAN]="vhdx-scan",[FOLLOW_KEY_HANDOFF]="key-handoff",[FOLLOW_NEXT_OS_WRITE]="next-os-write",
};

typedef struct follower{
	int bus;
	int config;             /* the system namespace's changes, -1 until confd answered once */
	bool settings;          /* to be read again */
	bool look;              /* the files may have changed: scan if vhdx-scan is on */
	bool scan;              /* asked for by a Scan */
	bool warned;
	unsigned retries;
}follower;

bool follow_resolve(bool wanted[FOLLOW_OPTIONS]){
	if(!wanted[FOLLOW_NEXT_OS_WRITE]||wanted[FOLLOW_KEY_HANDOFF])return true;
	wanted[FOLLOW_NEXT_OS_WRITE]=false;
	return false;
}

bool follow_value(const ipcbus_value*value){
	bool on=false;
	return value&&ipcbus_value_as_bool(value,&on)&&on;
}

/* Off unless confd says true. */
static bool setting(int bus,const char*name){
	char path[CONF_PATH_MAX];
	ipcbus_value*value=NULL;
	snprintf(path,sizeof(path),SETTINGS "/%s",name);
	bool on=!conf_get(bus,CONF_NAMESPACE_SYSTEM,path,&value)&&follow_value(value);
	ipcbus_value_free(value);
	return on;
}

static int choose(int bus,const char*name,bool on){
	ipcbus_result reply={.timeout_ms=10000};
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"option");
	ipcbus_write_string(&w,name);
	ipcbus_write_map_end(&w);
	int r=ipcbus_call_method_writer(bus,OBJECT,on?"Enable":"Disable",&w,&reply)<0?errno:-reply.status;
	ipcbus_result_release(bus,&reply);
	ipcbus_writer_fini(&w);
	return r;
}

/* Off before on, and the write after the keys it needs; true when one was busy. */
static bool apply_settings(follower*f){
	static const uint8_t off[]={FOLLOW_NEXT_OS_WRITE,FOLLOW_KEY_HANDOFF,FOLLOW_VHDX_SCAN};
	bool wanted[FOLLOW_OPTIONS],busy=false;
	for(unsigned i=0;i<FOLLOW_OPTIONS;i++)wanted[i]=setting(f->bus,names[i]);
	bool complete=follow_resolve(wanted);
	if(!complete&&!f->warned)aux_log(AUX_LOG_WARN,TAG,SETTINGS "/next-os-write needs key-handoff: stays off");
	f->warned=!complete;
	for(unsigned i=0;i<2U*FOLLOW_OPTIONS;i++){
		bool on=i>=FOLLOW_OPTIONS;
		unsigned which=off[on?2U*FOLLOW_OPTIONS-1U-i:i];
		if(wanted[which]!=on)continue;
		int r=choose(f->bus,names[which],on);
		if(r==EBUSY)busy=true;
		else if(r)aux_log(AUX_LOG_DEBUG,TAG,"%s %s: %s",names[which],on?"on":"off",strerror(r));
	}
	return busy;
}

static bool scan_enabled(int bus){
	ipcbus_result reply={.timeout_ms=10000};
	bool on=false;
	if(ipcbus_read_property(bus,OBJECT,"Options",&reply)<0)return false;
	ipcbus_view option=ipcbus_view_get(reply.value,names[FOLLOW_VHDX_SCAN]);
	if(!option.at||!ipcbus_view_bool(ipcbus_view_get(option,"enabled"),&on))on=false;
	ipcbus_result_release(bus,&reply);
	return on;
}

static void on_config(int bus,int sub,const ipcbus_message*m,void*userdata){
	follower*f=userdata;
	(void)bus;(void)sub;
	if(!conf_changed(m,SETTINGS))return;
	f->settings=true;
	f->retries=0;
}

static void on_object(int bus,int sub,const ipcbus_message*m,void*userdata){
	follower*f=userdata;
	(void)bus;(void)sub;
	if(m->type==IPCBUS_MSG_HANGUP)return;
	if(m->type!=IPCBUS_MSG_EVENT){
		/* It appeared, or events were lost. */
		f->settings=f->look=true;
		f->retries=0;
		return;
	}
	const char*reason=ipcbus_view_string(ipcbus_view_get(m->value,"reason"),NULL);
	const char*option=ipcbus_view_string(ipcbus_view_get(m->value,"option"),NULL);
	if(!reason)return;
	if(!strcmp(reason,"scan"))f->scan=true;
	else if(option&&!strcmp(option,names[FOLLOW_VHDX_SCAN]))f->look=true;
	else if(!strcmp(reason,"state")){
		/* Unlocked, or a handoff was given up: what was refused meanwhile may go now. */
		f->settings=f->look=true;
		f->retries=0;
	}
}

int follow_run(void(*scan)(void)){
	follower f={.bus=ipcbus_create(),.config=-1,.settings=true,.look=true};
	if(f.bus<0){
		aux_log(AUX_LOG_ERR,TAG,"ipcbus: %s",strerror(errno));
		return 1;
	}
	if(ipcbus_subscribe(f.bus,OBJECT,"Changed",on_object,&f)<0||
		ipcbus_watch_method(f.bus,CONF_BUS_PATH,"WatchNamespace",on_config,&f)<0){
		aux_log(AUX_LOG_ERR,TAG,"watch the userdata object and confd: %s",strerror(errno));
		(void)ipcbus_destroy(f.bus);
		return 1;
	}
	for(;;){
		int timeout=-1;
		/* confd came up after us: its first answer makes the namespace's channel. */
		if(f.config<0&&f.settings)f.config=conf_watch(f.bus,CONF_NAMESPACE_SYSTEM,on_config,&f);
		if(f.settings){
			f.settings=false;
			if(apply_settings(&f)){
				/* Only a change of the dm maps passes; a handoff stays, or ends in the next OS. */
				if(f.retries++<RETRY_MAX){
					f.settings=true;
					timeout=RETRY_MS;
				}else aux_log(AUX_LOG_DEBUG,TAG,"settings not applied: busy");
			}
		}
		bool wanted=f.scan,look=f.look;
		f.scan=f.look=false;
		if(wanted||(look&&scan_enabled(f.bus)))scan();
		struct pollfd ready={.fd=f.bus,.events=POLLIN};
		if(poll(&ready,1,timeout)<0&&errno!=EINTR)break;
		if(ipcbus_poll(f.bus,0)<0&&errno!=EINTR)break;
	}
	aux_log(AUX_LOG_ERR,TAG,"ipcbus: %s",strerror(errno));
	(void)ipcbus_destroy(f.bus);
	return 1;
}
