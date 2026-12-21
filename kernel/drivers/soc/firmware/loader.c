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
#include<kernel/task/sync.h>
#include<kernel/security/security.h>
#include<kernel/security/read-file.h>

static char firmware_custom_path[FILE_PATH_MAX];
static completion firmware_root=completion_initiator("firmware-root");
static completion firmware_storage=completion_initiator("firmware-storage");

void firmware_root_ready(void){
	complete_all(&firmware_root);
}

bool firmware_root_available(void){
	uintn_t flags=spinlock_lock_irqsave(&firmware_root.lock);
	bool ready=firmware_root.all||firmware_root.done!=0;
	spinlock_unlock_irqrestore(&firmware_root.lock,flags);
	return ready;
}

int firmware_root_wait(void){
	return wait_for_completion(&firmware_root);
}

void firmware_storage_ready(void){
	complete_all(&firmware_storage);
}

bool firmware_storage_available(void){
	uintn_t flags=spinlock_lock_irqsave(&firmware_storage.lock);
	bool ready=firmware_storage.all||firmware_storage.done!=0;
	spinlock_unlock_irqrestore(&firmware_storage.lock,flags);
	return ready;
}

int firmware_storage_wait(void){
	return wait_for_completion(&firmware_storage);
}

#ifdef CONFIG_FULL_SELFTEST
static firmware_wait_test_hook firmware_wait_test_fn;
static void*firmware_wait_test_arg;

void firmware_test_set_wait_hook(firmware_wait_test_hook hook,void*private){
	firmware_wait_test_fn=hook;
	firmware_wait_test_arg=private;
}

void firmware_test_reset_ready(void){
	completion_reinit(&firmware_root);
	completion_reinit(&firmware_storage);
}
#endif

static bool firmware_completion_ready(completion*c){
	uintn_t flags;
	bool ready;
	if(!c)return false;
	flags=spinlock_lock_irqsave(&c->lock);
	ready=c->all||c->done!=0;
	spinlock_unlock_irqrestore(&c->lock,flags);
	return ready;
}

int firmware_wait_cancelable(
	bool storage,completion*cancel,firmware_available_fn available,void*private
){
	completion*ready=storage?&firmware_storage:&firmware_root;
	wait_queue*queues[2];
	wait_queue_entry entries[ARRAY_SIZE(queues)];
	if(!cancel)return storage?firmware_storage_wait():firmware_root_wait();
	queues[0]=&ready->wait,queues[1]=&cancel->wait;
	for(;;){
		if(available?available(storage,private):
			(storage?firmware_storage_available():firmware_root_available()))return 0;
		if(firmware_completion_ready(cancel))return ECANCELED;
		int r=wait_queue_prepare_many(entries,queues,ARRAY_SIZE(queues),0,false);
		if(r)return r;
		if(available?available(storage,private):
			(storage?firmware_storage_available():firmware_root_available())){
			wait_queue_cancel_prepared();
			return 0;
		}
		if(firmware_completion_ready(cancel)){
			wait_queue_cancel_prepared();
			return ECANCELED;
		}
#ifdef CONFIG_FULL_SELFTEST
		if(firmware_wait_test_fn)
			firmware_wait_test_fn(storage,firmware_wait_test_arg);
#endif
		r=wait_queue_sleep_prepared();
		if(r)return r;
	}
}

