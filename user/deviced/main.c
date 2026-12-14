/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdio.h>
#include<string.h>
#include<sys/capability.h>
#include"../hwservice/service.h"

#define DEVICE "/system/device"
static int events;
extern int32_t deviced_firmware(int,ipcbus_call*,const ipcbus_message*,void*);

static int32_t devices(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	hw_service*s=ctx;
	ipcbus_result result={0};
	struct ipcbus_call_subject subject;
	bool detail=false;
	ipcbus_writer writer;
	ipcbus_writer request;
	int rc,e;
	(void)bus;
	if(ipcbus_call_subject_get(call,&subject)<0)return -errno;
	detail=subject.role==AUX_ROLE_ADMIN||
		(subject.role==AUX_ROLE_SERVICE&&!strcmp(subject.unit,"deviced"));
	ipcbus_writer_init(&request,NULL,0);
	if(m->value.at)ipcbus_write_view(&request,m->value);
	else ipcbus_write_null(&request);
	rc=request.error?-1:ipcbus_call_method_writer(s->backend,"/kernel/device","ListPage",&request,&result);
	ipcbus_writer_fini(&request);
	if(rc<0)return -errno;
	if(result.status<0){e=-result.status;goto out;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"entries");ipcbus_write_array_begin(&writer);
	ipcbus_view entries=ipcbus_view_get(result.value,"entries");
	for(size_t i=0;i<ipcbus_view_count(entries);i++){
		ipcbus_view row=ipcbus_view_at(entries,i);
		ipcbus_write_map_begin(&writer);
		for(size_t j=0;j<ipcbus_view_count(row);j++){
			const char*key=ipcbus_view_key_at(row,j,NULL);
			if(!detail&&strcmp(key,"Id")&&strcmp(key,"Status"))continue;
			ipcbus_write_key(&writer,key);ipcbus_write_view(&writer,ipcbus_view_get(row,key));
		}
		ipcbus_write_map_end(&writer);
	}
	ipcbus_write_array_end(&writer);
	static const char*const tail[]={"generation","next",NULL};
	for(size_t i=0;tail[i];i++){
		ipcbus_write_key(&writer,tail[i]);
		ipcbus_write_view(&writer,ipcbus_view_get(result.value,tail[i]));
	}
	ipcbus_write_map_end(&writer);
	e=writer.error?-writer.error:ipcbus_reply_writer(call,
		(int32_t)ipcbus_view_count(entries),&writer)<0?-errno:0;
	ipcbus_writer_fini(&writer);
out:
	ipcbus_result_release(s->backend,&result);
	return -e;
}

static int32_t blocks(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	(void)bus;(void)m;
	return hw_read(((hw_service*)ctx)->backend,call,m,"/kernel/devices","Blocks");
}

static int32_t get(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	const char*id=ipcbus_view_string(m->value,NULL);
	char path[IPCBUS_PATH_MAX];
	int backend=((hw_service*)ctx)->backend;
	struct ipcbus_call_subject subject;
	(void)bus;
	if(!id||!*id||strspn(id,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=strlen(id)||
	   snprintf(path,sizeof(path),"/kernel/device/%s",id)>=(int)sizeof(path))return -EINVAL;
	if(ipcbus_call_subject_get(call,&subject)<0)return -errno;
	static const char*const public_fields[]={"Name","Status"};
	static const char*const system_fields[]={"Name","Parent","Status","StatusName","Driver","FailReason","DeferReason"};
	bool detail=subject.role==AUX_ROLE_ADMIN||
		(subject.role==AUX_ROLE_SERVICE&&!strcmp(subject.unit,"deviced"));
	const char*const*fields=detail?system_fields:public_fields;
	size_t nfields=detail?sizeof(system_fields)/sizeof(*system_fields):
		sizeof(public_fields)/sizeof(*public_fields);
	ipcbus_writer w;
	int e=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	for(size_t i=0;!e&&i<nfields;i++){
		ipcbus_result result={0};
		if(ipcbus_read_property(backend,path,fields[i],&result)<0)e=errno;
		else{
			ipcbus_write_key(&w,i?fields[i]:"Id");
			e=ipcbus_write_view(&w,result.value);
		}
		ipcbus_result_release(backend,&result);
	}
	ipcbus_write_map_end(&w);
	if(!e)e=w.error?:ipcbus_reply_writer(call,0,&w)<0?errno:0;
	ipcbus_writer_fini(&w);
	return -e;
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
static int module_events;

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
	if(!ipcbus_call_method(s->backend,"/kernel/modules",req?"Probe":"Autoload",req,&result)&&result.status>=0)
		(void)ipcbus_send_channel(module_events,NULL);
	ipcbus_result_release(s->backend,&result);
	ipcbus_value_free(req);
}

static int32_t module(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	const char*name=ctx;
	if(strcmp(name,"List")){
		int e=hw_subject(m,NULL);
		if(e)return -e;
		struct ipcbus_call_subject subject;
		if(ipcbus_call_subject_get(call,&subject)<0)return -errno;
		if(!subject.role)return -EACCES;
		if(!(subject.effective_caps&(1ULL<<CAP_SYS_MODULE)))return -EPERM;
	}
	int rc=hw_call(bus,call,m,"/kernel/modules",name,m->value);
	if(rc>=0&&strcmp(name,"List"))(void)ipcbus_send_channel(module_events,NULL);
	return rc;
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
	   (e=hw_method(s,DEVICE "/modules","Probe",0500,module,"Probe"))||
	   (e=hw_method(s,DEVICE "/modules","Unload",0500,module,"Remove")))return e;
	if(ipcbus_set_mode(s->bus,0444)<0||(module_events=ipcbus_create_channel(s->bus,DEVICE "/modules","Events"))<0||
	   ipcbus_subscribe(s->bus,"/kernel/modules","Alias",module_alias,s)<0)return errno;
	ipcbus_result res={0};
	int rc=ipcbus_call_method(s->backend,"/kernel/modules","Autoload",NULL,&res);
	e=rc<0?errno:res.status<0?-res.status:0;
	ipcbus_result_release(s->backend,&res);
	if(e)return e;
#endif
	return 0;
}

int main(void){return hw_serve(publish);}
