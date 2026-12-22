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
#define GADGET "/kernel/usb/gadget"
static int changed,storage_changed;

static int usb_subject(ipcbus_call*call){
	struct ipcbus_call_subject subject;
	if(ipcbus_call_subject_get(call,&subject)<0)return errno;
	if(subject.role==AUX_ROLE_ADMIN)return 0;
	return subject.role==AUX_ROLE_SERVICE&&
		(!strcmp(subject.unit,"usbd")||!strcmp(subject.unit,"portald"))?0:EACCES;
}

static int32_t read_storage(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	(void)m;
	return hw_read(bus,call,m,STORAGE,ctx);
}

static int32_t gadget_state(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	(void)ctx;
	return hw_read(bus,call,m,GADGET,"State");
}

static int32_t luns(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	ipcbus_result res={0};
	int access=usb_subject(call);
	(void)m;(void)ctx;
	if(access)return -access;
	if(ipcbus_read_property(bus,STORAGE,"Luns",&res)<0)return -errno;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	for(size_t i=0;i<ipcbus_view_count(res.value);i++){
		ipcbus_view row=ipcbus_view_at(res.value,i);
		ipcbus_write_map_begin(&w);
		const char*fields[]={"lun","bytes","read_only","ejected","removable","block_size","prevent","path"};
		for(size_t j=0;j<sizeof(fields)/sizeof(*fields);j++){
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
	int e=usb_subject(call);
	return e?-e:hw_call(bus,call,m,STORAGE,ctx,m->value);
}

static int32_t composition(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	size_t length;
	(void)call;
	const char*selection=ipcbus_view_string(m->value,&length);
	struct ipcbus_call_subject subject;
	(void)ctx;
	if(!selection||strlen(selection)!=length)return -EINVAL;
	int e=hw_subject(m,"usbd");
	if(e){
		if(ipcbus_call_subject_get(call,&subject)<0)return -errno;
		if(subject.role!=AUX_ROLE_ADMIN)return -e;
		e=0;
	}
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	e=ipcbus_write_string(&w,selection);
	if(!e&&ipcbus_write_property_writer(bus,STORAGE,"Composition",&w)<0)e=errno;
	ipcbus_writer_fini(&w);
	return -e;
}

static int32_t admission(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	const char*root="/kernel/usb/device";
	char path[IPCBUS_PATH_MAX];
	int e=usb_subject(call);
	if(e)return -e;
	if(!ctx)return hw_call(bus,call,m,root,"SetDefaultAuthorized",m->value);
	size_t length;
	const char*id=ipcbus_view_string(ipcbus_view_get(m->value,"id"),&length);
	if(!id||!length||length>8||strspn(id,"0123456789abcdef")!=length||id[length])return -EINVAL;
	snprintf(path,sizeof(path),"%s/%s",root,id);
	return hw_call(bus,call,m,path,"SetAuthorized",ipcbus_view_get(m->value,"authorized"));
}

static int32_t devices(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	(void)ctx;
	return hw_call(bus,call,m,"/kernel/usb/device","ListPage",m->value);
}

static void notify_change(int bus,int sub,const ipcbus_message*m,void*data){
	(void)bus;(void)sub;(void)m;(void)data;
	(void)ipcbus_send_channel(changed,NULL);
}

/* Carries no detail: listeners read what they may see through the methods. */
static void notify_storage(int bus,int sub,const ipcbus_message*m,void*data){
	(void)bus;(void)sub;(void)m;(void)data;
	(void)ipcbus_send_channel(storage_changed,NULL);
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
	const char*actions[]={"AddLun","RemoveLun","Eject","TestComposition","ConfirmComposition"};
	int e;
	for(size_t i=0;i<sizeof(actions)/sizeof(*actions);i++)
		if((e=hw_method(s,USB "/storage",actions[i],0500,storage_action,(void*)actions[i])))return e;
	if((e=hw_method(s,USB,"Functions",0555,read_storage,"Composition"))||
	   (e=hw_method(s,USB,"State",0555,gadget_state,NULL))||
	   (e=hw_method(s,USB,"SetComposition",0555,composition,NULL))||
	   (e=hw_method(s,USB,"SetDefaultAuthorized",0500,admission,NULL))||
	   (e=hw_method(s,USB,"SetAuthorized",0500,admission,s))||
	   (e=hw_method(s,USB,"Ports",0555,usbd_ports,s))||
	   (e=hw_method(s,USB,"Devices",0555,devices,NULL))||
	   (e=hw_method(s,USB "/storage","Luns",0555,luns,NULL))||
	   (e=hw_method(s,USB "/storage","Switch",0555,read_storage,"Switch"))||
	   (e=hw_method(s,USB "/adb","Ports",0555,adb_ports,NULL))||
	   (e=hw_method(s,USB "/adb","Pending",0555,adb_action,"Pending"))||
	   (e=hw_method(s,USB "/adb","Authorize",0555,adb_action,"Authorize")))return e;
	if(ipcbus_set_mode(s->bus,0444)<0||
	   (changed=ipcbus_create_channel(s->bus,USB "/adb","Changed"))<0||
	   (storage_changed=ipcbus_create_channel(s->bus,USB "/storage","Changed"))<0||
	   ipcbus_subscribe(s->bus,STORAGE,"Changed",notify_storage,NULL)<0||
	   ipcbus_subscribe_prefix(s->bus,ADB,notify_change,NULL)<0||
	   ipcbus_watch_names(s->bus,ADB,notify_change,NULL)<0)return errno;
	return 0;
}

int main(void){return hw_serve(publish);}
