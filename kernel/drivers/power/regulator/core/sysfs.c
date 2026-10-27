/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Regulator status attributes under /sys/class/regulator. */

#include"regulator-private.h"
#include<stdio.h>
#include<kernel/fs/sysfs.h>

enum regulator_sysfs_kind{
	REGULATOR_SYSFS_NAME,REGULATOR_SYSFS_STATE,
	REGULATOR_SYSFS_MICROVOLTS,REGULATOR_SYSFS_MIN,
	REGULATOR_SYSFS_MAX,REGULATOR_SYSFS_USERS,
};

typedef struct regulator_sysfs_file{
	sysfs_attribute attribute;
	regulator_dev*rdev;
	enum regulator_sysfs_kind kind;
	char path[];
}regulator_sysfs_file;

static unsigned next_id;

static int regulator_voltage_locked(regulator_dev*rdev){
	const regulator_ops*ops=rdev->desc->ops;
	int selector;
	if(ops&&ops->get_voltage_sel){
		if((selector=ops->get_voltage_sel(rdev))<0)return selector;
		return regulator_voltage_at(rdev,(unsigned)selector);
	}
	if(rdev->desc->n_voltages==1)return regulator_voltage_at(rdev,0);
	return ENOTSUP;
}

static int regulator_sysfs_render(
	const regulator_sysfs_file*file,char**out,size_t*length
){
	const regulator_ops*ops=file->rdev->desc->ops;
	const char*state;
	char*buffer;
	uint32_t unsigned_value;
	int value,r,used;
	if(file->kind==REGULATOR_SYSFS_NAME||file->kind==REGULATOR_SYSFS_STATE){
		if(file->kind==REGULATOR_SYSFS_NAME)state=file->rdev->name;
		else{
			mutex_lock_uninterruptible(&file->rdev->lock);
			if(ops&&ops->is_enabled)r=ops->is_enabled(file->rdev);
			else r=file->rdev->use_count?1:0;
			mutex_unlock(&file->rdev->lock);
			if(r<0)return r;
			state=r?"enabled":"disabled";
		}
		if(!(buffer=malloc(strlen(state)+2)))return ENOMEM;
		used=snprintf(buffer,strlen(state)+2,"%s\n",state);
		goto done;
	}
	if(file->kind==REGULATOR_SYSFS_MIN||file->kind==REGULATOR_SYSFS_MAX){
		unsigned_value=file->kind==REGULATOR_SYSFS_MIN?
			file->rdev->constraints.min_uV:file->rdev->constraints.max_uV;
		if(!(buffer=malloc(32)))return ENOMEM;
		used=snprintf(buffer,32,"%u\n",unsigned_value);
		goto done;
	}
	mutex_lock_uninterruptible(&file->rdev->lock);
	if(file->kind==REGULATOR_SYSFS_MICROVOLTS)
		value=regulator_voltage_locked(file->rdev);
	else value=(int)file->rdev->use_count;
	mutex_unlock(&file->rdev->lock);
	if(value<0)return value;
	if(!(buffer=malloc(32)))return ENOMEM;
	used=snprintf(buffer,32,"%d\n",value);
done:
	if(used<0){free(buffer);return EIO;}
	*out=buffer,*length=(size_t)used;
	return 0;
}

static int regulator_sysfs_size(void*context,size_t*size){
	char*buffer;
	int r=regulator_sysfs_render(context,&buffer,size);
	if(!r)free(buffer);
	return r;
}

static int regulator_sysfs_read(
	void*context,uint64_t offset,void*out,size_t size,size_t*done
){
	char*buffer;
	size_t length;
	int r=regulator_sysfs_render(context,&buffer,&length);
	if(r)return r;
	*done=offset<length?MIN(size,length-(size_t)offset):0;
	if(*done)memcpy(out,buffer+(size_t)offset,*done);
	free(buffer);
	return 0;
}

static regulator_sysfs_file*regulator_sysfs_create(
	regulator_dev*rdev,enum regulator_sysfs_kind kind,const char*name
){
	char path[128];
	int used=snprintf(
		path,sizeof(path),"/class/regulator/regulator%u/%s",rdev->id,name
	);
	regulator_sysfs_file*file;
	if(used<0||(size_t)used>=sizeof(path))return NULL;
	if(!(file=zalloc(sizeof(*file)+(size_t)used+1)))return NULL;
	memcpy(file->path,path,(size_t)used+1);
	file->rdev=rdev,file->kind=kind;
	file->attribute=(sysfs_attribute){
		.path=file->path,.mode=0444,.context=file,
		.read=regulator_sysfs_read,.get_size=regulator_sysfs_size,
	};
	return file;
}

int regulator_sysfs_withdraw(regulator_dev*rdev){
	if(!rdev)return EINVAL;
	if(!rdev->sysfs_files)return 0;
	return sysfs_unregister_attributes(
		(const sysfs_attribute*const*)rdev->sysfs_files,rdev->sysfs_count
	);
}

int regulator_sysfs_restore(regulator_dev*rdev){
	if(!rdev)return EINVAL;
	if(!rdev->sysfs_files)return 0;
	return sysfs_register_attributes(
		(const sysfs_attribute*const*)rdev->sysfs_files,rdev->sysfs_count
	);
}

void regulator_sysfs_discard(regulator_dev*rdev){
	if(!rdev)return;
	if(rdev->sysfs_files)for(size_t i=0;i<rdev->sysfs_count;i++)
		free(rdev->sysfs_files[i]);
	free(rdev->sysfs_files);
	rdev->sysfs_files=NULL,rdev->sysfs_count=0;
}

int regulator_sysfs_add(regulator_dev*rdev){
	static const char*const names[]={
		"name","state","microvolts","min_microvolts","max_microvolts","num_users",
	};
	static const enum regulator_sysfs_kind kinds[]={
		REGULATOR_SYSFS_NAME,REGULATOR_SYSFS_STATE,
		REGULATOR_SYSFS_MICROVOLTS,REGULATOR_SYSFS_MIN,
		REGULATOR_SYSFS_MAX,REGULATOR_SYSFS_USERS,
	};
	regulator_sysfs_file**files;
	size_t count=ARRAY_SIZE(names);
	int r;
	if(!rdev||!rdev->name)return EINVAL;
	rdev->id=__atomic_fetch_add(&next_id,1,__ATOMIC_RELAXED);
	if(!(files=calloc(count,sizeof(*files))))return ENOMEM;
	for(size_t i=0;i<count;i++)
		if(!(files[i]=regulator_sysfs_create(rdev,kinds[i],names[i]))){
			r=ENOMEM;
			goto fail;
		}
	if((r=sysfs_register_attributes((const sysfs_attribute*const*)files,count))!=0)
		goto fail;
	rdev->sysfs_files=(struct sysfs_attribute**)files;
	rdev->sysfs_count=count;
	return 0;
fail:
	for(size_t i=0;i<count;i++)free(files[i]);
	free(files);
	return r;
}
