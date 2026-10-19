/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Filesystem-backed firmware loader, modelled after Linux firmware_class.
 */

#define TAG "firmware"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<value.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/driver.h>
#include<kernel/fs/filesystem.h>
#include<kernel/firmware/firmware.h>
#include<kernel/mm/memory.h>

static char firmware_custom_path[FILE_PATH_MAX];
static char firmware_partition[FILE_NAME_MAX];
static char firmware_slot_suffix[16];

REGISTER_CMDLINE(firmware_class_path){
	.key="firmware_class.path=",
	.type=cmd_cb_str,
	.target.ptr=firmware_custom_path,
	.val_len=sizeof(firmware_custom_path),
};

REGISTER_CMDLINE(firmware_class_partition){
	.key="firmware_class.partition=",
	.type=cmd_cb_str,
	.target.ptr=firmware_partition,
	.val_len=sizeof(firmware_partition),
};

REGISTER_CMDLINE(androidboot_slot_suffix){
	.key="androidboot.slot_suffix=",
	.type=cmd_cb_str,
	.target.ptr=firmware_slot_suffix,
	.val_len=sizeof(firmware_slot_suffix),
};

static bool firmware_name_valid(const char*name){
	const char*component;
	size_t length;
	if(unlikely(!name||!name[0]))return false;
	if(file_path_is_url(name))return strlen(name)<FILE_PATH_MAX;
	if(name[0]=='/')return strlen(name)<FILE_PATH_MAX;
	for(component=name;*component;){
		const char*slash=strchr(component,'/');
		length=slash?(size_t)(slash-component):strlen(component);
		if(!length||(length==1U&&component[0]=='.')||(length==2U&&component[0]=='.'&&component[1]=='.'))return false;
		if(!slash)break;
		component=slash+1;
	}
	return strlen(name)<FILE_PATH_MAX;
}

static bool firmware_not_found(int error){
	return error==ENOENT||error==ENOTDIR;
}

static int firmware_open_at(file**out,const char*root,const char*name){
	char path[FILE_PATH_MAX];
	const char*separator;
	int written;
	if(unlikely(!out||!root||!root[0]||!name||!name[0]))return EINVAL;
	separator=root[strlen(root)-1U]=='/'?"":"/";
	written=snprintf(path,sizeof(path),"%s%s%s",root,separator,name);
	if(unlikely(written<0||(size_t)written>=sizeof(path)))return ENAMETOOLONG;
	return file_open(NULL,out,path,FILE_READ);
}

static int firmware_open_partition(file**out,const char*label,const char*name){
	char root[FILE_PATH_MAX];
	int written;
	if(unlikely(!out||!label||!label[0]||!name||!name[0]))return EINVAL;
	if(unlikely(strchr(label,'/')||strchr(label,']')))return EINVAL;
	written=snprintf(root,sizeof(root),"vfat://[block:partlabel:%s]/image",label);
	if(unlikely(written<0||(size_t)written>=sizeof(root)))return ENAMETOOLONG;
	return firmware_open_at(out,root,name);
}

static int firmware_open_vendor_partition(file**out,const char*label,const char*name){
	char root[FILE_PATH_MAX];
	int written;
	if(unlikely(!out||!label||!label[0]||!name||!name[0]))return EINVAL;
	if(unlikely(strchr(label,'/')||strchr(label,']')))return EINVAL;
	written=snprintf(root,sizeof(root),"ext4://[block:partlabel:%s]/firmware",label);
	if(unlikely(written<0||(size_t)written>=sizeof(root)))return ENAMETOOLONG;
	return firmware_open_at(out,root,name);
}

static int firmware_open_partition_fallback(file**out,const char*name){
	const char*base=firmware_partition[0]?firmware_partition:"modem";
	char slotted[FILE_NAME_MAX];
	int written,r;
	if(firmware_partition[0])return firmware_open_partition(out,base,name);
	if(firmware_slot_suffix[0]){
		written=snprintf(slotted,sizeof(slotted),"%s%s",base,firmware_slot_suffix);
		if(unlikely(written<0||(size_t)written>=sizeof(slotted)))return ENAMETOOLONG;
		r=firmware_open_partition(out,slotted,name);
		if(!r||!firmware_not_found(r))return r;
	}
	return firmware_open_partition(out,base,name);
}

static int firmware_open_vendor_fallback(file**out,const char*name){
	char slotted[FILE_NAME_MAX];
	int written,r;
	if(firmware_slot_suffix[0]){
		written=snprintf(slotted,sizeof(slotted),"vendor%s",firmware_slot_suffix);
		if(unlikely(written<0||(size_t)written>=sizeof(slotted)))return ENAMETOOLONG;
		r=firmware_open_vendor_partition(out,slotted,name);
		if(!r||!firmware_not_found(r))return r;
	}
	return firmware_open_vendor_partition(out,"vendor",name);
}

