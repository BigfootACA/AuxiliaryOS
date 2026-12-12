/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Thermal zone and cooling-device attributes under /sys/class/thermal. */

#define TAG "thermal"
#include"thermal-core.h"
#include<ctype.h>
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<kernel/fs/sysfs.h>
#include<kernel/task/wait-event.h>

enum thermal_sysfs_kind{
	THERMAL_SYSFS_ZONE_TYPE,THERMAL_SYSFS_ZONE_TEMP,
	THERMAL_SYSFS_COOLING_TYPE,THERMAL_SYSFS_COOLING_CUR,THERMAL_SYSFS_COOLING_MAX,
};

typedef struct thermal_sysfs_file{
	sysfs_attribute attribute;
	thermal_zone*zone;
	thermal_cooling_device*cooling;
	enum thermal_sysfs_kind kind;
	char path[];
}thermal_sysfs_file;

static unsigned next_zone_id,next_cooling_id;

static void thermal_sysfs_get(const thermal_sysfs_file*file){
	if(file->zone)__atomic_add_fetch(&file->zone->sysfs_callbacks,1,__ATOMIC_RELAXED);
	else __atomic_add_fetch(&file->cooling->sysfs_callbacks,1,__ATOMIC_RELAXED);
}

static void thermal_sysfs_put(const thermal_sysfs_file*file){
	if(file->zone){
		if(!__atomic_sub_fetch(&file->zone->sysfs_callbacks,1,__ATOMIC_ACQ_REL))
			wait_queue_wake_all(&file->zone->sysfs_wait);
	}else if(!__atomic_sub_fetch(&file->cooling->sysfs_callbacks,1,__ATOMIC_ACQ_REL))
		wait_queue_wake_all(&file->cooling->sysfs_wait);
}

static int thermal_sysfs_render_held(
	const thermal_sysfs_file*file,char**out,size_t*length
){
	const char*text=NULL;
	unsigned state=0;
	char*buffer;
	int temperature,r,used;
	switch(file->kind){
		case THERMAL_SYSFS_ZONE_TYPE:text=file->zone->name;break;
		case THERMAL_SYSFS_ZONE_TEMP:
			if((r=thermal_lock(&thermal_registry_lock))!=0)return r;
			if(file->zone->native_sensor)
				r=sensor_channel_read_scaled(file->zone->native_sensor,-3,&temperature);
			else r=ENODEV;
			mutex_unlock(&thermal_registry_lock);
			if(r)return r;
			if(!(buffer=malloc(32)))return ENOMEM;
			used=snprintf(buffer,32,"%d\n",temperature);
			goto done;
		case THERMAL_SYSFS_COOLING_TYPE:text=file->cooling->name;break;
		case THERMAL_SYSFS_COOLING_CUR:
			if((r=thermal_cooling_get_cur_state(file->cooling,&state))!=0)return r;
			goto number;
		case THERMAL_SYSFS_COOLING_MAX:
			if((r=thermal_cooling_get_max_state(file->cooling,&state))!=0)return r;
number:
			if(!(buffer=malloc(32)))return ENOMEM;
			used=snprintf(buffer,32,"%u\n",state);
			goto done;
		default:return EINVAL;
	}
	if(!(buffer=malloc(strlen(text)+2)))return ENOMEM;
	used=snprintf(buffer,strlen(text)+2,"%s\n",text);
done:
	if(used<0){free(buffer);return EIO;}
	*out=buffer,*length=(size_t)used;
	return 0;
}

static int thermal_sysfs_render(
	const thermal_sysfs_file*file,char**out,size_t*length
){
	int r;
	thermal_sysfs_get(file);
	r=thermal_sysfs_render_held(file,out,length);
	thermal_sysfs_put(file);
	return r;
}

static int thermal_sysfs_size(void*context,size_t*size){
	char*buffer;
	int r=thermal_sysfs_render(context,&buffer,size);
	if(!r)free(buffer);
	return r;
}

static int thermal_sysfs_read(
	void*context,uint64_t offset,void*out,size_t size,size_t*done
){
	char*buffer;
	size_t length;
	int r=thermal_sysfs_render(context,&buffer,&length);
	if(r)return r;
	*done=offset<length?MIN(size,length-(size_t)offset):0;
	if(*done)memcpy(out,buffer+(size_t)offset,*done);
	free(buffer);
	return 0;
}

static int thermal_sysfs_write(void*context,const void*buffer,size_t size){
	const thermal_sysfs_file*file=context;
	char*text,*end;
	uint64_t value;
	unsigned maximum;
	int r;
	if(!file||file->kind!=THERMAL_SYSFS_COOLING_CUR)return EACCES;
	if(!buffer||!size||!(text=malloc(size+1)))return ENOMEM;
	memcpy(text,buffer,size),text[size]=0;
	if(isspace((unsigned char)text[0])||text[0]=='-')r=EINVAL;
	else{
		errno=0;
		value=strtoull(text,&end,10);
		if(errno==ERANGE)r=ERANGE;
		else if(end==text||
			(text[size-1]=='\n'?end!=text+size-1:end!=text+size))
			r=EINVAL;
		else r=0;
	}
	free(text);
	if(r)return r;
	if(value>UINT_MAX)return EINVAL;
	if((r=thermal_cooling_get_max_state(file->cooling,&maximum)))return r;
	if(value>maximum)return EINVAL;
	return thermal_cooling_set_cur_state(file->cooling,(unsigned)value);
}

