/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"saved-state.h"
#include<conf.h>
#include<gui/saved-state.h>
#include<gui/session.h>
#include<errno.h>
#include<sys/random.h>
#include<stdio.h>
#include<stdlib.h>
#include<time.h>
#include<unistd.h>

static uint64_t desktop_runtime_epoch(void){
	static uint64_t value;
	if(!value){
		struct timespec now;
		(void)now;
		if(getrandom(&value,sizeof(value),GRND_NONBLOCK)==(ssize_t)sizeof(value))
			value&=INT64_MAX;
		else if(clock_gettime(CLOCK_MONOTONIC,&now)==0)
			value=(((uint64_t)now.tv_sec<<32)^(uint32_t)now.tv_nsec)&INT64_MAX;
		if(!value)value=(((uint64_t)(uint32_t)getpid()<<32)^(uint64_t)getpid())&INT64_MAX;
		if(!value)value=1;
	}
	return value;
}

static ipcbus_value*request_args(const ipcbus_message*m){
	ipcbus_value*args=NULL;
	if(!m||ipcbus_view_type(m->value)!=IPCBUS_TYPE_MAP||
		!(args=ipcbus_value_from_view(m->value))||
		ipcbus_value_set(args,"runtimeEpoch",ipcbus_value_int((int64_t)desktop_runtime_epoch()))<0||
		ipcbus_value_set(args,"controller",ipcbus_value_bool(true))<0){
		ipcbus_value_free(args);return NULL;
	}
	return args;
}

static int property_path(ipcbus_view args,char*path,size_t size){
	int64_t user,app,task,activity,length;
	if(!ipcbus_view_int(ipcbus_view_get(args,"user"),&user)||user<0||
		!ipcbus_view_int(ipcbus_view_get(args,"app"),&app)||app<0||
		!ipcbus_view_int(ipcbus_view_get(args,"task"),&task)||task<0||
		!ipcbus_view_int(ipcbus_view_get(args,"activity"),&activity)||activity<0)return -1;
	length=snprintf(path,size,"%s/u%llu/a%llu/t%llu/x%llu",CONF_SAVED_STATE_PATH,
		(unsigned long long)user,(unsigned long long)app,(unsigned long long)task,
		(unsigned long long)activity);
	return length<0||(size_t)length>=size?-1:0;
}

static int forward(desktop_saved_state_store*store,ipcbus_call*call,const ipcbus_message*m,const char*method){
	ipcbus_value*args,*value;ipcbus_result result={0};int r,saved;
	if(!(args=request_args(m)))return -EINVAL;
	r=ipcbus_call_method(store->bus,CONF_SAVED_STATE_PATH,method,args,&result);saved=errno;ipcbus_value_free(args);
	if(r<0){errno=saved;return -errno;}
	if(result.status<0){r=result.status;ipcbus_result_release(store->bus,&result);return r;}
	value=ipcbus_value_from_view(result.value);saved=errno;ipcbus_result_release(store->bus,&result);if(!value){errno=saved;return -errno;}
	r=ipcbus_reply(call,0,value);saved=errno;ipcbus_value_free(value);errno=saved;return r<0?-errno:0;
}

static int32_t on_save(int bus,ipcbus_call*call,const ipcbus_message*m,void*userdata){
	desktop_saved_state_store*store=userdata;ipcbus_value*args,*value;ipcbus_result result={0};int r,saved;
	(void)bus;
	if(!(args=request_args(m)))return -EINVAL;
	r=ipcbus_call_method(store->bus,CONF_SAVED_STATE_PATH,"BindActivity",args,&result);
	ipcbus_value_free(args);
	if(r<0)return -errno;
	if(result.status<0){r=result.status;ipcbus_result_release(store->bus,&result);return r;}
	ipcbus_result_release(store->bus,&result);
	if(!(args=request_args(m)))return -ENOMEM;
	r=ipcbus_call_method(store->bus,CONF_SAVED_STATE_PATH,"ArmSave",args,&result);
	ipcbus_value_free(args);
	if(r<0)return -errno;
	if(result.status<0){r=result.status;ipcbus_result_release(store->bus,&result);return r;}
	ipcbus_result_release(store->bus,&result);
	if(!(args=request_args(m)))return -ENOMEM;
	r=ipcbus_call_method(store->bus,CONF_SAVED_STATE_PATH,"CommitSave",args,&result);
	ipcbus_value_free(args);
	if(r<0)return -errno;
	if(result.status<0){r=result.status;ipcbus_result_release(store->bus,&result);return r;}
	value=ipcbus_value_from_view(result.value);saved=errno;ipcbus_result_release(store->bus,&result);if(!value){errno=saved;return -errno;}
	r=ipcbus_reply(call,0,value);saved=errno;ipcbus_value_free(value);errno=saved;return r<0?-errno:0;
}

