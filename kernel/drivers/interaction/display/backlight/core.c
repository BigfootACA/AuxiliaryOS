/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Generic backlight provider registry and device-tree consumer API. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<ctype.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/sysfs.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/wait-event.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/backlight.h>
#include<aux/permissions.h>

static spinlock backlight_devices_lock=spinlock_initiator;
static backlight_device*backlight_devices;

enum backlight_sysfs_kind{
	BACKLIGHT_SYSFS_MAX,BACKLIGHT_SYSFS_BRIGHTNESS,
	BACKLIGHT_SYSFS_ACTUAL,BACKLIGHT_SYSFS_TYPE,
	BACKLIGHT_SYSFS_POWER,BACKLIGHT_SYSFS_SCALE,
};

typedef struct backlight_sysfs_file{
	sysfs_attribute attribute;
	backlight_device*backlight;
	enum backlight_sysfs_kind kind;
	char path[];
}backlight_sysfs_file;

static int backlight_sysfs_hold(backlight_device*backlight){
	int r=0;
	spinlock_lock(&backlight_devices_lock);
	if(!backlight->registered||backlight->unregistering)r=ENODEV;
	else if(__atomic_load_n(&backlight->sysfs_callbacks,__ATOMIC_RELAXED)==UINT_MAX)
		r=EOVERFLOW;
	else __atomic_add_fetch(&backlight->sysfs_callbacks,1,__ATOMIC_RELAXED);
	spinlock_unlock(&backlight_devices_lock);
	return r;
}

static void backlight_sysfs_put(backlight_device*backlight){
	if(__atomic_sub_fetch(&backlight->sysfs_callbacks,1,__ATOMIC_ACQ_REL))
		return;
	wait_queue_wake_all(&backlight->sysfs_wait);
}

static unsigned backlight_status_brightness(const backlight_device*backlight){
	return !backlight->enabled||backlight->bl_power?
		0:backlight->brightness;
}

static int backlight_update_status_locked(backlight_device*backlight){
	if(!backlight->registered||backlight->unregistering)return ENODEV;
	if(backlight->ops->update_status)
		return backlight->ops->update_status(backlight);
	return backlight->ops->set_brightness(backlight,
		backlight_status_brightness(backlight));
}

static int backlight_parse_value(const void*buffer,size_t size,uint64_t*value){
	char*text,*end;
	if(!buffer||!size||!(text=malloc(size+1)))return ENOMEM;
	memcpy(text,buffer,size),text[size]=0;
	if(isspace((unsigned char)text[0])||text[0]=='-'){
		free(text);
		return EINVAL;
	}
	errno=0;
	*value=strtoull(text,&end,0);
	if(errno==ERANGE||end==text||
		(text[size-1]=='\n'?end!=text+size-1:end!=text+size)){
		int error=errno==ERANGE?ERANGE:EINVAL;
		errno=0;
		free(text);
		return error;
	}
	free(text);
	return 0;
}

static int backlight_sysfs_render_held(
	const backlight_sysfs_file*file,char**out,size_t*length
){
	unsigned value=0;
	char*buffer;
	int r,used;
	if(file->kind==BACKLIGHT_SYSFS_POWER){
		if(!(buffer=malloc(32)))return ENOMEM;
		used=snprintf(buffer,32,"%d\n",file->backlight->bl_power);
		goto done;
	}
	if(file->kind==BACKLIGHT_SYSFS_SCALE){
		const char*scale;
		switch(file->backlight->scale){
			case BACKLIGHT_SCALE_LINEAR:scale="linear";break;
			case BACKLIGHT_SCALE_NON_LINEAR:scale="non-linear";break;
			default:scale="unknown";break;
		}
		if(!(buffer=malloc(strlen(scale)+2)))return ENOMEM;
		used=snprintf(buffer,strlen(scale)+2,"%s\n",scale);
		goto done;
	}
	if(file->kind==BACKLIGHT_SYSFS_TYPE){
		const char*type;
		switch(file->backlight->type){
			case BACKLIGHT_RAW:type="raw";break;
			case BACKLIGHT_PLATFORM:type="platform";break;
			case BACKLIGHT_FIRMWARE:type="firmware";break;
			default:return EINVAL;
		}
		if(!(buffer=malloc(strlen(type)+2)))return ENOMEM;
		used=snprintf(buffer,strlen(type)+2,"%s\n",type);
		goto done;
	}
	if(file->kind==BACKLIGHT_SYSFS_MAX)value=file->backlight->max_brightness;
	else if((r=backlight_get_brightness(file->backlight,&value))!=0)return r;
	if(!(buffer=malloc(32)))return ENOMEM;
	used=snprintf(buffer,32,"%u\n",value);
done:
	if(used<0){free(buffer);return EIO;}
	*out=buffer,*length=(size_t)used;
	return 0;
}

