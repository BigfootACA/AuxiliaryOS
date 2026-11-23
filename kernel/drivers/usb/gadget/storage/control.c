/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "usb-storage"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include"storage.h"

static ipcbus_kproperty*lun_property;
static ipcbus_kproperty*composition_property;
static ipcbus_kproperty*switch_property;
static ipcbus_kchannel*changed_channel;
static mutex publication_lock=mutex_initiator("usb-storage-properties");
static mutex switch_publication_lock=mutex_initiator("usb-switch-properties");

static void storage_control_changed(const char*kind){
	ipcbus_writer w;
	const void*data;
	size_t length;
	if(!changed_channel)return;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"kind");ipcbus_write_string(&w,kind);
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&length))
		(void)ipcbus_kchannel_send(changed_channel,data,length);
	ipcbus_writer_fini(&w);
}

void storage_control_update(void){
	ipcbus_writer w;
	const void*data;
	size_t length;
	if(!lun_property)return;
	mutex_lock_uninterruptible(&publication_lock);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	mutex_lock_uninterruptible(&storage_lock);
	for(unsigned i=0;i<STORAGE_LUNS;i++){
		storage_lun*lun=&storage_luns[i];
		if(!lun->used)continue;
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"lun");ipcbus_write_int(&w,i);
		ipcbus_write_key(&w,"path");ipcbus_write_string(&w,lun->path);
		ipcbus_write_key(&w,"bytes");ipcbus_write_int(&w,lun->bytes);
		ipcbus_write_key(&w,"block_size");ipcbus_write_int(&w,lun->block_size);
		ipcbus_write_key(&w,"read_only");ipcbus_write_bool(&w,lun->read_only);
		ipcbus_write_key(&w,"removable");ipcbus_write_bool(&w,lun->removable);
		ipcbus_write_key(&w,"ejected");ipcbus_write_bool(&w,lun->ejected);
		ipcbus_write_key(&w,"prevent");ipcbus_write_bool(&w,lun->prevent);
		ipcbus_write_map_end(&w);
	}
	mutex_unlock(&storage_lock);
	ipcbus_write_array_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&length))
		(void)ipcbus_kproperty_set(lun_property,data,length);
	ipcbus_writer_fini(&w);
	mutex_unlock(&publication_lock);
	storage_control_changed("luns");
}

static int get_id(ipcbus_view request,unsigned*id){
	int64_t value;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP||
	   !ipcbus_view_int(ipcbus_view_get(request,"lun"),&value)||value<0||value>=STORAGE_LUNS)return EINVAL;
	*id=value;
	return 0;
}

static int add_lun(ipcbus_kcall*call,void*private){
	ipcbus_view request=ipcbus_kcall_request(call),value,file_value;
	const char*path;
	file*backing=NULL;
	char*copy;
	size_t length;
	unsigned id;
	bool ro=true,removable=true;
	int r;
	(void)private;
	if((r=get_id(request,&id)))return -r;
	file_value=ipcbus_view_get(request,"file");
	path=ipcbus_view_string(ipcbus_view_get(request,"path"),&length);
	if(file_value.at&&ipcbus_view_get(request,"path").at)return -EINVAL;
	if(!file_value.at&&(!path||!length||length>=FILE_PATH_MAX||
	   memchr(path,0,length)))return -EINVAL;
	value=ipcbus_view_get(request,"read_only");
	if(value.at&&!ipcbus_view_is_null(value)&&!ipcbus_view_bool(value,&ro))return -EINVAL;
	value=ipcbus_view_get(request,"removable");
	if(value.at&&!ipcbus_view_is_null(value)&&!ipcbus_view_bool(value,&removable))return -EINVAL;
	if(file_value.at){
		if(!(backing=ipcbus_kcall_file(call,file_value)))return -EINVAL;
		r=storage_lun_add_file(id,backing,ro,removable);
	}else{
		if(!(copy=malloc(length+1)))return -ENOMEM;
		memcpy(copy,path,length);copy[length]=0;
		r=storage_lun_add(id,copy,ro,removable);
		free(copy);
	}
	if(!r)storage_control_update();
	return -r;
}

static int remove_lun(ipcbus_kcall*call,void*private){
	unsigned id;
	int r=get_id(ipcbus_kcall_request(call),&id);
	(void)private;
	if(!r)r=storage_lun_remove(id);
	if(!r)storage_control_update();
	return -r;
}

static int eject_lun(ipcbus_kcall*call,void*private){
	unsigned id;
	int r=get_id(ipcbus_kcall_request(call),&id);
	(void)private;
	if(r)return -r;
	r=storage_lun_eject(&storage_luns[id],0);
	if(!r)storage_control_update();
	return -r;
}

static int request_composition(ipcbus_view value,unsigned seconds,uint64_t*generation){
	const char*text;
	char selection[CMDLINE_VALUE_MAX];
	size_t length;
	int r;
	text=ipcbus_view_string(value,&length);
	if(!text||!length||length>=sizeof(selection)||memchr(text,0,length))return -EINVAL;
	memcpy(selection,text,length);selection[length]=0;
	r=usb_composite_request_functions(selection,seconds,generation);
	return -r;
}

static int set_composition(ipcbus_kproperty*property,ipcbus_view value,
	const ipcbus_sender*sender,void*private){
	int r;
	(void)property;(void)sender;(void)private;
	r=request_composition(value,0,NULL);
	return r?:1;
}

