/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Regulator status attributes under /sys/class/regulator. */

#include"regulator-private.h"
#include<stdio.h>
#include<kernel/fs/sysfs.h>

enum regulator_sysfs_kind{
	REGULATOR_SYSFS_NAME,REGULATOR_SYSFS_STATE,
	REGULATOR_SYSFS_MICROVOLTS,REGULATOR_SYSFS_MIN,
	REGULATOR_SYSFS_MAX,REGULATOR_SYSFS_USERS,
	REGULATOR_SYSFS_TYPE,REGULATOR_SYSFS_MICROAMPS,
	REGULATOR_SYSFS_OPMODE,REGULATOR_SYSFS_BYPASS,
	REGULATOR_SYSFS_REQUESTED,
	REGULATOR_SYSFS_MIN_UA,REGULATOR_SYSFS_MAX_UA,
	REGULATOR_SYSFS_SUSPEND_STANDBY_STATE,
	REGULATOR_SYSFS_SUSPEND_MEM_STATE,
	REGULATOR_SYSFS_SUSPEND_DISK_STATE,
};

typedef struct regulator_sysfs_file{
	sysfs_attribute attribute;
	regulator_dev*rdev;
	enum regulator_sysfs_kind kind;
	char path[];
}regulator_sysfs_file;

static unsigned next_id;