static int firmware_open(file**out,const char*name){
	static const char*const roots[]={"/lib/firmware","/usr/lib/firmware"};
	int partition_error=ENOENT,vendor_error=ENOENT,r=ENOENT;
	if(unlikely(!out||!firmware_name_valid(name)))return EINVAL;
	*out=NULL;
	if(name[0]=='/'||file_path_is_url(name))return file_open(NULL,out,name,FILE_READ);
	if(firmware_custom_path[0]){
		r=firmware_open_at(out,firmware_custom_path,name);
		if(!r)return 0;
		if(!firmware_not_found(r)&&r!=ENAMETOOLONG)return r;
	}
	partition_error=firmware_open_partition_fallback(out,name);
	if(!partition_error)return 0;
	vendor_error=firmware_open_vendor_fallback(out,name);
	if(!vendor_error)return 0;
	for(size_t index=0;index<ARRAY_SIZE(roots);index++){
		r=firmware_open_at(out,roots[index],name);
		if(!r)return 0;
		if(!firmware_not_found(r)&&r!=ENAMETOOLONG)return r;
	}
	if(!firmware_not_found(partition_error))return partition_error;
	return !firmware_not_found(vendor_error)?vendor_error:r;
}

static int firmware_open_relative(file**out,const firmware*reference,const char*name){
	const char*base;
	int r;
	if(!reference||!reference->source||!reference->source->parent)return firmware_open(out,name);
	if(unlikely(!firmware_name_valid(name)))return EINVAL;
	base=strrchr(name,'/');
	base=base?base+1U:name;
	r=file_open(reference->source->parent,out,base,FILE_READ);
	if(!r||!firmware_not_found(r))return r;
	return firmware_open(out,name);
}

/* Every load is announced, so a missing image is visible before its consumer reports it. */
static void firmware_log_loading(device*dev,const char*name){
	if(dev)dev_info(dev,"loading firmware %s",name?:"(null)");
	else log_info("loading firmware %s",name?:"(null)");
}

int request_firmware(const firmware**out,const char*name,device*dev){
	firmware*fw=NULL;
	file*fo=NULL;
	void*data=NULL;
	size_t size=0;
	int r;
	if(unlikely(!out))return EINVAL;
	*out=NULL;
	firmware_log_loading(dev,name);
	if((r=firmware_open(&fo,name))!=0)goto fail;
	if(unlikely((r=file_read_all(fo,&data,&size))!=0))goto fail;
	if(unlikely(!(fw=zalloc(sizeof(*fw))))){
		r=ENOMEM;
		goto fail;
	}
	fw->data=data,fw->size=size,fw->allocation=data,fw->source=fo;
	fo=NULL;
	*out=fw;
	return 0;
fail:
	if(fo)file_unref(fo);
	if(data)mm_mem_free(data);
	if(dev&&r!=ENOENT&&r!=ENOTDIR)dev_error(dev,"failed to load firmware %s: %s",name?:"(null)",strerror(r));
	return r;
}

static int request_firmware_into_buf_common(
	const firmware*reference,const firmware**out,const char*name,
	device*dev,void*buffer,size_t capacity
){
	firmware*fw=NULL;
	file*fo=NULL;
	size_t size=0;
	int r;
	if(unlikely(!out||!buffer||!capacity))return EINVAL;
	*out=NULL;
	firmware_log_loading(dev,name);
	if((r=firmware_open_relative(&fo,reference,name))!=0)goto fail;
	if(unlikely((r=file_get_size(fo,&size))!=0))goto fail;
	if(unlikely(!size)){
		r=ENODATA;
		goto fail;
	}
	if(unlikely(size>capacity)){
		r=EFBIG;
		goto fail;
	}
	if(unlikely((r=file_pread(fo,0,buffer,size))!=0))goto fail;
	if(unlikely(!(fw=zalloc(sizeof(*fw))))){
		r=ENOMEM;
		goto fail;
	}
	fw->data=buffer,fw->size=size,fw->source=fo;
	fo=NULL;
	*out=fw;
	return 0;
fail:
	if(fo)file_unref(fo);
	if(dev&&r!=ENOENT&&r!=ENOTDIR)dev_error(dev,"failed to load firmware %s: %s",name?:"(null)",strerror(r));
	return r;
}

int request_firmware_into_buf(
	const firmware**out,const char*name,device*dev,void*buffer,size_t capacity
){
	return request_firmware_into_buf_common(NULL,out,name,dev,buffer,capacity);
}

int request_firmware_into_buf_relative(
	const firmware*reference,const firmware**out,const char*name,
	device*dev,void*buffer,size_t capacity
){
	return request_firmware_into_buf_common(reference,out,name,dev,buffer,capacity);
}

void release_firmware(const firmware*fw){
	if(!fw)return;
	if(fw->source)file_unref(fw->source);
	if(fw->allocation)mm_mem_free(fw->allocation);
	free((void*)fw);
}