static int backlight_sysfs_render(
	const backlight_sysfs_file*file,char**out,size_t*length
){
	int r=backlight_sysfs_hold(file->backlight);
	if(!r){
		r=backlight_sysfs_render_held(file,out,length);
		backlight_sysfs_put(file->backlight);
	}
	return r;
}

static int backlight_sysfs_size(void*context,size_t*size){
	char*buffer;
	int r=backlight_sysfs_render(context,&buffer,size);
	if(!r)free(buffer);
	return r;
}

static int backlight_sysfs_read(
	void*context,uint64_t offset,void*out,size_t size,size_t*done
){
	char*buffer;
	size_t length;
	int r=backlight_sysfs_render(context,&buffer,&length);
	if(r)return r;
	*done=offset<length?MIN(size,length-(size_t)offset):0;
	if(*done)memcpy(out,buffer+(size_t)offset,*done);
	free(buffer);
	return 0;
}

static int backlight_sysfs_write_held(void*context,const void*buffer,size_t size){
	const backlight_sysfs_file*file=context;
	uint64_t value;
	int r;
	if(file->kind==BACKLIGHT_SYSFS_POWER){
		uint64_t power;
		int previous;
		if((r=backlight_parse_value(buffer,size,&power)))return r;
		if((r=mutex_lock(&file->backlight->lock))!=0)return r;
		if(!file->backlight->registered||file->backlight->unregistering)r=ENODEV;
		else if((uint64_t)(int64_t)file->backlight->bl_power==power)r=0;
		else{
			previous=file->backlight->bl_power;
			file->backlight->bl_power=(int)power;
			if((r=backlight_update_status_locked(file->backlight))!=0)
				file->backlight->bl_power=previous;
		}
		mutex_unlock(&file->backlight->lock);
		if(!r)backlight_ipcbus_changed(file->backlight,false);
		return r;
	}
	if(file->kind!=BACKLIGHT_SYSFS_BRIGHTNESS)return EACCES;
	if((r=backlight_parse_value(buffer,size,&value)))return r;
	if(value>UINT_MAX)return EINVAL;
	return backlight_set_brightness(file->backlight,(unsigned)value);
}

static int backlight_sysfs_write(void*context,const void*buffer,size_t size){
	const backlight_sysfs_file*file=context;
	backlight_device*backlight=file->backlight;
	int r=backlight_sysfs_hold(backlight);
	if(!r){
		r=backlight_sysfs_write_held(context,buffer,size);
		backlight_sysfs_put(backlight);
	}
	return r;
}

static backlight_sysfs_file*backlight_sysfs_create(
	backlight_device*backlight,enum backlight_sysfs_kind kind,
	const char*name,bool writeable
){
	char path[128];
	int used=snprintf(
		path,sizeof(path),"/class/backlight/%s/%s",backlight->name,name
	);
	backlight_sysfs_file*file;
	if(used<0||(size_t)used>=sizeof(path))return NULL;
	if(!(file=zalloc(sizeof(*file)+(size_t)used+1)))return NULL;
	memcpy(file->path,path,(size_t)used+1);
	file->backlight=backlight,file->kind=kind;
	file->attribute=(sysfs_attribute){
		.path=file->path,.mode=writeable?0664:0444,
		.gid=writeable?AUX_BACKLIGHT_GID:0,.context=file,
		.read=backlight_sysfs_read,.get_size=backlight_sysfs_size,
		.write=writeable?backlight_sysfs_write:NULL,
	};
	return file;
}

