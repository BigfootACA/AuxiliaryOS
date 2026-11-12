/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/firmware/efi-call.h>
#include<efi/boot-variable.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/core/log.h>
#include<kernel/task/sync.h>
#include<stdlib.h>
#include<string.h>

#define FIRMWARE_VARIABLE_PATH "/kernel/efi/firmware/variables"
static mutex variables_lock=mutex_initiator("firmware-variables");
static ipcbus_kmethod*get_method,*set_method,*list_method;

static int status_error(efi_status status){
	switch(status){
		case EFI_SUCCESS:return 0;
		case EFI_NOT_FOUND:return -ENOENT;
		case EFI_UNSUPPORTED:return -EOPNOTSUPP;
		case EFI_WRITE_PROTECTED:return -EROFS;
		case EFI_INVALID_PARAMETER:return -EINVAL;
		case EFI_BUFFER_TOO_SMALL:return -E2BIG;
		case EFI_SECURITY_VIOLATION:return -EACCES;
		case EFI_OUT_OF_RESOURCES:return -ENOSPC;
		default:return -EIO;
	}
}

static int request(ipcbus_view value,char16*wide,const char**name,efi_guid*guid){
	size_t length=0,size=0;
	const void*bytes=ipcbus_view_blob(ipcbus_view_get(value,"Guid"),&size);
	*name=ipcbus_view_string(ipcbus_view_get(value,"Name"),&length);
	if(!*name||!length||length>=256||!bytes||size!=sizeof(*guid))return -EINVAL;
	for(size_t i=0;i<length;i++){
		if(!(*name)[i]||(uint8_t)(*name)[i]>127)return -EINVAL;
		wide[i]=(uint8_t)(*name)[i];
	}
	wide[length]=0;
	memcpy(guid,bytes,sizeof(*guid));
	return 0;
}

static void write_item(ipcbus_writer*w,const char*name,const efi_guid*guid,uint32_t attrs,const void*data,size_t size){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"Name");ipcbus_write_string(w,name);
	ipcbus_write_key(w,"Guid");ipcbus_write_blob(w,guid,sizeof(*guid));
	ipcbus_write_key(w,"Attributes");ipcbus_write_int(w,attrs);
	ipcbus_write_key(w,"Data");ipcbus_write_blob(w,data,size);
	ipcbus_write_map_end(w);
}

static int reply(ipcbus_kcall*call,ipcbus_writer*w){
	const void*data;
	size_t size;
	int r=ipcbus_writer_finish(w,&data,&size);
	if(!r)r=ipcbus_kcall_reply(call,data,size);
	return -r;
}

static int read_value(const char16*name,const efi_guid*guid,uint32_t*attrs,void**data,uintn_t*size){
	*size=0;*data=NULL;
	efi_status status=efi_firmware_variable_get(name,guid,attrs,size,NULL);
	if(status!=EFI_BUFFER_TOO_SMALL)return status_error(status);
	if(!*size||*size>EFI_BOOT_DATA_MAX)return -E2BIG;
	if(!(*data=malloc(*size)))return -ENOMEM;
	status=efi_firmware_variable_get(name,guid,attrs,size,*data);
	if(status!=EFI_SUCCESS){free(*data);*data=NULL;}
	return status_error(status);
}

static int get_variable(ipcbus_kcall*call,void*priv){
	(void)priv;
	char16 wide[256];
	const char*name;
	efi_guid guid;
	uint32_t attrs=0;
	void*data=NULL;
	uintn_t size=0;
	int r=request(ipcbus_kcall_request(call),wide,&name,&guid);
	if(r)return r;
	mutex_lock_uninterruptible(&variables_lock);
	r=read_value(wide,&guid,&attrs,&data,&size);
	mutex_unlock(&variables_lock);
	if(r)return r;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	write_item(&w,name,&guid,attrs,data,size);
	free(data);
	r=reply(call,&w);
	ipcbus_writer_fini(&w);
	return r;
}