static int regulator_sysfs_render(
	const regulator_sysfs_file*file,char**out,size_t*length
){
	const char*state;
	const char*mode;
	char*buffer;
	uint32_t unsigned_value;
	int value,r,used;
	if(file->kind==REGULATOR_SYSFS_SUSPEND_STANDBY_STATE||
	   file->kind==REGULATOR_SYSFS_SUSPEND_MEM_STATE||
	   file->kind==REGULATOR_SYSFS_SUSPEND_DISK_STATE){
		bool enabled;
		switch(file->kind){
			case REGULATOR_SYSFS_SUSPEND_STANDBY_STATE:
				enabled=file->rdev->constraints.suspend_standby_enabled;break;
			case REGULATOR_SYSFS_SUSPEND_MEM_STATE:
				enabled=file->rdev->constraints.suspend_mem_enabled;break;
			default:
				enabled=file->rdev->constraints.suspend_disk_enabled;break;
		}
		state=enabled?"enabled":"disabled";
		if(!(buffer=malloc(strlen(state)+2)))return ENOMEM;
		used=snprintf(buffer,strlen(state)+2,"%s\n",state);
		goto done;
	}
	if(file->kind==REGULATOR_SYSFS_NAME||file->kind==REGULATOR_SYSFS_STATE){
		if(file->kind==REGULATOR_SYSFS_NAME)state=file->rdev->name;
		else{
			if(!file->rdev->desc->ops||!file->rdev->desc->ops->is_enabled)
				state="unknown";
			else{
				r=regulator_rdev_enabled(file->rdev);
				if(r<0)return r;
				state=r?"enabled":"disabled";
			}
		}
		if(!(buffer=malloc(strlen(state)+2)))return ENOMEM;
		used=snprintf(buffer,strlen(state)+2,"%s\n",state);
		goto done;
	}
	if(file->kind==REGULATOR_SYSFS_TYPE){
		state=file->rdev->desc->type==REGULATOR_CURRENT?"current":"voltage";
		if(!(buffer=malloc(strlen(state)+2)))return ENOMEM;
		used=snprintf(buffer,strlen(state)+2,"%s\n",state);
		goto done;
	}
	if(file->kind==REGULATOR_SYSFS_OPMODE){
		r=regulator_rdev_mode(file->rdev);
		if(r<0)return r;
		switch((unsigned)r){
			case REGULATOR_MODE_FAST:mode="fast";break;
			case REGULATOR_MODE_NORMAL:mode="normal";break;
			case REGULATOR_MODE_IDLE:mode="idle";break;
			case REGULATOR_MODE_STANDBY:mode="standby";break;
			default:mode="unknown";break;
		}
		if(!(buffer=malloc(strlen(mode)+2)))return ENOMEM;
		used=snprintf(buffer,strlen(mode)+2,"%s\n",mode);
		goto done;
	}
	if(file->kind==REGULATOR_SYSFS_BYPASS){
		bool bypass=false;
		mutex_lock_uninterruptible(&file->rdev->lock);
		r=file->rdev->desc->ops->get_bypass(file->rdev,&bypass);
		mutex_unlock(&file->rdev->lock);
		state=r?"unknown":bypass?"enabled":"disabled";
		if(!(buffer=malloc(strlen(state)+2)))return ENOMEM;
		used=snprintf(buffer,strlen(state)+2,"%s\n",state);
		goto done;
	}
	if(file->kind==REGULATOR_SYSFS_MIN||file->kind==REGULATOR_SYSFS_MAX||
	   file->kind==REGULATOR_SYSFS_MIN_UA||file->kind==REGULATOR_SYSFS_MAX_UA){
		switch(file->kind){
			case REGULATOR_SYSFS_MIN:unsigned_value=file->rdev->constraints.min_uV;break;
			case REGULATOR_SYSFS_MAX:unsigned_value=file->rdev->constraints.max_uV;break;
			case REGULATOR_SYSFS_MIN_UA:unsigned_value=file->rdev->constraints.min_uA;break;
			default:unsigned_value=file->rdev->constraints.max_uA;break;
		}
		if(!(buffer=malloc(32)))return ENOMEM;
		used=snprintf(buffer,32,"%u\n",unsigned_value);
		goto done;
	}
	if(file->kind==REGULATOR_SYSFS_MICROAMPS){
		mutex_lock_uninterruptible(&file->rdev->lock);
		value=file->rdev->desc->ops->get_current_limit(file->rdev);
		mutex_unlock(&file->rdev->lock);
		if(value<0)return value;
		if(!(buffer=malloc(32)))return ENOMEM;
		used=snprintf(buffer,32,"%d\n",value);
		goto done;
	}
	if(file->kind==REGULATOR_SYSFS_REQUESTED){
		regulator*consumer;
		int total=0;
		mutex_lock_uninterruptible(&file->rdev->lock);
		for(consumer=file->rdev->consumers;consumer;consumer=consumer->next)
			if(consumer->enable_count){
				if(consumer->load_uA>INT_MAX-total){
					total=INT_MAX;
					break;
				}
				total+=consumer->load_uA;
			}
		mutex_unlock(&file->rdev->lock);
		value=total;
		if(!(buffer=malloc(32)))return ENOMEM;
		used=snprintf(buffer,32,"%d\n",value);
		goto done;
	}
	if(file->kind==REGULATOR_SYSFS_MICROVOLTS)
		value=regulator_rdev_voltage(file->rdev);
	else{
		mutex_lock_uninterruptible(&file->rdev->lock);
		value=(int)file->rdev->use_count;
		mutex_unlock(&file->rdev->lock);
	}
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
		path,sizeof(path),"/class/regulator/regulator.%u/%s",rdev->id,name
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
	static const char*const all_names[]={
		"name","state","microvolts","min_microvolts","max_microvolts","num_users",
		"type","microamps","opmode","bypass","requested_microamps",
		"min_microamps","max_microamps","suspend_standby_state",
		"suspend_mem_state","suspend_disk_state",
	};
	static const enum regulator_sysfs_kind all_kinds[]={
		REGULATOR_SYSFS_NAME,REGULATOR_SYSFS_STATE,
		REGULATOR_SYSFS_MICROVOLTS,REGULATOR_SYSFS_MIN,
		REGULATOR_SYSFS_MAX,REGULATOR_SYSFS_USERS,
		REGULATOR_SYSFS_TYPE,REGULATOR_SYSFS_MICROAMPS,
		REGULATOR_SYSFS_OPMODE,REGULATOR_SYSFS_BYPASS,
		REGULATOR_SYSFS_REQUESTED,
		REGULATOR_SYSFS_MIN_UA,REGULATOR_SYSFS_MAX_UA,
		REGULATOR_SYSFS_SUSPEND_STANDBY_STATE,
		REGULATOR_SYSFS_SUSPEND_MEM_STATE,
		REGULATOR_SYSFS_SUSPEND_DISK_STATE,
	};
	const char*names[ARRAY_SIZE(all_names)];
	enum regulator_sysfs_kind kinds[ARRAY_SIZE(all_kinds)];
	regulator_sysfs_file**files;
	size_t count=0;
	int r;
	if(!rdev||!rdev->name)return EINVAL;
	for(size_t i=0;i<ARRAY_SIZE(all_names);i++){
		const regulator_ops*ops=rdev->desc->ops;
		if(all_kinds[i]==REGULATOR_SYSFS_STATE&&(!ops||!ops->is_enabled))continue;
		if(all_kinds[i]==REGULATOR_SYSFS_MICROVOLTS&&
			!((rdev->desc->fixed_uV&&rdev->desc->n_voltages==1)||
			 (ops&&(ops->get_voltage_sel||
			  (ops->list_voltage&&rdev->desc->n_voltages)))) )continue;
		if((all_kinds[i]==REGULATOR_SYSFS_MIN||
			all_kinds[i]==REGULATOR_SYSFS_MAX)&&
			(!ops||!ops->set_voltage_sel))continue;
		if(all_kinds[i]==REGULATOR_SYSFS_MICROAMPS&&
			(!ops||!ops->get_current_limit))continue;
		if(all_kinds[i]==REGULATOR_SYSFS_OPMODE&&
			(!ops||!ops->get_mode))continue;
		if(all_kinds[i]==REGULATOR_SYSFS_BYPASS&&
			(!ops||!ops->get_bypass))continue;
		if((all_kinds[i]==REGULATOR_SYSFS_MIN_UA||
			all_kinds[i]==REGULATOR_SYSFS_MAX_UA)&&
			(!ops||!ops->set_current_limit))continue;
		names[count]=all_names[i],kinds[count++]=all_kinds[i];
	}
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