static void backlight_sysfs_free(backlight_device*backlight){
	if(backlight->sysfs_files)for(size_t i=0;i<backlight->sysfs_count;i++)
		free(backlight->sysfs_files[i]);
	free(backlight->sysfs_files);
	backlight->sysfs_files=NULL,backlight->sysfs_count=0;
}

static int backlight_sysfs_add(backlight_device*backlight){
	static const char*const names[]={
		"max_brightness","brightness","actual_brightness","type",
		"bl_power","scale",
	};
	static const enum backlight_sysfs_kind kinds[]={
		BACKLIGHT_SYSFS_MAX,BACKLIGHT_SYSFS_BRIGHTNESS,
		BACKLIGHT_SYSFS_ACTUAL,BACKLIGHT_SYSFS_TYPE,
		BACKLIGHT_SYSFS_POWER,BACKLIGHT_SYSFS_SCALE,
	};
	backlight_sysfs_file**files;
	size_t count=ARRAY_SIZE(names);
	int r;
	if(!(files=calloc(count,sizeof(*files))))return ENOMEM;
	for(size_t i=0;i<count;i++)
		if(!(files[i]=backlight_sysfs_create(
			backlight,kinds[i],names[i],kinds[i]==BACKLIGHT_SYSFS_BRIGHTNESS||
				kinds[i]==BACKLIGHT_SYSFS_POWER
		))){
			r=ENOMEM;
			goto fail;
		}
	if((r=sysfs_register_attributes((const sysfs_attribute*const*)files,count))!=0)
		goto fail;
	backlight->sysfs_files=(struct sysfs_attribute**)files;
	backlight->sysfs_count=count;
	return 0;
fail:
	for(size_t i=0;i<count;i++)free(files[i]);
	free(files);
	return r;
}

static int backlight_sysfs_remove(backlight_device*backlight){
	int r;
	if(!backlight->sysfs_files)return 0;
	if((r=sysfs_unregister_attributes(
		(const sysfs_attribute*const*)backlight->sysfs_files,
		backlight->sysfs_count
	))!=0)return r;
	backlight_sysfs_free(backlight);
	return 0;
}

static bool backlight_node_equal(const of_node*a,const of_node*b){
	return a&&b&&a->fdt==b->fdt&&a->node==b->node;
}

static int backlight_register(backlight_device*backlight,bool panel){
	backlight_device*iter;
	int r;
	bool invalid=!backlight||!backlight->name||!*backlight->name||!backlight->dev||!backlight->ops;
	if(!invalid)invalid=!backlight->ops->set_brightness||!backlight->max_brightness||backlight->brightness>backlight->max_brightness;
	if(!invalid)invalid=strchr(backlight->name,'/');
	if(unlikely(invalid))return EINVAL;
	spinlock_lock(&backlight_devices_lock);
	if(backlight->registered){
		spinlock_unlock(&backlight_devices_lock);
		return EEXIST;
	}
	spinlock_unlock(&backlight_devices_lock);
	mutex_init(&backlight->lock,backlight->name);
	backlight->sysfs_wait=wait_queue_initiator("backlight-sysfs");
	__atomic_store_n(&backlight->sysfs_callbacks,0,__ATOMIC_RELAXED);
	backlight->sysfs_files=NULL,backlight->sysfs_count=0;
	if((r=backlight_sysfs_add(backlight))!=0)return r;
	spinlock_lock(&backlight_devices_lock);
	for(iter=backlight_devices;iter;iter=iter->next)
		if(iter==backlight||iter->dev==backlight->dev||!strcmp(iter->name,backlight->name))break;
	if(iter||backlight->registered){
		spinlock_unlock(&backlight_devices_lock);
		(void)backlight_sysfs_remove(backlight);
		return EEXIST;
	}
	backlight->next=backlight_devices;
	backlight_devices=backlight;
	backlight->registered=true;
	__atomic_store_n(&backlight->panel_links,panel?1:0,__ATOMIC_RELEASE);
	backlight->enabled=false;
	backlight->unregistering=false;
	spinlock_unlock(&backlight_devices_lock);
	backlight_ipcbus_register(backlight);
	return 0;
}