static int set_variable(ipcbus_kcall*call,void*priv){
	(void)priv;
	ipcbus_view value=ipcbus_kcall_request(call),blob=ipcbus_view_get(value,"Data");
	char16 wide[256];
	const char*name;
	efi_guid guid;
	int64_t attributes;
	size_t size=0;
	const void*data=ipcbus_view_blob(blob,&size);
	int r=request(value,wide,&name,&guid);
	if(r)return r;
	if(!ipcbus_view_int(ipcbus_view_get(value,"Attributes"),&attributes)||attributes<0||
		(uint64_t)attributes>UINT32_MAX||(!data&&ipcbus_view_type(blob)!=IPCBUS_TYPE_NULL))return -EINVAL;
	uint32_t attrs=(uint32_t)attributes;
	if((r=efi_boot_variable_policy(name,&guid,attrs,size)))return r;
	void*payload=NULL;
	if(size){
		if(!(payload=malloc(size)))return -ENOMEM;
		memcpy(payload,data,size);
		data=payload;
	}
	mutex_lock_uninterruptible(&variables_lock);
	void*combined=NULL;
	if(attrs&EFI_VARIABLE_APPEND_WRITE){
		uint32_t old_attrs=0;
		uintn_t old_size=0;
		r=read_value(wide,&guid,&old_attrs,&combined,&old_size);
		if(r==-ENOENT)r=0;
		if(r)goto done;
		if((old_size&&old_attrs!=(attrs&~EFI_VARIABLE_APPEND_WRITE))||size>EFI_BOOT_DATA_MAX-old_size){r=-EINVAL;goto done;}
		void*merged=realloc(combined,old_size+size?old_size+size:1);
		if(!merged){r=-ENOMEM;goto done;}
		combined=merged;
		if(size)memcpy((uint8_t*)combined+old_size,data,size);
		if((r=efi_boot_variable_payload(name,combined,old_size+size)))goto done;
		if(!size){r=0;goto done;}
		data=combined;size+=old_size;
		attrs&=~EFI_VARIABLE_APPEND_WRITE;
	}else if(size&&(r=efi_boot_variable_payload(name,data,size))){
		goto done;
	}
	efi_status status=efi_firmware_variable_set(wide,&guid,attrs,size,data);
	if(efi_error(status))log_info("firmware SetVariable returned 0x%llx",(unsigned long long)status);
	r=status_error(status);
done:
	free(combined);
	free(payload);
	mutex_unlock(&variables_lock);
	return r;
}

static int list_variables(ipcbus_kcall*call,void*priv){
	(void)priv;
	uintn_t capacity=512;
	char16*wide=calloc(1,capacity);
	if(!wide)return -ENOMEM;
	efi_guid guid={0};
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"Variables");ipcbus_write_array_begin(&w);
	int r=-E2BIG;
	mutex_lock_uninterruptible(&variables_lock);
	for(unsigned i=0;i<4096;i++){
		uintn_t size=capacity;
		efi_status status=efi_firmware_variable_next(&size,wide,&guid);
		if(status==EFI_BUFFER_TOO_SMALL){
			if(size<=capacity||size>EFI_BOOT_DATA_MAX||size%2){r=-E2BIG;break;}
			char16*larger=realloc(wide,size);
			if(!larger){r=-ENOMEM;break;}
			wide=larger;capacity=size;
			status=efi_firmware_variable_next(&size,wide,&guid);
		}
		if(status==EFI_NOT_FOUND){r=0;break;}
		if(status!=EFI_SUCCESS){r=status_error(status);break;}
		if(size<2||size>capacity||size%2||wide[size/2-1]){r=-EPROTO;break;}
		if(size>512)continue;
		char name[256];
		bool ascii=true;
		for(size_t j=0;j<size/2;j++){
			if(wide[j]>127){ascii=false;break;}
			name[j]=(char)wide[j];
		}
		if(!ascii||efi_boot_variable_name(name,&guid,false))continue;
		uint32_t attrs=0;
		uintn_t length=0;
		void*data=NULL;
		int error=read_value(wide,&guid,&attrs,&data,&length);
		if(error){r=error;break;}
		write_item(&w,name,&guid,attrs,data,length);
		free(data);
	}
	mutex_unlock(&variables_lock);
	free(wide);
	ipcbus_write_array_end(&w);ipcbus_write_map_end(&w);
	if(!r)r=reply(call,&w);
	ipcbus_writer_fini(&w);
	return r;
}

static int create(const char*name,ipcbus_kmethod_fn fn,ipcbus_kmethod**out){
	return ipcbus_kmethod_create_service(FIRMWARE_VARIABLE_PATH,name,"bootmgrd",fn,NULL,out);
}

static int prepare(void){
	int r=0;
	mutex_lock_uninterruptible(&variables_lock);
	if(get_method)goto done;
	if(!(r=create("Get",get_variable,&get_method))&&!(r=create("Set",set_variable,&set_method))&&
		!(r=create("List",list_variables,&list_method)))goto done;
	ipcbus_kmethod_destroy(list_method);list_method=NULL;
	ipcbus_kmethod_destroy(set_method);set_method=NULL;
	ipcbus_kmethod_destroy(get_method);get_method=NULL;
done:
	mutex_unlock(&variables_lock);
	return r;
}
REGISTER_IPCBUS_NAMESPACE(efi_firmware_variables,FIRMWARE_VARIABLE_PATH,prepare);
