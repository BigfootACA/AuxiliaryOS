/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include"../hwservice/service.h"

#define USB "/system/usb"
#define STORAGE "/kernel/usb/storage"
#define ADB "/kernel/usb/adb"
static int changed;

#ifdef CONFIG_FULL_SELFTEST
typedef struct composition_probe{
	ipcbus_call*call;
}composition_probe;

typedef struct composition_selftest{
	bool done;
	int error;
}composition_selftest;

static void composition_probe_done(int bus,int handle,const ipcbus_message*message,void*opaque){
	composition_probe*probe=opaque;
	int status=message->error?-message->error:message->status;
	(void)bus;(void)handle;
	(void)ipcbus_reply(probe->call,status,NULL);
	free(probe);
}

static int32_t test_composition(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	const char*selection=ipcbus_view_string(message->value,NULL);
	ipcbus_writer writer;
	composition_probe*probe;
	int handle,error;
	(void)opaque;
	if(message->uid)return -EPERM;
	if(!selection)return -EINVAL;
	if(!(probe=calloc(1,sizeof(*probe))))return -ENOMEM;
	probe->call=ipcbus_defer(call);
	if(!probe->call){free(probe);return -errno;}
	ipcbus_writer_init(&writer,NULL,0);
	error=ipcbus_write_string(&writer,selection);
	if(!error)handle=ipcbus_call_method_async_writer(bus,USB,"SetComposition",
		&writer,2000,composition_probe_done,probe);
	else handle=-1;
	if(handle<0){
		error=error?:errno;
		ipcbus_writer_fini(&writer);
		(void)ipcbus_reply(probe->call,-error,NULL);
		free(probe);
		return 0;
	}
	ipcbus_writer_fini(&writer);
	return 0;
}

static void composition_selftest_done(int bus,int handle,const ipcbus_message*message,void*opaque){
	composition_selftest*test=opaque;
	(void)bus;(void)handle;
	test->error=message->error?:-message->status;
	test->done=true;
}

static int test_composition_selftest(hw_service*s){
	composition_selftest test={0};
	ipcbus_writer writer;
	ipcbus_result result={0};
	const char*selection;
	size_t length;
	uint64_t deadline=1000;
	int handle,error;
	ipcbus_writer_init(&writer,NULL,0);
	error=ipcbus_write_string(&writer,"adb");
	if(!error)handle=ipcbus_call_method_async_writer(s->bus,USB,"SetComposition",
		&writer,2000,composition_selftest_done,&test);
	else handle=-1;
	ipcbus_writer_fini(&writer);
	if(handle<0)return error?:errno;
	while(!test.done&&deadline){
		error=ipcbus_poll(s->bus,10);
		if(error<0&&errno!=EINTR)return errno;
		deadline--;
	}
	if(!test.done)return ETIMEDOUT;
	if(test.error)return test.error;
	if(ipcbus_read_property(s->bus,STORAGE,"Composition",&result)<0){
		error=errno;ipcbus_result_release(s->bus,&result);return error;
	}
	if(result.status<0){error=-result.status;ipcbus_result_release(s->bus,&result);return error;}
	selection=ipcbus_view_string(result.value,&length);
	error=!selection||length!=3||memcmp(selection,"adb",3)?EPROTO:0;
	ipcbus_result_release(s->bus,&result);
	return error;
}
#endif

static int32_t read_storage(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	(void)m;
	return hw_read(bus,call,m,STORAGE,ctx);
}