int backlight_device_register(backlight_device*backlight){
	return backlight_register(backlight,false);
}

int backlight_panel_device_register(backlight_device*backlight){
	return backlight_register(backlight,true);
}

/* Each direct link holds a class user until after its detachment. */
void backlight_panel_link(backlight_device*backlight,bool attach){
	uint64_t links;
	if(attach)links=__atomic_add_fetch(&backlight->panel_links,1,__ATOMIC_ACQ_REL);
	else links=__atomic_sub_fetch(&backlight->panel_links,1,__ATOMIC_ACQ_REL);
	if(links==(attach?1U:0U))backlight_ipcbus_changed(backlight,true);
}

int backlight_device_unregister(backlight_device*backlight){
	backlight_device**at;
	int r;
	if(unlikely(!backlight))return EINVAL;
	spinlock_lock(&backlight_devices_lock);
	for(at=&backlight_devices;*at&&*at!=backlight;at=&(*at)->next);
	if(!*at||!backlight->registered){
		spinlock_unlock(&backlight_devices_lock);
		return ENOENT;
	}
	if(backlight->users||backlight->unregistering){
		spinlock_unlock(&backlight_devices_lock);
		return EBUSY;
	}
	backlight->unregistering=true;
	spinlock_unlock(&backlight_devices_lock);
	if((r=backlight_sysfs_remove(backlight))!=0){
		spinlock_lock(&backlight_devices_lock);
		backlight->unregistering=false;
		spinlock_unlock(&backlight_devices_lock);
		return r;
	}
	(void)wait_event(
		&backlight->sysfs_wait,
		!__atomic_load_n(&backlight->sysfs_callbacks,__ATOMIC_ACQUIRE)
	);
	if((r=backlight_disable(backlight))!=0&&r!=ENODEV){
		(void)backlight_sysfs_add(backlight);
		spinlock_lock(&backlight_devices_lock);
		backlight->unregistering=false;
		spinlock_unlock(&backlight_devices_lock);
		return r;
	}
	backlight_ipcbus_unregister(backlight);
	spinlock_lock(&backlight_devices_lock);
	for(at=&backlight_devices;*at&&*at!=backlight;at=&(*at)->next);
	if(*at)*at=backlight->next;
	backlight->next=NULL;
	backlight->registered=false;
	backlight->unregistering=false;
	spinlock_unlock(&backlight_devices_lock);
	return 0;
}

backlight_device*backlight_find_by_node(const of_node*node){
	backlight_device*iter;
	if(unlikely(!node))return NULL;
	spinlock_lock(&backlight_devices_lock);
	for(iter=backlight_devices;iter;iter=iter->next)
		if(iter->registered&&!iter->unregistering&&iter->dev&&backlight_node_equal(&iter->dev->of,node))break;
	spinlock_unlock(&backlight_devices_lock);
	return iter;
}

backlight_device*backlight_get_by_node(const of_node*node){
	backlight_device*backlight=NULL;
	if(unlikely(!node))EPRET(EINVAL);
	spinlock_lock(&backlight_devices_lock);
	for(backlight=backlight_devices;backlight;backlight=backlight->next)
		if(backlight->registered&&!backlight->unregistering&&backlight->dev&&backlight_node_equal(&backlight->dev->of,node))break;
	if(backlight){
		if(backlight->users==UINT_MAX){
			spinlock_unlock(&backlight_devices_lock);
			EPRET(EOVERFLOW);
		}
		backlight->users++;
	}
	spinlock_unlock(&backlight_devices_lock);
	if(!backlight)EPRET(EPROBE_DEFER);
	errno=0;
	return backlight;
}

