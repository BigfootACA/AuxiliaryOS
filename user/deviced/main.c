/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdio.h>
#include<string.h>
#include"../hwservice/service.h"

#define DEVICE "/system/device"
static int events;
extern int32_t deviced_firmware(int,ipcbus_call*,const ipcbus_message*,void*);

static int32_t devices(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	hw_service*s=ctx;
	(void)bus;
	return hw_call(s->backend,call,m,"/kernel/device","ListPage",m->value);
}

static int32_t blocks(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	(void)bus;(void)m;
	return hw_read(((hw_service*)ctx)->backend,call,m,"/kernel/devices","Blocks");
}

static int32_t get(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	const char*id=ipcbus_view_string(m->value,NULL);
	char path[IPCBUS_PATH_MAX];
	int backend=((hw_service*)ctx)->backend;
	(void)bus;
	if(!id||!*id||strspn(id,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=strlen(id)||
	   snprintf(path,sizeof(path),"/kernel/device/%s",id)>=(int)sizeof(path))return -EINVAL;
	ipcbus_result result={0};
	int rc=ipcbus_read_properties(backend,path,&result);
	int status=rc<0?-errno:result.status;
	if(status>0){
		static const char*const fields[]={"Id","Parent","Status","StatusName","Driver","FailReason","DeferReason"};
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		for(size_t i=0;i<sizeof(fields)/sizeof(*fields);i++){
			ipcbus_view v=ipcbus_view_get(result.value,fields[i]);
			if(v.at){ipcbus_write_key(&w,fields[i]);ipcbus_write_view(&w,v);}
		}
		ipcbus_write_map_end(&w);
		status=w.error?-w.error:ipcbus_reply_writer(call,0,&w)<0?-errno:0;
		ipcbus_writer_fini(&w);
	}else if(!status)status=-ENOENT;
	ipcbus_result_release(backend,&result);
	return status;
}

static void event(int bus,int sub,const ipcbus_message*m,void*ctx){
	static const char*const keys[]={"SEQNUM","ACTION","DEVPATH","SUBSYSTEM"};
	(void)bus;(void)sub;(void)ctx;
	if(m->type!=IPCBUS_MSG_EVENT)return;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	for(size_t i=0;i<sizeof(keys)/sizeof(*keys);i++){
		ipcbus_view v=ipcbus_view_get(m->value,keys[i]);
		if(v.at){ipcbus_write_key(&w,keys[i]);ipcbus_write_view(&w,v);}
	}
	ipcbus_write_map_end(&w);
	if(!w.error)(void)ipcbus_send_channel_writer(events,&w);
	ipcbus_writer_fini(&w);
}

#ifdef CONFIG_MODULES
static void module_alias(int bus,int sub,const ipcbus_message*m,void*ctx){
	hw_service*s=ctx;
	ipcbus_result result={0};
	(void)bus;(void)sub;
	if(m->type!=IPCBUS_MSG_EVENT&&m->type!=IPCBUS_MSG_LOST)return;
	const char*alias=ipcbus_view_string(m->value,NULL);
	ipcbus_value*req=NULL;
	if(m->type==IPCBUS_MSG_EVENT){
		if(!alias||!(req=ipcbus_value_map()))return;
		if(ipcbus_value_set(req,"name",ipcbus_value_string(alias))){ipcbus_value_free(req);return;}
	}
	(void)ipcbus_call_method(s->backend,"/kernel/modules",req?"Probe":"Autoload",req,&result);
	ipcbus_result_release(s->backend,&result);
	ipcbus_value_free(req);
}

static int32_t module(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	const char*name=ctx;
	if(strcmp(name,"List")){
		int e=hw_subject(m,NULL);
		if(e)return -e;
	}
	return hw_call(bus,call,m,"/kernel/modules",name,m->value);
}
#endif

static int publish(hw_service*s){
	int e;
	if((e=hw_method(s,DEVICE,"Devices",0555,devices,s))||
	   (e=hw_method(s,DEVICE,"Get",0555,get,s))||
	   (e=hw_method(s,DEVICE,"Blocks",0555,blocks,s))||
	   (e=hw_method(s,DEVICE,"Firmware",0555,deviced_firmware,s)))return e;
	if(ipcbus_set_mode(s->bus,0444)<0||
	   (events=ipcbus_create_channel(s->bus,DEVICE,"Events"))<0||
	   ipcbus_subscribe(s->bus,"/kernel/uevent","Events",event,NULL)<0)return errno;
#ifdef CONFIG_MODULES
	if((e=hw_method(s,DEVICE "/modules","List",0555,module,"List"))||
	   (e=hw_method(s,DEVICE "/modules","Load",0500,module,"Load"))||
	   (e=hw_method(s,DEVICE "/modules","Unload",0500,module,"Remove")))return e;
	if(ipcbus_subscribe(s->bus,"/kernel/modules","Alias",module_alias,s)<0)return errno;
	ipcbus_result res={0};
	int rc=ipcbus_call_method(s->backend,"/kernel/modules","Autoload",NULL,&res);
	e=rc<0?errno:res.status<0?-res.status:0;
	ipcbus_result_release(s->backend,&res);
	if(e)return e;
#endif
	return 0;
}

int main(void){return hw_serve(publish);}
