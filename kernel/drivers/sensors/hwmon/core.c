/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Generic hardware-monitor provider registry. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/sysfs.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/sensors/hwmon.h>

static spinlock hwmon_lock=spinlock_initiator;
static hwmon_device*hwmon_devices;
static unsigned next_id;

enum hwmon_sysfs_kind{HWMON_SYSFS_NAME,HWMON_SYSFS_VALUE,HWMON_SYSFS_LABEL};

typedef struct hwmon_sysfs_file{
	sysfs_attribute attribute;
	hwmon_device*hwmon;
	unsigned channel;
	enum hwmon_sysfs_kind kind;
	char path[];
}hwmon_sysfs_file;

static const char*const hwmon_sysfs_prefix[]={
	[HWMON_SENSOR_VOLTAGE]="in",
	[HWMON_SENSOR_TEMPERATURE]="temp",
	[HWMON_SENSOR_CURRENT]="curr",
	[HWMON_SENSOR_POWER]="power",
	[HWMON_SENSOR_HUMIDITY]="humidity",
	[HWMON_SENSOR_FAN]="fan",
};

static int hwmon_sysfs_render(const hwmon_sysfs_file*file,char**out,size_t*length){
	const char*label;
	char*buffer;
	int64_t value;
	int used,r;
	if(file->kind==HWMON_SYSFS_NAME){
		size_t size=strlen(file->hwmon->name)+2;
		if(!(buffer=malloc(size)))return ENOMEM;
		used=snprintf(buffer,size,"%s\n",file->hwmon->name);
	}else if(file->kind==HWMON_SYSFS_LABEL){
		label=file->hwmon->channel_info[file->channel].label?:"";
		size_t size=strlen(label)+2;
		if(!(buffer=malloc(size)))return ENOMEM;
		used=snprintf(buffer,size,"%s\n",label);
	}else{
		if((r=hwmon_read(file->hwmon,file->channel,&value))!=0)return r;
		if(!(buffer=malloc(32)))return ENOMEM;
		used=snprintf(buffer,32,"%lld\n",(long long)value);
	}
	if(used<0){free(buffer);return EIO;}
	*out=buffer,*length=(size_t)used;
	return 0;
}

static int hwmon_sysfs_size(void*context,size_t*size){
	char*buffer;
	int r=hwmon_sysfs_render(context,&buffer,size);
	if(!r)free(buffer);
	return r;
}

static int hwmon_sysfs_read(void*context,uint64_t offset,void*out,size_t size,size_t*done){
	char*buffer;
	size_t length;
	int r=hwmon_sysfs_render(context,&buffer,&length);
	if(r)return r;
	*done=offset<length?MIN(size,length-(size_t)offset):0;
	if(*done)memcpy(out,buffer+(size_t)offset,*done);
	free(buffer);
	return 0;
}

static hwmon_sysfs_file*hwmon_sysfs_create(
	hwmon_device*hwmon,unsigned channel,enum hwmon_sysfs_kind kind,
	const char*name
){
	char path[128];
	int used=snprintf(path,sizeof(path),"/class/hwmon/hwmon%u/%s",hwmon->id,name);
	hwmon_sysfs_file*file;
	if(used<0||(size_t)used>=sizeof(path))return NULL;
	if(!(file=zalloc(sizeof(*file)+(size_t)used+1)))return NULL;
	memcpy(file->path,path,(size_t)used+1);
	file->hwmon=hwmon,file->channel=channel,file->kind=kind;
	file->attribute=(sysfs_attribute){
		.path=file->path,.mode=0444,.context=file,
		.read=hwmon_sysfs_read,.get_size=hwmon_sysfs_size,
	};
	return file;
}

static void hwmon_sysfs_free(hwmon_device*hwmon){
	if(hwmon->sysfs_files)for(size_t i=0;i<hwmon->sysfs_count;i++)
		free(hwmon->sysfs_files[i]);
	free(hwmon->sysfs_files);
	hwmon->sysfs_files=NULL,hwmon->sysfs_count=0;
}

static int hwmon_sysfs_add(hwmon_device*hwmon){
	hwmon_sysfs_file**files;
	size_t count=1,index=0;
	char name[64];
	int r=0;
	for(size_t i=0;i<hwmon->channel_count;i++)
		count+=hwmon->channel_info[i].label?3:2;
	if(!(files=calloc(count,sizeof(*files))))return ENOMEM;
	if(!(files[index++]=hwmon_sysfs_create(hwmon,0,HWMON_SYSFS_NAME,"name")))goto nomem;
	for(size_t i=0;i<hwmon->channel_count;i++){
		const hwmon_channel_info*info=&hwmon->channel_info[i];
		const char*prefix;
		/* These sensor types have no generic Linux hwmon input ABI. */
		if(info->type==HWMON_SENSOR_RESISTANCE||info->type==HWMON_SENSOR_PRESSURE||
			info->type==HWMON_SENSOR_PWM)continue;
		if(info->type>=HWMON_SENSOR_MAX||!(prefix=hwmon_sysfs_prefix[info->type]))continue;
		if(snprintf(name,sizeof(name),"%s%u_input",prefix,info->number)>=(int)sizeof(name))continue;
		if(!(files[index++]=hwmon_sysfs_create(hwmon,(unsigned)i,HWMON_SYSFS_VALUE,name)))goto nomem;
		if(!info->label)continue;
		if(snprintf(name,sizeof(name),"%s%u_label",prefix,info->number)>=(int)sizeof(name))continue;
		if(!(files[index++]=hwmon_sysfs_create(hwmon,(unsigned)i,HWMON_SYSFS_LABEL,name)))goto nomem;
	}
	if((r=sysfs_register_attributes((const sysfs_attribute*const*)files,index))!=0)goto done;
	hwmon->sysfs_files=(struct sysfs_attribute**)files;
	hwmon->sysfs_count=index;
	return 0;
nomem:r=ENOMEM;
done:
	for(size_t i=0;i<index;i++)free(files[i]);
	free(files);
	return r;
}

