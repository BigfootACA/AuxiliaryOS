/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Radio kill-switch attributes under /sys/class/rfkill. */

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/fs/sysfs.h>
#include<kernel/radio/rfkill.h>

enum rfkill_sysfs_kind{
	RFKILL_SYSFS_INDEX,RFKILL_SYSFS_NAME,RFKILL_SYSFS_TYPE,
	RFKILL_SYSFS_SOFT,RFKILL_SYSFS_HARD,
};

typedef struct rfkill_sysfs_file{
	sysfs_attribute attribute;
	rfkill*rfk;
	enum rfkill_sysfs_kind kind;
	char path[];
}rfkill_sysfs_file;

static unsigned next_id;

static int rfkill_sysfs_render(
	const rfkill_sysfs_file*file,char**out,size_t*length
){
	const char*text=NULL;
	char*buffer;
	bool blocked=false;
	int used,r;
	switch(file->kind){
		case RFKILL_SYSFS_INDEX:goto number;
		case RFKILL_SYSFS_NAME:text=file->rfk->name;break;
		case RFKILL_SYSFS_TYPE:text=rfkill_type_name(file->rfk->type);break;
		case RFKILL_SYSFS_SOFT:
			if((r=rfkill_get_soft_blocked(file->rfk,&blocked))!=0)return r;
			if(!(buffer=malloc(4)))return ENOMEM;
			memcpy(buffer,blocked?"1\n":"0\n",3);
			*out=buffer,*length=2;
			return 0;
		case RFKILL_SYSFS_HARD:
			if((r=rfkill_get_hard_blocked(file->rfk,&blocked))!=0)return r;
			if(!(buffer=malloc(4)))return ENOMEM;
			memcpy(buffer,blocked?"1\n":"0\n",3);
			*out=buffer,*length=2;
			return 0;
		default:return EINVAL;
	}
	if(!text)return EIO;
	if(!(buffer=malloc(strlen(text)+2)))return ENOMEM;
	used=snprintf(buffer,strlen(text)+2,"%s\n",text);
	goto done;
number:
	if(!(buffer=malloc(32)))return ENOMEM;
	used=snprintf(buffer,32,"%u\n",file->rfk->sysfs_index);
done:
	if(used<0){free(buffer);return EIO;}
	*out=buffer,*length=(size_t)used;
	return 0;
}

static int rfkill_sysfs_size(void*context,size_t*size){
	char*buffer;
	int r=rfkill_sysfs_render(context,&buffer,size);
	if(!r)free(buffer);
	return r;
}

static int rfkill_sysfs_read(
	void*context,uint64_t offset,void*out,size_t size,size_t*done
){
	char*buffer;
	size_t length;
	int r=rfkill_sysfs_render(context,&buffer,&length);
	if(r)return r;
	*done=offset<length?MIN(size,length-(size_t)offset):0;
	if(*done)memcpy(out,buffer+(size_t)offset,*done);
	free(buffer);
	return 0;
}

static int rfkill_sysfs_write(void*context,const void*buffer,size_t size){
	const rfkill_sysfs_file*file=context;
	uint64_t value;
	int r;
	if(file->kind!=RFKILL_SYSFS_SOFT)return EACCES;
	if((r=sysfs_parse_u64(buffer,size,&value)))return r;
	if(value>1)return EINVAL;
	return rfkill_set_block(file->rfk,value!=0);
}

static rfkill_sysfs_file*rfkill_sysfs_create(
	rfkill*rfk,enum rfkill_sysfs_kind kind,const char*name,bool writeable
){
	char path[128];
	int used=snprintf(path,sizeof(path),"/class/rfkill/rfkill%u/%s",
		rfk->sysfs_index,name);
	rfkill_sysfs_file*file;
	if(used<0||(size_t)used>=sizeof(path))return NULL;
	if(!(file=zalloc(sizeof(*file)+(size_t)used+1)))return NULL;
	memcpy(file->path,path,(size_t)used+1);
	file->rfk=rfk,file->kind=kind;
	file->attribute=(sysfs_attribute){
		.path=file->path,.mode=writeable?0644:0444,.context=file,
		.read=rfkill_sysfs_read,.get_size=rfkill_sysfs_size,
		.write=writeable?rfkill_sysfs_write:NULL,
	};
	return file;
}

int rfkill_sysfs_remove(rfkill*rfk){
	int r;
	if(!rfk)return EINVAL;
	if(!rfk->sysfs_files)return 0;
	if((r=sysfs_unregister_attributes(
		(const sysfs_attribute*const*)rfk->sysfs_files,rfk->sysfs_count
	))!=0)return r;
	for(size_t i=0;i<rfk->sysfs_count;i++)free(rfk->sysfs_files[i]);
	free(rfk->sysfs_files);
	rfk->sysfs_files=NULL,rfk->sysfs_count=0;
	return 0;
}

int rfkill_sysfs_add(rfkill*rfk){
	static const char*const names[]={"index","name","type","soft","hard"};
	static const enum rfkill_sysfs_kind kinds[]={
		RFKILL_SYSFS_INDEX,RFKILL_SYSFS_NAME,RFKILL_SYSFS_TYPE,
		RFKILL_SYSFS_SOFT,RFKILL_SYSFS_HARD,
	};
	rfkill_sysfs_file**files;
	size_t count=ARRAY_SIZE(names);
	int r;
	if(!rfk)return EINVAL;
	if(strchr(rfk->name,'/'))return EINVAL;
	rfk->sysfs_index=__atomic_fetch_add(&next_id,1,__ATOMIC_RELAXED);
	if(!(files=calloc(count,sizeof(*files))))return ENOMEM;
	for(size_t i=0;i<count;i++)
		if(!(files[i]=rfkill_sysfs_create(
			rfk,kinds[i],names[i],kinds[i]==RFKILL_SYSFS_SOFT
		))){
			r=ENOMEM;
			goto fail;
		}
	if((r=sysfs_register_attributes((const sysfs_attribute*const*)files,count))!=0)
		goto fail;
	rfk->sysfs_files=(struct sysfs_attribute**)files;
	rfk->sysfs_count=count;
	return 0;
fail:
	for(size_t i=0;i<count;i++)free(files[i]);
	free(files);
	return r;
}
