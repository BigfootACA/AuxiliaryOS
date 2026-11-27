/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/saved-state.h>
#include<gui/bus.h>
#include<conf.h>
#include<errno.h>
#include<sys/random.h>
#include<time.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static uint64_t app_id(const char*app){
	uint64_t hash=UINT64_C(1469598103934665603);
	if(!app) return 0;
	for(const unsigned char*p=(const unsigned char*)app;*p;p++)hash=(hash^*p)*UINT64_C(1099511628211);
	return hash&INT64_MAX;
}

static uint64_t runtime_epoch(void){
	static uint64_t value;
	if(!value){
		struct timespec now;
		(void)now;
		if(getrandom(&value,sizeof(value),GRND_NONBLOCK)==(ssize_t)sizeof(value))
			value&=INT64_MAX;
		else if(clock_gettime(CLOCK_MONOTONIC,&now)==0)
			value=(((uint64_t)now.tv_sec<<32)^(uint32_t)now.tv_nsec)&INT64_MAX;
		if(!value)value=((uint64_t)(uint32_t)getpid()<<32)^(uint64_t)getpid();
		if(!value)value=1;
	}
	return value;
}

static int property_path(const char*app,uint64_t task,uint64_t activity,char*path,size_t size){
	int length=snprintf(path,size,"%s/u%u/a%llu/t%llu/x%llu",CONF_SAVED_STATE_PATH,
		(unsigned)getuid(),(unsigned long long)app_id(app),(unsigned long long)task,
		(unsigned long long)activity);
	return length<0||(size_t)length>=size?-1:0;
}

static int call_state(const char*method,ipcbus_value*args,ipcbus_value**out){
	ipcbus_result result={0};int bus,r,saved;
	if(!args){errno=ENOMEM;return -1;}
	if((bus=gui_bus())<0){ipcbus_value_free(args);return -1;}
	r=ipcbus_call_method(bus,CONF_SAVED_STATE_PATH,method,args,&result);saved=errno;ipcbus_value_free(args);
	if(r<0){ipcbus_result_release(bus,&result);errno=saved;return -1;}
	if(result.status<0){r=-result.status;ipcbus_result_release(bus,&result);errno=r;return -1;}
	if(out){*out=ipcbus_value_from_view(result.value);if(!*out){saved=errno;ipcbus_result_release(bus,&result);errno=saved;return -1;}}
	ipcbus_result_release(bus,&result);return 0;
}

static int add_key(ipcbus_value*args,const char*name,uint64_t value){
	if(value>INT64_MAX){errno=EOVERFLOW;return -1;}
	return ipcbus_value_set(args,name,ipcbus_value_int((int64_t)value));
}

static ipcbus_value*base_args(const char*app,uint64_t task,uint64_t activity){
	ipcbus_value*args=ipcbus_value_map();uid_t uid=getuid();
	if(!args||add_key(args,"user",uid)<0||add_key(args,"app",app_id(app))<0||
		add_key(args,"task",task)<0||add_key(args,"activity",activity)<0||
		add_key(args,"runtimeEpoch",runtime_epoch())<0){ipcbus_value_free(args);return NULL;}
	return args;
}

int gui_saved_state_save(const char*app,uint64_t task,uint64_t activity,int64_t schema,uint64_t expected_revision,const ipcbus_value*state,uint64_t*revision){
	ipcbus_value*args,*result=NULL;uint64_t command=expected_revision+1;
	if(!app||!state||schema<=0||expected_revision==UINT64_MAX)return -1;
	if(!(args=base_args(app,task,activity))||ipcbus_value_set(args,"schema",ipcbus_value_int(schema))<0||
		add_key(args,"generation",1)<0){ipcbus_value_free(args);goto fail;}
	if(call_state("BindActivity",args,&result)<0)goto fail;
	ipcbus_value_free(result);result=NULL;
	if(!(args=base_args(app,task,activity))||add_key(args,"command",command)<0){ipcbus_value_free(args);goto fail;}
	if(call_state("ArmSave",args,&result)<0)goto fail;
	ipcbus_value_free(result);result=NULL;
	if(!(args=base_args(app,task,activity))||add_key(args,"command",command)<0||add_key(args,"expectedRevision",expected_revision)<0||
		ipcbus_value_set(args,"schema",ipcbus_value_int(schema))<0){ipcbus_value_free(args);goto fail;}
	{
		ipcbus_writer writer;ipcbus_value*copy;ipcbus_writer_init(&writer,NULL,0);
		if(ipcbus_value_write(state,&writer)<0||!(copy=ipcbus_value_from_view(ipcbus_view_root(writer.buf,writer.len,NULL)))){ipcbus_writer_fini(&writer);goto fail;}
		if(ipcbus_value_set(args,"payload",copy)<0){ipcbus_value_free(copy);ipcbus_writer_fini(&writer);goto fail;}
		ipcbus_writer_fini(&writer);
	}
	if(call_state("CommitSave",args,&result)<0)goto fail;
	if(revision&&!ipcbus_value_as_int(ipcbus_value_get(result,"revision"),(int64_t*)revision)){ipcbus_value_free(result);errno=EPROTO;return -1;}
	ipcbus_value_free(result);return 0;
fail:ipcbus_value_free(result);return -1;
}

int gui_saved_state_restore(const char*app,uint64_t task,uint64_t activity,int64_t schema,ipcbus_value**state,uint64_t*revision,bool*found){
	ipcbus_value*args,*result=NULL;int64_t stored_schema,stored_revision;char path[IPCBUS_PATH_MAX];int bus;
	if(!state||!found||!app||schema<=0)return -1;
	*state=NULL;*found=false;
	if(!(args=base_args(app,task,activity)))return -1;
	if(ipcbus_value_set(args,"schema",ipcbus_value_int(schema))<0||
		add_key(args,"generation",1)<0){ipcbus_value_free(args);return -1;}
	if(call_state("BindActivity",args,&result)<0)return -1;
	ipcbus_value_free(result);result=NULL;
	if((bus=gui_bus())<0||property_path(app,task,activity,path,sizeof(path))<0)return -1;
	{
		ipcbus_result metadata={0};
		if(ipcbus_read_property(bus,path,"Metadata",&metadata)<0||
			!ipcbus_view_int(ipcbus_view_get(metadata.value,"schema"),&stored_schema)||
			!ipcbus_view_int(ipcbus_view_get(metadata.value,"revision"),&stored_revision)||stored_revision<0){
			ipcbus_result_release(bus,&metadata);errno=EPROTO;return -1;
		}
		ipcbus_result_release(bus,&metadata);
	}
	if(revision)*revision=(uint64_t)stored_revision;
	if(stored_schema==schema){
		ipcbus_result value_result={0};ipcbus_value*value;
		if(ipcbus_read_property(bus,path,"State",&value_result)<0){errno=EPROTO;return -1;}
		value=ipcbus_value_from_view(value_result.value);
		if(value&&ipcbus_value_type(value)!=IPCBUS_TYPE_NULL){*state=value;*found=true;}else ipcbus_value_free(value);
		ipcbus_result_release(bus,&value_result);
	}
	return 0;
}

int gui_saved_state_clear(const char*app,uint64_t task,uint64_t activity,uint64_t expected_revision){
	ipcbus_value*args=base_args(app,task,activity);if(!args||expected_revision>INT64_MAX)return -1;
	if(add_key(args,"runtimeEpoch",runtime_epoch())<0||add_key(args,"expectedRevision",expected_revision)<0){ipcbus_value_free(args);return -1;}
	return call_state("DropActivity",args,NULL);
}