int hwmon_device_register(hwmon_device*hwmon){
	hwmon_device*iter;
	int r;
	bool invalid=!hwmon||!hwmon->name||!*hwmon->name||!hwmon->dev;
	if(!invalid)invalid=!hwmon->ops||!hwmon->ops->read||!hwmon->channel_info||!hwmon->channel_count;
	if(unlikely(invalid))return EINVAL;
	mutex_init(&hwmon->lock,hwmon->name);
	hwmon->id=__atomic_fetch_add(&next_id,1,__ATOMIC_RELAXED);
	hwmon->sysfs_files=NULL,hwmon->sysfs_count=0;
	if((r=hwmon_sysfs_add(hwmon))!=0)return r;
	spinlock_lock(&hwmon_lock);
	for(iter=hwmon_devices;iter;iter=iter->next)
		if(iter==hwmon||iter->dev==hwmon->dev||!strcmp(iter->name,hwmon->name))break;
	if(iter||hwmon->registered){
		spinlock_unlock(&hwmon_lock);
		(void)sysfs_unregister_attributes(
			(const sysfs_attribute*const*)hwmon->sysfs_files,hwmon->sysfs_count
		);
		hwmon_sysfs_free(hwmon);
		return EEXIST;
	}
	hwmon->next=hwmon_devices;
	hwmon_devices=hwmon;
	hwmon->registered=true;
	hwmon->unregistering=false;
	spinlock_unlock(&hwmon_lock);
	return 0;
}

int hwmon_device_unregister(hwmon_device*hwmon){
	hwmon_device**at;
	int r;
	if(unlikely(!hwmon))return EINVAL;
	spinlock_lock(&hwmon_lock);
	for(at=&hwmon_devices;*at&&*at!=hwmon;at=&(*at)->next);
	if(!*at||!hwmon->registered){
		spinlock_unlock(&hwmon_lock);
		return ENOENT;
	}
	if(hwmon->users){
		spinlock_unlock(&hwmon_lock);
		return EBUSY;
	}
	hwmon->unregistering=true;
	hwmon->registered=false;
	spinlock_unlock(&hwmon_lock);
	if(hwmon->sysfs_files&&(r=sysfs_unregister_attributes(
		(const sysfs_attribute*const*)hwmon->sysfs_files,hwmon->sysfs_count
	))!=0){
		spinlock_lock(&hwmon_lock);
		hwmon->unregistering=false;
		hwmon->registered=true;
		spinlock_unlock(&hwmon_lock);
		return r;
	}
	spinlock_lock(&hwmon_lock);
	for(at=&hwmon_devices;*at&&*at!=hwmon;at=&(*at)->next);
	if(*at)*at=hwmon->next;
	hwmon->next=NULL;
	hwmon->unregistering=false;
	spinlock_unlock(&hwmon_lock);
	hwmon_sysfs_free(hwmon);
	return 0;
}

hwmon_device*hwmon_device_get(const char*name){
	hwmon_device*hwmon;
	if(unlikely(!name))EPRET(EINVAL);
	spinlock_lock(&hwmon_lock);
	for(hwmon=hwmon_devices;hwmon&&strcmp(hwmon->name,name);hwmon=hwmon->next);
	if(hwmon&&hwmon->registered&&!hwmon->unregistering){
		if(hwmon->users==UINT_MAX){
			hwmon=NULL;
			errno=EOVERFLOW;
		}
		else hwmon->users++;
	}else{
		hwmon=NULL;
		errno=ENOENT;
	}
	spinlock_unlock(&hwmon_lock);
	return hwmon;
}

int hwmon_device_put(hwmon_device*hwmon){
	if(unlikely(!hwmon))return EINVAL;
	spinlock_lock(&hwmon_lock);
	if(!hwmon->registered||!hwmon->users){
		spinlock_unlock(&hwmon_lock);
		return ENOENT;
	}
	hwmon->users--;
	spinlock_unlock(&hwmon_lock);
	return 0;
}

int hwmon_read(hwmon_device*hwmon,unsigned channel,int64_t*value){
	int r;
	if(unlikely(!hwmon||!value||channel>=hwmon->channel_count))return EINVAL;
	if((r=mutex_lock(&hwmon->lock))!=0)return r;
	if(!hwmon->registered||hwmon->unregistering)r=ENODEV;
	else r=hwmon->ops->read(hwmon,channel,value);
	mutex_unlock(&hwmon->lock);
	return r;
}

int hwmon_channel_get_info(hwmon_device*hwmon,unsigned channel,hwmon_channel_info*info){
	if(unlikely(!hwmon||!info||channel>=hwmon->channel_count||!hwmon->registered))return EINVAL;
	*info=hwmon->channel_info[channel];
	return 0;
}