static thermal_sysfs_file*thermal_sysfs_create(
	thermal_zone*zone,thermal_cooling_device*cooling,
	enum thermal_sysfs_kind kind,const char*name
){
	char path[128];
	int used=zone?
		snprintf(path,sizeof(path),"/class/thermal/thermal_zone%u/%s",zone->id,name):
		snprintf(path,sizeof(path),"/class/thermal/cooling_device%u/%s",cooling->id,name);
	thermal_sysfs_file*file;
	if(used<0||(size_t)used>=sizeof(path))return NULL;
	if(!(file=zalloc(sizeof(*file)+(size_t)used+1)))return NULL;
	memcpy(file->path,path,(size_t)used+1);
	file->zone=zone,file->cooling=cooling,file->kind=kind;
	file->attribute=(sysfs_attribute){
		.path=file->path,
		.mode=kind==THERMAL_SYSFS_COOLING_CUR?0644:0444,.context=file,
		.read=thermal_sysfs_read,.get_size=thermal_sysfs_size,
		.write=kind==THERMAL_SYSFS_COOLING_CUR?thermal_sysfs_write:NULL,
	};
	return file;
}

static void thermal_sysfs_free(
	sysfs_attribute**attributes,size_t count
){
	if(attributes)for(size_t i=0;i<count;i++)free(attributes[i]);
	free(attributes);
}

static int thermal_sysfs_add(
	sysfs_attribute***attributes,size_t*attribute_count,
	thermal_zone*zone,thermal_cooling_device*cooling,
	const char*const*names,const enum thermal_sysfs_kind*kinds,size_t count
){
	thermal_sysfs_file**files;
	sysfs_attribute**array;
	int r;
	if(!(files=calloc(count,sizeof(*files))))return ENOMEM;
	if(!(array=calloc(count,sizeof(*array)))){free(files);return ENOMEM;}
	for(size_t i=0;i<count;i++){
		if(!(files[i]=thermal_sysfs_create(zone,cooling,kinds[i],names[i]))){
			r=ENOMEM;
			goto fail;
		}
		array[i]=&files[i]->attribute;
	}
	if((r=sysfs_register_attributes((const sysfs_attribute*const*)array,count))!=0)
		goto fail;
	free(files);
	*attributes=array,*attribute_count=count;
	return 0;
fail:
	for(size_t i=0;i<count;i++)free(files[i]);
	free(files),free(array);
	return r;
}

int thermal_zone_sysfs_add(thermal_zone*zone){
	static const char*const names[]={"type","temp"};
	static const enum thermal_sysfs_kind kinds[]={
		THERMAL_SYSFS_ZONE_TYPE,THERMAL_SYSFS_ZONE_TEMP,
	};
	int r;
	if(!zone)return EINVAL;
	zone->id=__atomic_fetch_add(&next_zone_id,1,__ATOMIC_RELAXED);
	zone->sysfs_wait=wait_queue_initiator("thermal-zone-sysfs");
	__atomic_store_n(&zone->sysfs_callbacks,0,__ATOMIC_RELAXED);
	if((r=thermal_zone_bus_add(zone))!=0)return r;
	r=thermal_sysfs_add(
		&zone->sysfs_files,&zone->sysfs_count,zone,NULL,
		names,kinds,ARRAY_SIZE(names)
	);
	if(r)thermal_zone_bus_remove(zone);
	return r;
}

int thermal_cooling_sysfs_add(thermal_cooling_device*cooling){
	static const char*const names[]={"type","cur_state","max_state"};
	static const enum thermal_sysfs_kind kinds[]={
		THERMAL_SYSFS_COOLING_TYPE,THERMAL_SYSFS_COOLING_CUR,
		THERMAL_SYSFS_COOLING_MAX,
	};
	int r;
	if(!cooling)return EINVAL;
	cooling->id=__atomic_fetch_add(&next_cooling_id,1,__ATOMIC_RELAXED);
	cooling->sysfs_wait=wait_queue_initiator("thermal-cooling-sysfs");
	__atomic_store_n(&cooling->sysfs_callbacks,0,__ATOMIC_RELAXED);
	if((r=thermal_cooling_bus_add(cooling))!=0)return r;
	r=thermal_sysfs_add(
		&cooling->sysfs_files,&cooling->sysfs_count,NULL,cooling,
		names,kinds,ARRAY_SIZE(names)
	);
	if(r)thermal_cooling_bus_remove(cooling);
	return r;
}

int thermal_zone_sysfs_remove(thermal_zone*zone){
	int r;
	if(!zone)return EINVAL;
	if(!zone->sysfs_files){thermal_zone_bus_remove(zone);return 0;}
	if((r=sysfs_unregister_attributes(
		(const sysfs_attribute*const*)zone->sysfs_files,zone->sysfs_count
	))!=0)return r;
	(void)wait_event(
		&zone->sysfs_wait,
		!__atomic_load_n(&zone->sysfs_callbacks,__ATOMIC_ACQUIRE)
	);
	thermal_sysfs_free(zone->sysfs_files,zone->sysfs_count);
	zone->sysfs_files=NULL,zone->sysfs_count=0;
	thermal_zone_bus_remove(zone);
	return 0;
}

int thermal_cooling_sysfs_remove(thermal_cooling_device*cooling){
	int r;
	if(!cooling)return EINVAL;
	if(!cooling->sysfs_files){thermal_cooling_bus_remove(cooling);return 0;}
	if((r=sysfs_unregister_attributes(
		(const sysfs_attribute*const*)cooling->sysfs_files,cooling->sysfs_count
	))!=0)return r;
	(void)wait_event(
		&cooling->sysfs_wait,
		!__atomic_load_n(&cooling->sysfs_callbacks,__ATOMIC_ACQUIRE)
	);
	thermal_sysfs_free(cooling->sysfs_files,cooling->sysfs_count);
	cooling->sysfs_files=NULL,cooling->sysfs_count=0;
	thermal_cooling_bus_remove(cooling);
	return 0;
}