backlight_device*backlight_get_by_phandle(device*consumer,const char*property){
	of_phandle_args args;
	int r;
	if(unlikely(!consumer||!property||!*property))EPRET(EINVAL);
	r=of_parse_phandle_with_fixed_args(&consumer->of,property,0,0,&args);
	if(r)EPRET(r);
	return backlight_get_by_node(&args.node);
}

int backlight_put(backlight_device*backlight){
	if(unlikely(!backlight))return EINVAL;
	spinlock_lock(&backlight_devices_lock);
	if(!backlight->registered||!backlight->users){
		spinlock_unlock(&backlight_devices_lock);
		return ENOENT;
	}
	backlight->users--;
	spinlock_unlock(&backlight_devices_lock);
	return 0;
}

int backlight_set_brightness(backlight_device*backlight,unsigned brightness){
	unsigned previous;
	int r;
	if(unlikely(!backlight||brightness>backlight->max_brightness))return EINVAL;
	if((r=mutex_lock(&backlight->lock))!=0)return r;
	previous=backlight->brightness;
	if(!backlight->registered||backlight->unregistering)r=ENODEV;
	else if(backlight->enabled){
		backlight->brightness=brightness;
		r=backlight_update_status_locked(backlight);
		if(r)backlight->brightness=previous;
	}else{
		backlight->brightness=brightness;
		r=0;
	}
	mutex_unlock(&backlight->lock);
	if(!r&&brightness!=previous)backlight_ipcbus_changed(backlight,false);
	return r;
}

int backlight_get_brightness(backlight_device*backlight,unsigned*brightness){
	unsigned value;
	int r;
	if(unlikely(!backlight||!brightness))return EINVAL;
	if((r=mutex_lock(&backlight->lock))!=0)return r;
	if(!backlight->registered||backlight->unregistering)r=ENODEV;
	else if(backlight->enabled&&backlight->ops->get_brightness){
		r=backlight->ops->get_brightness(backlight,&value);
		if(!r)*brightness=MIN(value,backlight->max_brightness);
	}else{
		*brightness=backlight->brightness;
		r=0;
	}
	mutex_unlock(&backlight->lock);
	return r;
}

int backlight_update_status(backlight_device*backlight){
	int r;
	if(unlikely(!backlight))return EINVAL;
	if((r=mutex_lock(&backlight->lock))!=0)return r;
	r=backlight_update_status_locked(backlight);
	mutex_unlock(&backlight->lock);
	return r;
}

int backlight_enable(backlight_device*backlight){
	bool was_enabled;
	int r;
	if(unlikely(!backlight))return EINVAL;
	if((r=mutex_lock(&backlight->lock))!=0)return r;
	was_enabled=backlight->enabled;
	if(!backlight->registered||backlight->unregistering)r=ENODEV;
	else if(backlight->enabled)r=0;
	else{
		int previous_power=backlight->bl_power;
		backlight->bl_power=0;
		backlight->enabled=true;
		r=backlight_update_status_locked(backlight);
		if(r)backlight->enabled=false,backlight->bl_power=previous_power;
	}
	mutex_unlock(&backlight->lock);
	if(!r&&!was_enabled)backlight_ipcbus_changed(backlight,false);
	return r;
}

int backlight_disable(backlight_device*backlight){
	bool was_enabled;
	int r;
	if(unlikely(!backlight))return EINVAL;
	if((r=mutex_lock(&backlight->lock))!=0)return r;
	was_enabled=backlight->enabled;
	if(!backlight->registered)r=ENODEV;
	else if(!backlight->enabled)r=0;
	else{
		int previous_power=backlight->bl_power;
		backlight->bl_power=4;
		backlight->enabled=false;
		r=backlight_update_status_locked(backlight);
		if(r)backlight->bl_power=previous_power,backlight->enabled=true;
	}
	mutex_unlock(&backlight->lock);
	if(!r&&was_enabled)backlight_ipcbus_changed(backlight,false);
	return r;
}