static int32_t luns(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	ipcbus_result res={0};
	(void)ctx;
	if(ipcbus_read_property(bus,STORAGE,"Luns",&res)<0)return -errno;
	bool detail=!hw_subject(m,NULL);
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	for(size_t i=0;i<ipcbus_view_count(res.value);i++){
		ipcbus_view row=ipcbus_view_at(res.value,i);
		ipcbus_write_map_begin(&w);
		const char*fields[]={"lun","bytes","read_only","ejected","removable","path"};
		for(size_t j=0;j<sizeof(fields)/sizeof(*fields);j++){
			if(!detail&&!strcmp(fields[j],"path"))continue;
			ipcbus_view v=ipcbus_view_get(row,fields[j]);
			if(v.at){ipcbus_write_key(&w,fields[j]);ipcbus_write_view(&w,v);}
		}
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	int rc=w.error?-w.error:ipcbus_reply_writer(call,0,&w)<0?-errno:0;
	ipcbus_writer_fini(&w);
	ipcbus_result_release(bus,&res);
	return rc;
}

static int32_t storage_action(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	int e=hw_subject(m,NULL);
	return e?-e:hw_call(bus,call,m,STORAGE,ctx,m->value);
}

static int32_t composition(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	size_t length;
	(void)call;
	const char*selection=ipcbus_view_string(m->value,&length);
	(void)ctx;
	if(!selection||strlen(selection)!=length)return -EINVAL;
	int e=hw_subject(m,"usbd");
	if(e)return -e;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	e=ipcbus_write_string(&w,selection);
	if(!e&&ipcbus_write_property_writer(bus,STORAGE,"Composition",&w)<0)e=errno;
	ipcbus_writer_fini(&w);
	return -e;
}

static int32_t devices(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	(void)ctx;
	return hw_call(bus,call,m,"/kernel/usb/device","ListPage",m->value);
}

static void notify_change(int bus,int sub,const ipcbus_message*m,void*data){
	(void)bus;(void)sub;(void)m;(void)data;
	(void)ipcbus_send_channel(changed,NULL);
}

static int32_t adb_ports(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	ipcbus_list_cursor cursor={0};
	ipcbus_writer w;
	int e=hw_subject(m,"portald");
	(void)m;(void)ctx;
	if(e)return -e;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	while(!cursor.done&&!w.error){
		ipcbus_result page={0};
		if(ipcbus_list_page(bus,ADB,&cursor,&page)<0){e=errno;break;}
		if(page.status<0){e=-page.status;ipcbus_result_release(bus,&page);break;}
		for(size_t i=0;i<ipcbus_view_count(page.value);i++){
			ipcbus_view row=ipcbus_view_at(page.value,i);
			const char*path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
			const char*name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
			if(!name||strcmp(name,"Pending")||!path||strncmp(path,ADB "/",sizeof(ADB)))continue;
			const char*id=path+sizeof(ADB);
			if(!*id||id[strspn(id,"0123456789")])continue;
			char*end;
			unsigned long port=strtoul(id,&end,10);
			if(!*end&&port&&port<=UINT_MAX)ipcbus_write_int(&w,port);
		}
		ipcbus_result_release(bus,&page);
	}
	ipcbus_write_array_end(&w);
	if(!e)e=w.error?:ipcbus_reply_writer(call,0,&w)<0?errno:0;
	ipcbus_writer_fini(&w);
	return -e;
}

static int32_t adb_action(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	char path[48];
	int64_t port;
	int e=hw_subject(m,"portald");
	if(e)return -e;
	if(!ipcbus_view_int(ipcbus_view_get(m->value,"port"),&port)||port<1||port>UINT_MAX)return -EINVAL;
	snprintf(path,sizeof(path),ADB "/%u",(unsigned)port);
	return hw_call(bus,call,m,path,ctx,m->value);
}

static int publish(hw_service*s){
	const char*actions[]={"AddLun","RemoveLun","Eject","ConfirmComposition"};
	int e;
	for(size_t i=0;i<sizeof(actions)/sizeof(*actions);i++)
		if((e=hw_method(s,USB "/storage",actions[i],0500,storage_action,(void*)actions[i])))return e;
	if((e=hw_method(s,USB,"Functions",0555,read_storage,"Composition"))||
	   (e=hw_method(s,USB,"SetComposition",0555,composition,NULL))||
	   (e=hw_method(s,USB,"Devices",0555,devices,NULL))||
	   (e=hw_method(s,USB "/storage","Luns",0555,luns,NULL))||
	   (e=hw_method(s,USB "/storage","Switch",0555,read_storage,"Switch"))||
	   (e=hw_method(s,USB "/adb","Ports",0555,adb_ports,NULL))||
	   (e=hw_method(s,USB "/adb","Pending",0555,adb_action,"Pending"))||
	   (e=hw_method(s,USB "/adb","Authorize",0555,adb_action,"Authorize")))return e;
#ifdef CONFIG_FULL_SELFTEST
	if((e=test_composition_selftest(s)))return e;
	if((e=hw_method(s,USB,"TestComposition",0700,test_composition,NULL)))return e;
#endif
	if(ipcbus_set_mode(s->bus,0444)<0||
	   (changed=ipcbus_create_channel(s->bus,USB "/adb","Changed"))<0||
	   ipcbus_subscribe_prefix(s->bus,ADB,notify_change,NULL)<0||
	   ipcbus_watch_names(s->bus,ADB,notify_change,NULL)<0)return errno;
	return 0;
}

int main(void){return hw_serve(publish);}