static void publish_switch(void){
	ipcbus_writer w;
	usb_composite_switch status;
	char selection[CMDLINE_VALUE_MAX];
	const void*data;
	size_t length;
	/* Teardown waits for LUN workers, which publish their own state. */
	mutex_lock_uninterruptible(&switch_publication_lock);
	if(usb_composite_get_functions(selection,sizeof(selection)))goto out;
	usb_composite_switch_status(&status);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_string(&w,selection);
	if(!ipcbus_writer_finish(&w,&data,&length))
		(void)ipcbus_kproperty_set(composition_property,data,length);
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,status.generation);
	ipcbus_write_key(&w,"deadline_ms");ipcbus_write_int(&w,status.deadline);
	ipcbus_write_key(&w,"pending");ipcbus_write_bool(&w,status.pending);
	ipcbus_write_key(&w,"testing");ipcbus_write_bool(&w,status.testing);
	ipcbus_write_key(&w,"error");ipcbus_write_int(&w,status.error);
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&length))
		(void)ipcbus_kproperty_set(switch_property,data,length);
	ipcbus_writer_fini(&w);
	storage_control_changed("composition");
out:
	mutex_unlock(&switch_publication_lock);
}

static int test_composition(ipcbus_kcall*call,void*private){
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_writer w;
	const void*data;
	size_t length;
	int64_t seconds;
	uint64_t generation;
	int r;
	(void)private;
	if(!ipcbus_view_int(ipcbus_view_get(request,"seconds"),&seconds)||seconds<1||seconds>3600)return -EINVAL;
	r=request_composition(ipcbus_view_get(request,"composition"),seconds,&generation);
	if(r)return r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,generation);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return -r;
}

static int confirm_composition(ipcbus_kcall*call,void*private){
	int64_t generation;
	(void)private;
	if(!ipcbus_view_int(ipcbus_view_get(ipcbus_kcall_request(call),"generation"),&generation)||generation<1)
		return -EINVAL;
	return -usb_composite_confirm(generation);
}

void storage_control_init(void){
	static const char*const names[]={"AddLun","RemoveLun","Eject","TestComposition","ConfirmComposition"};
	static const ipcbus_kmethod_fn methods[]={add_lun,remove_lun,eject_lun,test_composition,confirm_composition};
	ipcbus_kmethod*objects[ARRAY_SIZE(names)]={0};
	ipcbus_writer w;
	const void*data;
	size_t length;
	char selection[CMDLINE_VALUE_MAX];
	int r=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);ipcbus_write_array_end(&w);
	if(!(r=ipcbus_writer_finish(&w,&data,&length)))
		r=ipcbus_kproperty_create_mode(STORAGE_BUS_PATH,"Luns",IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,data,length,NULL,NULL,&lun_property);
	if(!r)r=ipcbus_kproperty_set_perm(lun_property,0,0,0644,NULL,0);
	ipcbus_writer_fini(&w);
	if(!r)r=usb_composite_get_functions(selection,sizeof(selection));
	ipcbus_writer_init(&w,NULL,0);
	if(!r)r=ipcbus_write_string(&w,selection);
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kproperty_create_mode(STORAGE_BUS_PATH,"Composition",IPCBUS_PROP_REVIEW,IPCBUS_SYSTEM_ONLY|0644,
		data,length,set_composition,NULL,&composition_property);
	if(!r)r=ipcbus_kproperty_set_perm(composition_property,IPCBUS_UID_USBD,
		IPCBUS_GROUP_USBD,
		0660,NULL,0);
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w,NULL,0);
	if(!r)r=ipcbus_write_map_begin(&w);
	if(!r)r=ipcbus_write_map_end(&w);
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kproperty_create_mode(STORAGE_BUS_PATH,"Switch",IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,
		data,length,NULL,NULL,&switch_property);
	ipcbus_writer_fini(&w);
	if(!r)r=ipcbus_kproperty_set_perm(switch_property,0,0,0644,NULL,0);
	if(!r)r=ipcbus_kchannel_create_mode(STORAGE_BUS_PATH,"Changed",IPCBUS_SYSTEM_ONLY|0444,
		&changed_channel);
	for(unsigned i=0;!r&&i<ARRAY_SIZE(names);i++){
		bool proxied=methods[i]!=test_composition;

		if(proxied)
			r=ipcbus_kmethod_create_service(STORAGE_BUS_PATH,names[i],"usbd",methods[i],NULL,&objects[i]);
		else
			r=ipcbus_kmethod_create_group(STORAGE_BUS_PATH,names[i],0,0,0700,methods[i],NULL,&objects[i]);
		if(!r&&proxied)r=ipcbus_kmethod_set_perm(objects[i],IPCBUS_UID_USBD,IPCBUS_GROUP_USBD,0700,NULL,0);
	}
	if(!r){usb_composite_switch_notify(publish_switch);publish_switch();return;}
	for(unsigned i=0;i<ARRAY_SIZE(names);i++)ipcbus_kmethod_destroy(objects[i]);
	ipcbus_kproperty_destroy(composition_property);composition_property=NULL;
	ipcbus_kproperty_destroy(switch_property);switch_property=NULL;
	ipcbus_kproperty_destroy(lun_property);lun_property=NULL;
	ipcbus_kchannel_destroy(changed_channel);changed_channel=NULL;
	log_error("storage control failed: %s",strerror(r));
}

REGISTER_TASK_INIT(storage_control_init);