static int32_t on_restore(int bus,ipcbus_call*call,const ipcbus_message*m,void*userdata){
	desktop_saved_state_store*store=userdata;ipcbus_value*args,*value,*state=NULL,*metadata=NULL;ipcbus_result result={0};char path[IPCBUS_PATH_MAX];int r,saved;
	(void)bus;
	if(!(args=request_args(m)))return -EINVAL;
	r=ipcbus_call_method(store->bus,CONF_SAVED_STATE_PATH,"BindActivity",args,&result);
	ipcbus_value_free(args);
	if(r<0)return -errno;
	if(result.status<0){r=result.status;ipcbus_result_release(store->bus,&result);return r;}
	ipcbus_result_release(store->bus,&result);
	if(property_path(m->value,path,sizeof(path))<0||
		ipcbus_read_property(store->bus,path,"State",&result)<0){return -errno;}
	state=ipcbus_value_from_view(result.value);ipcbus_result_release(store->bus,&result);
	if(!state)return -ENOMEM;
	if(ipcbus_read_property(store->bus,path,"Metadata",&result)<0){saved=errno;ipcbus_value_free(state);errno=saved;return -errno;}
	metadata=ipcbus_value_from_view(result.value);ipcbus_result_release(store->bus,&result);
	if(!metadata){ipcbus_value_free(state);return -ENOMEM;}
	value=ipcbus_value_map();
	if(!value){ipcbus_value_free(state);ipcbus_value_free(metadata);return -ENOMEM;}
	if(ipcbus_value_set(value,"payload",state)<0||ipcbus_value_set(value,"metadata",metadata)<0){
		ipcbus_value_free(value);return -ENOMEM;
	}
	/* The property values are transferred into the reply map. */
	r=ipcbus_reply(call,0,value);ipcbus_value_free(value);return r<0?-errno:0;
}

static int32_t on_drop(int bus,ipcbus_call*call,const ipcbus_message*m,void*userdata){
	desktop_saved_state_store*store=userdata;(void)bus;
	return forward(store,call,m,"DropActivity");
}

int desktop_saved_state_open(desktop_saved_state_store*store,int bus){
	static const char*const names[]={"SaveState","RestoreState","DropState","ReclaimState"};
	static ipcbus_method_cb callbacks[]={on_save,on_restore,on_drop,on_save};
	if(!store||bus<0){errno=EINVAL;return -1;}
	*store=(desktop_saved_state_store){.bus=bus};
	for(size_t i=0;i<sizeof(store->methods)/sizeof(*store->methods);i++)store->methods[i]=-1;
	for(size_t i=0;i<sizeof(names)/sizeof(*names);i++){
		store->methods[i]=ipcbus_create_method(store->bus,GUI_SAVED_STATE_PATH,names[i],callbacks[i],store);
		if(store->methods[i]<0){int saved=errno;desktop_saved_state_close(store);errno=saved;return -1;}
		if(ipcbus_chmod(store->methods[i],0500)<0){int saved=errno;desktop_saved_state_close(store);errno=saved;return -1;}
	}
	return 0;
}

void desktop_saved_state_close(desktop_saved_state_store*store){
	if(!store)return;
	for(size_t i=0;i<sizeof(store->methods)/sizeof(*store->methods);i++)
		if(store->methods[i]>=0)ipcbus_close(store->methods[i]);
	*store=(desktop_saved_state_store){.bus=-1};
}