REGISTER_CMDLINE(firmware_class_path){
	.key="firmware_class.path=",
	.type=cmd_cb_str,
	.target.ptr=firmware_custom_path,
	.val_len=sizeof(firmware_custom_path),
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

/* Opens root/name; path receives the joined name. */
static int firmware_open_at(file**out,const char*root,const char*name,char path[FILE_PATH_MAX]){
	const char*separator;
	int written;
	if(unlikely(!out||!root||!root[0]||!name||!name[0]))return EINVAL;
	separator=root[strlen(root)-1U]=='/'?"":"/";
	written=snprintf(path,FILE_PATH_MAX,"%s%s%s",root,separator,name);
	if(unlikely(written<0||written>=FILE_PATH_MAX))return ENAMETOOLONG;
	return file_open(NULL,out,path,FILE_READ);
}

/*
 * Absolute paths and URLs are opened as given; relative names are searched in
 * firmware_class.path and the default directories. Device-specific locations
 * such as firmware partitions are the requesting driver's to try afterwards.
 * path receives the name that was opened.
 */
static int firmware_open(file**out,const char*name,char path[FILE_PATH_MAX]){
	static const char*const roots[]={"/lib/firmware","/usr/lib/firmware"};
	int r=ENOENT;
	if(unlikely(!out||!firmware_name_valid(name)))return EINVAL;
	*out=NULL;
	if(name[0]=='/'||file_path_is_url(name)){
		strlcpy(path,name,FILE_PATH_MAX);
		if(file_path_is_url(name))
			return file_open_mode(NULL,out,name,FILE_READ|FILE_URL,0);
		return file_open(NULL,out,name,FILE_READ);
	}
	if(firmware_custom_path[0]){
		r=firmware_open_at(out,firmware_custom_path,name,path);
		if(!r)return 0;
		if(!firmware_not_found(r)&&r!=ENAMETOOLONG)return r;
	}
	for(size_t index=0;index<ARRAY_SIZE(roots);index++){
		r=firmware_open_at(out,roots[index],name,path);
		if(!r)return 0;
		if(!firmware_not_found(r)&&r!=ENAMETOOLONG)return r;
	}
	return r;
}

/* Companion files such as MDT .bNN segments are looked for next to the reference first. */
static int firmware_open_relative(file**out,const firmware*reference,const char*name,char path[FILE_PATH_MAX]){
	const char*base;
	int r;
	if(!reference||!reference->source||!reference->source->parent)return firmware_open(out,name,path);
	if(unlikely(!firmware_name_valid(name)))return EINVAL;
	base=strrchr(name,'/');
	base=base?base+1U:name;
	strlcpy(path,base,FILE_PATH_MAX);
	r=file_open(reference->source->parent,out,base,FILE_READ);
	if(!r||!firmware_not_found(r))return r;
	return firmware_open(out,name,path);
}

/* Every load is announced at verbose level, so a missing image can be traced before its consumer reports it. */
static void firmware_log_loading(device*dev,const char*name){
	if(dev)dev_verb(dev,"loading firmware %s",name?:"(null)");
	else log_verb("loading firmware %s",name?:"(null)");
}

int request_firmware(const firmware**out,const char*name,device*dev){
	char path[FILE_PATH_MAX];
	firmware*fw=NULL;
	file*fo=NULL;
	void*data=NULL;
	size_t size=0;
	int r;
	if(unlikely(!out))return EINVAL;
	*out=NULL;
	firmware_log_loading(dev,name);
	if((r=firmware_open(&fo,name,path))!=0)goto fail;
	if(unlikely((r=security_read_file_all(fo,READING_FIRMWARE,&data,&size))!=0))goto fail;
	if(unlikely(!(fw=zalloc(sizeof(*fw)))||!(fw->name=strdup(path)))){
		r=ENOMEM;
		goto fail;
	}
	fw->data=data,fw->size=size,fw->allocation=data,fw->source=fo;
	fo=NULL;
	*out=fw;
	return 0;
fail:
	if(fw)free(fw);
	if(fo)file_unref(fo);
	if(data)mm_mem_free(data);
	/* A missing image is the caller's to report: it may try elsewhere or defer. */
	if(dev&&!firmware_missing(r))dev_error(dev,"failed to load firmware %s: %s",name?:"(null)",strerror(r));
	return r;
}

int request_firmware_in(const firmware**out,const char*directory,const char*name,device*dev){
	char path[FILE_PATH_MAX];
	const char*base,*separator;
	int written;
	if(unlikely(!out))return EINVAL;
	*out=NULL;
	if(unlikely(!directory||!directory[0]||!name||!name[0]))return EINVAL;
	base=strrchr(name,'/');
	base=base?base+1:name;
	if(unlikely(!firmware_name_valid(base)))return EINVAL;
	separator=directory[strlen(directory)-1U]=='/'?"":"/";
	written=snprintf(path,sizeof(path),"%s%s%s",directory,separator,base);
	if(unlikely(written<0||(size_t)written>=sizeof(path)))return ENAMETOOLONG;
	return request_firmware(out,path,dev);
}

static int request_firmware_into_buf_common(
	const firmware*reference,const firmware**out,const char*name,
	device*dev,void*buffer,size_t capacity
){
	char path[FILE_PATH_MAX];
	firmware*fw=NULL;
	file*fo=NULL;
	file_read_guard*guard=NULL;
	void*staging=NULL;
	size_t size=0;
	int r;
	if(unlikely(!out||!buffer||!capacity))return EINVAL;
	*out=NULL;
	firmware_log_loading(dev,name);
	if((r=firmware_open_relative(&fo,reference,name,path))!=0)goto fail;
	if((r=file_read_guard_acquire(fo,&guard))!=0)goto fail;
	if(unlikely((r=file_get_size(fo,&size))!=0))goto fail;
	if(unlikely(!size)){
		r=ENODATA;
		goto fail;
	}
	if(unlikely(size>capacity)){
		r=EFBIG;
		goto fail;
	}
	if(!(staging=mm_mem_alloc(size))){r=ENOMEM;goto fail;}
	if((r=security_kernel_read_file(fo,READING_FIRMWARE,true)))goto fail;
	if(unlikely((r=file_pread(fo,0,staging,size))!=0))goto fail;
	if((r=security_kernel_post_read_file(fo,staging,size,READING_FIRMWARE)))goto fail;
	if(unlikely(!(fw=zalloc(sizeof(*fw)))||!(fw->name=strdup(path)))){
		r=ENOMEM;
		goto fail;
	}
	memcpy(buffer,staging,size);
	fw->data=buffer,fw->size=size,fw->source=fo;
	fo=NULL;
	*out=fw;
	mm_mem_free(staging);staging=NULL;
	file_read_guard_release(guard);guard=NULL;
	return 0;
fail:
	if(guard)file_read_guard_release(guard);
	if(staging)mm_mem_free(staging);
	if(fw)free(fw);
	if(fo)file_unref(fo);
	if(dev&&!firmware_missing(r))dev_error(dev,"failed to load firmware %s: %s",name?:"(null)",strerror(r));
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
	free(fw->name);
	free((void*)fw);
}
