/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Clock summary attributes under /sys/kernel/clk. */

#include"clock-core.h"
#include<stdio.h>
#include<kernel/fs/sysfs.h>

enum clk_sysfs_kind{
	CLK_SYSFS_RATE,CLK_SYSFS_ENABLE,CLK_SYSFS_PREPARE,CLK_SYSFS_PARENT,
};

typedef struct clk_sysfs_file{
	sysfs_attribute attribute;
	clk_hw*hw;
	enum clk_sysfs_kind kind;
	char path[];
}clk_sysfs_file;

static int clk_sysfs_render(const clk_sysfs_file*file,char**out,size_t*length){
	const clk_hw*parent;
	char*buffer;
	int used;
	uint64_t value;
	unsigned count;
	if(file->kind==CLK_SYSFS_PARENT){
		parent=hw_parent(file->hw);
		if(!(buffer=malloc(strlen(parent?parent->name:"")+2)))return ENOMEM;
		used=snprintf(buffer,strlen(parent?parent->name:"")+2,"%s\n",parent?parent->name:"");
		goto done;
	}
	if(file->kind==CLK_SYSFS_RATE)value=clk_hw_get_rate(file->hw);
	else{
		spinlock_lock(&clock_lock);
		count=file->kind==CLK_SYSFS_ENABLE?file->hw->enable_count:file->hw->prepare_count;
		spinlock_unlock(&clock_lock);
		value=count;
	}
	if(!(buffer=malloc(32)))return ENOMEM;
	used=snprintf(buffer,32,"%llu\n",(unsigned long long)value);
done:
	if(used<0){free(buffer);return EIO;}
	*out=buffer,*length=(size_t)used;
	return 0;
}

static int clk_sysfs_size(void*context,size_t*size){
	char*buffer;
	int r=clk_sysfs_render(context,&buffer,size);
	if(!r)free(buffer);
	return r;
}

static int clk_sysfs_read(
	void*context,uint64_t offset,void*out,size_t size,size_t*done
){
	char*buffer;
	size_t length;
	int r=clk_sysfs_render(context,&buffer,&length);
	if(r)return r;
	*done=offset<length?MIN(size,length-(size_t)offset):0;
	if(*done)memcpy(out,buffer+(size_t)offset,*done);
	free(buffer);
	return 0;
}

static clk_sysfs_file*clk_sysfs_create(
	clk_hw*hw,enum clk_sysfs_kind kind,const char*name
){
	char path[256];
	int used=snprintf(path,sizeof(path),"/kernel/clk/%s/%s",hw->name,name);
	clk_sysfs_file*file;
	if(used<0||(size_t)used>=sizeof(path))return NULL;
	if(!(file=zalloc(sizeof(*file)+(size_t)used+1)))return NULL;
	memcpy(file->path,path,(size_t)used+1);
	file->hw=hw,file->kind=kind;
	file->attribute=(sysfs_attribute){
		.path=file->path,.mode=0444,.context=file,
		.read=clk_sysfs_read,.get_size=clk_sysfs_size,
	};
	return file;
}

int clk_sysfs_withdraw(clk_hw*hw){
	if(!hw)return EINVAL;
	if(!hw->sysfs_files)return 0;
	return sysfs_unregister_attributes(
		(const sysfs_attribute*const*)hw->sysfs_files,hw->sysfs_count
	);
}

int clk_sysfs_restore(clk_hw*hw){
	if(!hw)return EINVAL;
	if(!hw->sysfs_files)return 0;
	return sysfs_register_attributes(
		(const sysfs_attribute*const*)hw->sysfs_files,hw->sysfs_count
	);
}

void clk_sysfs_discard(clk_hw*hw){
	if(!hw)return;
	if(hw->sysfs_files)for(size_t i=0;i<hw->sysfs_count;i++)
		free(hw->sysfs_files[i]);
	free(hw->sysfs_files);
	hw->sysfs_files=NULL,hw->sysfs_count=0;
}

int clk_sysfs_add(clk_hw*hw){
	static const char*const names[]={
		"rate","enable_count","prepare_count","parent",
	};
	static const enum clk_sysfs_kind kinds[]={
		CLK_SYSFS_RATE,CLK_SYSFS_ENABLE,CLK_SYSFS_PREPARE,CLK_SYSFS_PARENT,
	};
	clk_sysfs_file**files;
	size_t count=ARRAY_SIZE(names);
	int r;
	if(!hw||!hw->name||strchr(hw->name,'/'))return EINVAL;
	if(!(files=calloc(count,sizeof(*files))))return ENOMEM;
	for(size_t i=0;i<count;i++)
		if(!(files[i]=clk_sysfs_create(hw,kinds[i],names[i]))){
			r=ENOMEM;
			goto fail;
		}
	if((r=sysfs_register_attributes((const sysfs_attribute*const*)files,count))!=0)
		goto fail;
	hw->sysfs_files=(struct sysfs_attribute**)files;
	hw->sysfs_count=count;
	return 0;
fail:
	for(size_t i=0;i<count;i++)free(files[i]);
	free(files);
	return r;
}
