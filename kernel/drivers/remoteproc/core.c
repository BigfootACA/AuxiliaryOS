/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Remote processor lifecycle core, derived from Linux remoteproc_core.c.
 */

#define TAG "remoteproc"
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
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/firmware/firmware.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/sysfs.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/remoteproc/remoteproc.h>
#include<kernel/task/task.h>
#include<kernel/task/wait-event.h>

#define REMOTEPROC_MAX_FIRMWARE_DEFERS 2U
#define REMOTEPROC_MAX_STOP_FAILURES 3U

static spinlock registry_lock;
static remoteproc*processors;
static unsigned next_remoteproc_index;
static wait_queue autoboot_waitq=wait_queue_initiator("remoteproc-autoboot");
static bool autoboot_released;
#ifdef CONFIG_FULL_SELFTEST
static void(*remoteproc_sysfs_store_hook)(remoteproc*,remoteproc_sysfs_store,void*);
static void*remoteproc_sysfs_store_hook_arg;
static void(*remoteproc_autoboot_hook)(remoteproc*,void*);
static void*remoteproc_autoboot_hook_arg;
static bool(*remoteproc_firmware_wait_hook)(remoteproc*,bool,void*);
static void*remoteproc_firmware_wait_hook_arg;
#endif

static void publish(remoteproc*rproc){
	spinlock_lock(&registry_lock);
	rproc->registry_next=processors,processors=rproc;
	spinlock_unlock(&registry_lock);
}
static int unpublish(remoteproc*rproc){
	remoteproc**at;
	int error=ENOENT;
	spinlock_lock(&registry_lock);
	for(at=&processors;*at;at=&(*at)->registry_next)if(*at==rproc){
		if(rproc->users)error=EBUSY;
		else{*at=rproc->registry_next;rproc->registry_next=NULL;error=0;}
		break;
	}
	spinlock_unlock(&registry_lock);
	return error;
}
remoteproc*remoteproc_get_by_device(device*dev){
	remoteproc*found=NULL;
	int error=ENOENT;
	if(!dev)EPRET(EINVAL);
	spinlock_lock(&registry_lock);
	for(remoteproc*rproc=processors;rproc;rproc=rproc->registry_next)if(rproc->dev==dev){
		if(rproc->users==UINT_MAX)error=EOVERFLOW;
		else{rproc->users++;found=rproc;}
		break;
	}
	spinlock_unlock(&registry_lock);
	if(!found)SETERR(error);
	return found;
}
void remoteproc_put(remoteproc*rproc){
	if(!rproc)return;
	spinlock_lock(&registry_lock);
	assert(rproc->users);
	rproc->users--;
	spinlock_unlock(&registry_lock);
}

static const char*remoteproc_crash_name(remoteproc_crash_type type){
	switch(type){
		case REMOTEPROC_MMU_FAULT:return "MMU fault";
		case REMOTEPROC_WATCHDOG:return "watchdog";
		case REMOTEPROC_FATAL_ERROR:return "fatal error";
		default:return "unknown";
	}
}

struct remoteproc_sysfs{
	sysfs_attribute name;
	sysfs_attribute state;
	sysfs_attribute firmware;
	sysfs_attribute recovery;
	sysfs_attribute coredump;
};

static const char*remoteproc_state_name(remoteproc_state state){
	switch(state){
		case REMOTEPROC_RUNNING:return "running";
		case REMOTEPROC_CRASHED:return "crashed";
		case REMOTEPROC_OFFLINE:return "offline";
		case REMOTEPROC_LOADING:return "offline";
		case REMOTEPROC_STOPPING:return "running";
		case REMOTEPROC_FAILED:return "offline";
		default:return "invalid";
	}
}

static const char*remoteproc_bus_state_name(remoteproc_state state){
	switch(state){
		case REMOTEPROC_LOADING:return "loading";
		case REMOTEPROC_FAILED:return "failed";
		case REMOTEPROC_RUNNING:return "running";
		case REMOTEPROC_CRASHED:return "crashed";
		case REMOTEPROC_STOPPING:return "stopping";
		default:return "offline";
	}
}

static const char*remoteproc_firmware_name(remoteproc*rproc){
	return rproc->firmware_override?:rproc->firmware_name;
}

static const char*remoteproc_coredump_name(remoteproc_coredump mode){
	switch(mode){
		case REMOTEPROC_COREDUMP_ENABLED:return "enabled";
		case REMOTEPROC_COREDUMP_INLINE:return "inline";
		default:return "disabled";
	}
}

static int remoteproc_bus_read_name(ipcbus_writer*w,
	const ipcbus_kread*read,void*private){
	remoteproc*rproc=private;
	(void)read;
	if(!rproc||!rproc->name)return EINVAL;
	return ipcbus_write_string(w,rproc->name);
}

static int remoteproc_bus_read_state(ipcbus_writer*w,
	const ipcbus_kread*read,void*private){
	remoteproc*rproc=private;
	(void)read;
	if(!rproc)return EINVAL;
	return ipcbus_write_string(w,remoteproc_bus_state_name(remoteproc_get_state(rproc)));
}

static void remoteproc_bus_unregister(remoteproc*rproc){
	if(rproc->bus_state)ipcbus_kproperty_destroy(rproc->bus_state);
	if(rproc->bus_name)ipcbus_kproperty_destroy(rproc->bus_name);
	rproc->bus_state=NULL,rproc->bus_name=NULL;
}

static int remoteproc_bus_register(remoteproc*rproc){
	char path[FILE_PATH_MAX];
	int r;
	if(!rproc||!rproc->name||strchr(rproc->name,'/'))return EINVAL;
	if((r=kobject_bus_path(path,sizeof(path),"/kernel/remoteproc",rproc->name)))return r;
	r=ipcbus_kproperty_create_lazy(path,"Name",IPCBUS_PROP_READONLY,
		0777U,NULL,remoteproc_bus_read_name,rproc,&rproc->bus_name);
	if(r)return r;
	r=ipcbus_kproperty_create_lazy(path,"State",IPCBUS_PROP_READONLY,
		0777U,NULL,remoteproc_bus_read_state,rproc,&rproc->bus_state);
	if(r)remoteproc_bus_unregister(rproc);
	return r;
}

static int remoteproc_sysfs_read_text(
	const char*text,uint64_t offset,void*out,size_t size,size_t*done
){
	uint8_t*buffer=out;
	size_t length=strlen(text)+1;
	if(!done)return EINVAL;
	*done=0;
	if(offset>=length)return 0;
	*done=MIN(size,length-(size_t)offset);
	for(size_t i=0;i<*done;i++){
		size_t at=(size_t)offset+i;
		buffer[i]=at+1U==length?'\n':(uint8_t)text[at];
	}
	return 0;
}

static int remoteproc_sysfs_read_name(
	void*context,uint64_t offset,void*out,size_t size,size_t*done
){
	remoteproc*rproc=context;
	if(!rproc)return EINVAL;
	return remoteproc_sysfs_read_text(rproc->name,offset,out,size,done);
}

static int remoteproc_sysfs_read_state(
	void*context,uint64_t offset,void*out,size_t size,size_t*done
){
	remoteproc*rproc=context;
	if(!rproc)return EINVAL;
	return remoteproc_sysfs_read_text(
		remoteproc_state_name(remoteproc_get_state(rproc)),
		offset,out,size,done
	);
}

static int remoteproc_sysfs_read_firmware(
	void*context,uint64_t offset,void*out,size_t size,size_t*done
){
	remoteproc*rproc=context;
	int r;
	if(!rproc)return EINVAL;
	if((r=mutex_lock(&rproc->operation_lock))!=0)return r;
	r=remoteproc_sysfs_read_text(remoteproc_firmware_name(rproc),offset,out,size,done);
	mutex_unlock(&rproc->operation_lock);
	return r;
}

static int remoteproc_sysfs_read_recovery(
	void*context,uint64_t offset,void*out,size_t size,size_t*done
){
	remoteproc*rproc=context;
	const char*value;
	int r;
	if(!rproc)return EINVAL;
	if((r=mutex_lock(&rproc->operation_lock))!=0)return r;
	value=rproc->recovery_disabled?"disabled":"enabled";
	r=remoteproc_sysfs_read_text(value,offset,out,size,done);
	mutex_unlock(&rproc->operation_lock);
	return r;
}

static int remoteproc_sysfs_read_coredump(
	void*context,uint64_t offset,void*out,size_t size,size_t*done
){
	remoteproc*rproc=context;
	const char*value;
	int r;
	if(!rproc)return EINVAL;
	if((r=mutex_lock(&rproc->operation_lock))!=0)return r;
	value=remoteproc_coredump_name(rproc->coredump);
	r=remoteproc_sysfs_read_text(value,offset,out,size,done);
	mutex_unlock(&rproc->operation_lock);
	return r;
}

static int remoteproc_sysfs_write_text(const void*buffer,size_t size,
	char*out,size_t capacity,size_t*length){
	const char*input=buffer;
	if(size&&input[size-1]=='\n')size--;
	if(!size||size>=capacity)return EINVAL;
	memcpy(out,input,size);out[size]=0;
	if(length)*length=size;
	return 0;
}

static int remoteproc_sysfs_write_firmware(void*context,const void*buffer,size_t size){
	remoteproc*rproc=context;
	char value[FILE_NAME_MAX];
	char*copy;
	int r;
	if(!rproc)return EINVAL;
	if((r=mutex_lock(&rproc->operation_lock))!=0)return r;
	#ifdef CONFIG_FULL_SELFTEST
	if(remoteproc_sysfs_store_hook)
		remoteproc_sysfs_store_hook(rproc,REMOTEPROC_SYSFS_FIRMWARE,
			remoteproc_sysfs_store_hook_arg);
	#endif
	if(remoteproc_get_state(rproc)!=REMOTEPROC_OFFLINE&&
	   remoteproc_get_state(rproc)!=REMOTEPROC_FAILED){
		mutex_unlock(&rproc->operation_lock);
		return EBUSY;
	}
	{
		const char*input=buffer;
		size_t length=0;
		while(length<size&&input[length]!='\n')length++;
		if(!length||length>=sizeof(value)){
			mutex_unlock(&rproc->operation_lock);
			return EINVAL;
		}
		memcpy(value,input,length);
		value[length]=0;
	}
	if(!(copy=strdup(value))){
		mutex_unlock(&rproc->operation_lock);
		return ENOMEM;
	}
	free(rproc->firmware_override);
	rproc->firmware_override=copy;
	mutex_unlock(&rproc->operation_lock);
	return 0;
}

static int remoteproc_sysfs_write_state(void*context,const void*buffer,size_t size){
	remoteproc*rproc=context;
	char value[16];
	int r;
	if(!rproc)return EINVAL;
	if((r=remoteproc_sysfs_write_text(buffer,size,value,sizeof(value),NULL)))return r;
	if(!strcmp(value,"start"))return remoteproc_boot(rproc);
	if(!strcmp(value,"stop")){
		remoteproc_state state=remoteproc_get_state(rproc);
		if(state==REMOTEPROC_OFFLINE||
		   (state==REMOTEPROC_FAILED&&!rproc->resources_retained))return EINVAL;
		return remoteproc_shutdown(rproc);
	}
	return EINVAL;
}

static int remoteproc_sysfs_write_recovery(void*context,const void*buffer,size_t size){
	remoteproc*rproc=context;
	char value[16];
	remoteproc_state state;
	int r;
	if(!rproc)return EINVAL;
	if((r=remoteproc_sysfs_write_text(buffer,size,value,sizeof(value),NULL)))return r;
	if((r=mutex_lock(&rproc->operation_lock))!=0)return r;
	#ifdef CONFIG_FULL_SELFTEST
	if(remoteproc_sysfs_store_hook)
		remoteproc_sysfs_store_hook(rproc,REMOTEPROC_SYSFS_RECOVERY,
			remoteproc_sysfs_store_hook_arg);
	#endif
	if(!strcmp(value,"disabled")){
		rproc->recovery_disabled=true;
		mutex_unlock(&rproc->operation_lock);
		return 0;
	}
	if(strcmp(value,"enabled")&&strcmp(value,"recover")){
		mutex_unlock(&rproc->operation_lock);
		return EINVAL;
	}
	if(!strcmp(value,"enabled"))rproc->recovery_disabled=false;
	state=remoteproc_get_state(rproc);
	mutex_unlock(&rproc->operation_lock);
	if(state==REMOTEPROC_CRASHED)return remoteproc_recover(rproc);
	return 0;
}

static int remoteproc_sysfs_write_coredump(void*context,const void*buffer,size_t size){
	remoteproc*rproc=context;
	char value[16];
	int r;
	if(!rproc)return EINVAL;
	if((r=remoteproc_sysfs_write_text(buffer,size,value,sizeof(value),NULL)))return r;
	if((r=mutex_lock(&rproc->operation_lock))!=0)return r;
	#ifdef CONFIG_FULL_SELFTEST
	if(remoteproc_sysfs_store_hook)
		remoteproc_sysfs_store_hook(rproc,REMOTEPROC_SYSFS_COREDUMP,
			remoteproc_sysfs_store_hook_arg);
	#endif
	if(remoteproc_get_state(rproc)==REMOTEPROC_CRASHED){
		mutex_unlock(&rproc->operation_lock);
		return EBUSY;
	}
	if(!strcmp(value,"disabled"))rproc->coredump=REMOTEPROC_COREDUMP_DISABLED;
	else if(!strcmp(value,"enabled"))rproc->coredump=REMOTEPROC_COREDUMP_ENABLED;
	else if(!strcmp(value,"inline"))rproc->coredump=REMOTEPROC_COREDUMP_INLINE;
	else{
		mutex_unlock(&rproc->operation_lock);
		return EINVAL;
	}
	mutex_unlock(&rproc->operation_lock);
	return 0;
}

#ifdef CONFIG_FULL_SELFTEST
void remoteproc_test_set_sysfs_store_hook(
	void(*hook)(remoteproc*,remoteproc_sysfs_store,void*),void*arg
){
	remoteproc_sysfs_store_hook=hook;
	remoteproc_sysfs_store_hook_arg=arg;
}
void remoteproc_test_set_autoboot_hook(void(*hook)(remoteproc*,void*),void*arg){
	remoteproc_autoboot_hook=hook;
	remoteproc_autoboot_hook_arg=arg;
}
void remoteproc_test_set_firmware_wait_hook(bool(*hook)(remoteproc*,bool,void*),void*arg){
	remoteproc_firmware_wait_hook=hook;
	remoteproc_firmware_wait_hook_arg=arg;
}
#endif

static int remoteproc_sysfs_size_name(void*context,size_t*size){
	remoteproc*rproc=context;
	if(!rproc||!size)return EINVAL;
	*size=strlen(rproc->name)+1;
	return 0;
}

static int remoteproc_sysfs_size_state(void*context,size_t*size){
	remoteproc*rproc=context;
	if(!rproc||!size)return EINVAL;
	*size=strlen(remoteproc_state_name(remoteproc_get_state(rproc)))+1;
	return 0;
}

static int remoteproc_sysfs_size_firmware(void*context,size_t*size){
	remoteproc*rproc=context;
	int r;
	if(!rproc||!size)return EINVAL;
	if((r=mutex_lock(&rproc->operation_lock))!=0)return r;
	*size=strlen(remoteproc_firmware_name(rproc))+1;
	mutex_unlock(&rproc->operation_lock);
	return 0;
}

static int remoteproc_sysfs_size_recovery(void*context,size_t*size){
	remoteproc*rproc=context;
	int r;
	if(!rproc||!size)return EINVAL;
	if((r=mutex_lock(&rproc->operation_lock))!=0)return r;
	*size=strlen(rproc->recovery_disabled?"disabled":"enabled")+1;
	mutex_unlock(&rproc->operation_lock);
	return 0;
}

static int remoteproc_sysfs_size_coredump(void*context,size_t*size){
	remoteproc*rproc=context;
	int r;
	if(!rproc||!size)return EINVAL;
	if((r=mutex_lock(&rproc->operation_lock))!=0)return r;
	*size=strlen(remoteproc_coredump_name(rproc->coredump))+1;
	mutex_unlock(&rproc->operation_lock);
	return 0;
}

static int remoteproc_sysfs_register(remoteproc*rproc){
	static const char prefix[]="/class/remoteproc/";
	remoteproc_sysfs*sysfs;
	size_t base,name_size,state_size,firmware_size,recovery_size,coredump_size;
	char*name_path,*state_path,*firmware_path,*recovery_path,*coredump_path;
	int error;
	base=sizeof(prefix)-1U+sizeof("remoteproc")-1U+10U;
	name_size=base+sizeof("/name");
	state_size=base+sizeof("/state");
	firmware_size=base+sizeof("/firmware");
	recovery_size=base+sizeof("/recovery");
	coredump_size=base+sizeof("/coredump");
	if(name_size+state_size+firmware_size+recovery_size+coredump_size>FILE_PATH_MAX*5U)
		return ENAMETOOLONG;
	if(!(sysfs=zalloc(sizeof(*sysfs)+name_size+state_size+firmware_size+
		recovery_size+coredump_size)))return ENOMEM;
	name_path=(char*)(sysfs+1);
	state_path=name_path+name_size;
	firmware_path=state_path+state_size;
	recovery_path=firmware_path+firmware_size;
	coredump_path=recovery_path+recovery_size;
	(void)snprintf(name_path,name_size,"%sremoteproc%u/name",prefix,rproc->index);
	(void)snprintf(state_path,state_size,"%sremoteproc%u/state",prefix,rproc->index);
	(void)snprintf(firmware_path,firmware_size,"%sremoteproc%u/firmware",prefix,rproc->index);
	(void)snprintf(recovery_path,recovery_size,"%sremoteproc%u/recovery",prefix,rproc->index);
	(void)snprintf(coredump_path,coredump_size,"%sremoteproc%u/coredump",prefix,rproc->index);
	sysfs->name=(sysfs_attribute){
		.path=name_path,.mode=0444,.context=rproc,
		.read=remoteproc_sysfs_read_name,
		.get_size=remoteproc_sysfs_size_name,
	};
	sysfs->state=(sysfs_attribute){
		.path=state_path,.mode=0644,.context=rproc,
		.read=remoteproc_sysfs_read_state,
		.get_size=remoteproc_sysfs_size_state,
		.write=remoteproc_sysfs_write_state,
	};
	sysfs->firmware=(sysfs_attribute){
		.path=firmware_path,.mode=0644,.context=rproc,
		.read=remoteproc_sysfs_read_firmware,
		.get_size=remoteproc_sysfs_size_firmware,
		.write=remoteproc_sysfs_write_firmware,
	};
	sysfs->recovery=(sysfs_attribute){
		.path=recovery_path,.mode=0644,.context=rproc,
		.read=remoteproc_sysfs_read_recovery,
		.get_size=remoteproc_sysfs_size_recovery,
		.write=remoteproc_sysfs_write_recovery,
	};
	sysfs->coredump=(sysfs_attribute){
		.path=coredump_path,.mode=0644,.context=rproc,
		.read=remoteproc_sysfs_read_coredump,
		.get_size=remoteproc_sysfs_size_coredump,
		.write=remoteproc_sysfs_write_coredump,
	};
	if((error=sysfs_register_attribute(&sysfs->name))!=0)goto fail;
	if((error=sysfs_register_attribute(&sysfs->state))!=0){
		(void)sysfs_unregister_attribute(&sysfs->name);
		goto fail;
	}
	if((error=sysfs_register_attribute(&sysfs->firmware))!=0)goto fail_state;
	if((error=sysfs_register_attribute(&sysfs->recovery))!=0)goto fail_firmware;
	if((error=sysfs_register_attribute(&sysfs->coredump))!=0)goto fail_recovery;
	rproc->sysfs=sysfs;
	return 0;
fail_recovery:
	(void)sysfs_unregister_attribute(&sysfs->recovery);
fail_firmware:
	(void)sysfs_unregister_attribute(&sysfs->firmware);
fail_state:
	(void)sysfs_unregister_attribute(&sysfs->state);
	(void)sysfs_unregister_attribute(&sysfs->name);
fail:
	free(sysfs);
	return error;
}

static void remoteproc_sysfs_unregister(remoteproc*rproc){
	remoteproc_sysfs*sysfs=rproc->sysfs;
	if(!sysfs)return;
	rproc->sysfs=NULL;
	if(sysfs_unregister_attribute(&sysfs->coredump)!=0)
		dev_warn(rproc->dev,"remoteproc %s sysfs coredump was not published",rproc->name);
	if(sysfs_unregister_attribute(&sysfs->recovery)!=0)
		dev_warn(rproc->dev,"remoteproc %s sysfs recovery was not published",rproc->name);
	if(sysfs_unregister_attribute(&sysfs->firmware)!=0)
		dev_warn(rproc->dev,"remoteproc %s sysfs firmware was not published",rproc->name);
	if(sysfs_unregister_attribute(&sysfs->state)!=0)
		dev_warn(rproc->dev,"remoteproc %s sysfs state was not published",rproc->name);
	if(sysfs_unregister_attribute(&sysfs->name)!=0)
		dev_warn(rproc->dev,"remoteproc %s sysfs name was not published",rproc->name);
	free(sysfs);
}

remoteproc_state remoteproc_get_state(remoteproc*rproc){
	remoteproc_state state=REMOTEPROC_OFFLINE;
	uintn_t flags;
	if(!rproc)return state;
	flags=spinlock_lock_irqsave(&rproc->state_lock);
	state=rproc->state;
	spinlock_unlock_irqrestore(&rproc->state_lock,flags);
	return state;
}

bool remoteproc_previous_running(remoteproc*rproc){
	bool running;
	if(!rproc||!rproc->ops||!rproc->ops->previous_running||mutex_trylock(&rproc->operation_lock)!=0)return true;
	running=rproc->ops->previous_running(rproc);
	mutex_unlock(&rproc->operation_lock);
	return running;
}

static void remoteproc_set_result(remoteproc*rproc,remoteproc_state state,int error){
	uintn_t flags=spinlock_lock_irqsave(&rproc->state_lock);
	rproc->state=state,rproc->last_error=error;
	spinlock_unlock_irqrestore(&rproc->state_lock,flags);
}

int remoteproc_add_subdev(remoteproc*rproc,remoteproc_subdev*subdevice){
	int r;
	if(unlikely(!rproc||!subdevice||(!subdevice->prepare&&!subdevice->start&&
		!subdevice->stop&&!subdevice->unprepare)))
		return EINVAL;
	if(subdevice->added)return EEXIST;
	if(remoteproc_get_state(rproc)!=REMOTEPROC_OFFLINE)return EBUSY;
	subdevice->node=(list){NULL,NULL};
	if((r=list_obj_add(&rproc->subdevices,&subdevice->node))!=0)
		return errno?:ENOMEM;
	subdevice->added=true,subdevice->prepared=false,subdevice->started=false;
	return 0;
}

int remoteproc_remove_subdev(remoteproc*rproc,remoteproc_subdev*subdevice){
	remoteproc_state state;
	if(unlikely(!rproc||!subdevice))return EINVAL;
	if(!subdevice->added)return ENOENT;
	state=remoteproc_get_state(rproc);
	if(subdevice->prepared||subdevice->started||
	   (state!=REMOTEPROC_OFFLINE&&state!=REMOTEPROC_FAILED))
		return EBUSY;
	if(list_obj_strip(&rproc->subdevices,&subdevice->node)!=0)
		return errno?:ENOENT;
	subdevice->node=(list){NULL,NULL},subdevice->added=false;
	return 0;
}

static int remoteproc_start_subdevices(remoteproc*rproc){
	list*entry;
	int r;
	for(entry=rproc->subdevices;entry;entry=entry->next){
		remoteproc_subdev*subdevice=container_of(entry,remoteproc_subdev,node);
		if(subdevice->start&&(r=subdevice->start(subdevice))!=0){
			dev_error(
				rproc->dev,
				"remoteproc %s subdevice start failed: %s",
				rproc->name,strerror(r)
			);
			return r;
		}
		subdevice->started=true;
	}
	return 0;
}

static int remoteproc_prepare_subdevices(remoteproc*rproc){
	int result;
	for(list*entry=rproc->subdevices;entry;entry=entry->next){
		remoteproc_subdev*subdevice=container_of(entry,remoteproc_subdev,node);
		if(subdevice->prepare&&(result=subdevice->prepare(subdevice))!=0)
			return result;
		subdevice->prepared=true;
	}
	return 0;
}

static int remoteproc_stop_subdevices(remoteproc*rproc,bool crashed){
	list*entry=list_last(rproc->subdevices);
	for(;entry;entry=entry->prev){
		remoteproc_subdev*subdevice=container_of(entry,remoteproc_subdev,node);
		int r;
		if(!subdevice->started)continue;
		if(subdevice->stop&&(r=subdevice->stop(subdevice,crashed))!=0){
			dev_error(
				rproc->dev,
				"remoteproc %s subdevice stop failed: %s",
				rproc->name,strerror(r)
			);
			return r;
		}
		subdevice->started=false;
	}
	return 0;
}

static void remoteproc_unprepare_subdevices(remoteproc*rproc){
	list*entry=list_last(rproc->subdevices);
	for(;entry;entry=entry->prev){
		remoteproc_subdev*subdevice=container_of(entry,remoteproc_subdev,node);
		if(!subdevice->prepared)continue;
		if(subdevice->unprepare)subdevice->unprepare(subdevice);
		subdevice->prepared=false;
	}
}

static int remoteproc_boot_rollback(remoteproc*rproc){
	int error=remoteproc_stop_subdevices(rproc,true);
	if(error){
		rproc->power=1;
		rproc->started=true;
		rproc->resources_retained=true;
		remoteproc_set_result(rproc,REMOTEPROC_FAILED,error);
		return error;
	}
	error=rproc->ops->stop(rproc);
	if(!error){
		rproc->started=false;
		return 0;
	}
	rproc->started=true;
	rproc->power=1;
	rproc->resources_retained=true;
	remoteproc_set_result(rproc,REMOTEPROC_FAILED,error);
	dev_error(
		rproc->dev,
		"remoteproc %s boot rollback retained resources: %s",
		rproc->name,strerror(error)
	);
	return error;
}

static int remoteproc_firmware_fallback(remoteproc*rproc,const firmware**fw,const char*name){
	if(rproc->ops&&rproc->ops->request_firmware)return rproc->ops->request_firmware(rproc,fw,name);
	return request_firmware_in(fw,rproc->firmware_fallback,name,rproc->dev);
}
int remoteproc_request_firmware(remoteproc*rproc,const firmware**fw,const char*name,const char*fallback_name){
	char alternative[FILE_NAME_MAX];
	const char*base;
	size_t length;
	int r,first;
	if(unlikely(!rproc||!fw||!name||!name[0]))return EINVAL;
	r=request_firmware(fw,name,rproc->dev);
	if(!firmware_missing(r)||(!rproc->firmware_fallback&&
		(!rproc->ops||!rproc->ops->request_firmware)))return r;
	/* Firmware partitions keep every image in one directory, by base name. */
	if(!fallback_name||!fallback_name[0])fallback_name=name;
	base=strrchr(fallback_name,'/');
	base=base?base+1:fallback_name;
	r=remoteproc_firmware_fallback(rproc,fw,base);
	if(!firmware_missing(r)&&r!=EPROBE_DEFER)return r;
	first=r;
	length=strlen(base);
	if(length<=4U||length>=sizeof(alternative)||strcmp(base+length-4U,".mbn"))return r;
	/* The MDT loader then reads the .bNN segments from the same directory. */
	memcpy(alternative,base,length-4U);
	memcpy(alternative+length-4U,".mdt",sizeof(".mdt"));
	r=remoteproc_firmware_fallback(rproc,fw,alternative);
	return first==EPROBE_DEFER&&firmware_missing(r)?first:r;
}

int remoteproc_init(remoteproc*rproc,device*dev,const char*name,const remoteproc_ops*ops,const char*firmware_name,void*private,bool auto_boot){
	if(unlikely(!rproc||!dev||!name||!name[0]||!ops||!ops->load||!ops->start||!ops->stop||!firmware_name||!firmware_name[0]))
		return EINVAL;
	memzero(rproc,sizeof(*rproc));
	rproc->dev=dev,rproc->name=name,rproc->ops=ops;
	rproc->firmware_name=firmware_name,rproc->private=private;
	rproc->auto_boot=auto_boot,rproc->state=REMOTEPROC_OFFLINE;
	mutex_init(&rproc->operation_lock,"remoteproc-operation");
	spinlock_init(&rproc->state_lock);
	spinlock_init(&rproc->dump_lock);
	completion_init(&rproc->firmware_cancel,"remoteproc-firmware-cancel");
	return 0;
}

static int remoteproc_boot_attempt(remoteproc*rproc,bool*reported){
	const firmware*fw=NULL;
	remoteproc_state state;
	int r;
	if(reported)*reported=false;
	if(unlikely(!rproc))return EINVAL;
	if((r=mutex_lock(&rproc->operation_lock))!=0)return r;
	if(unlikely(!rproc->registered||
		__atomic_load_n(&rproc->removing,__ATOMIC_ACQUIRE))){
		r=ENODEV;
		goto out;
	}
	state=remoteproc_get_state(rproc);
	if(state==REMOTEPROC_STOPPING||
	   (state==REMOTEPROC_FAILED&&rproc->resources_retained)){
		r=EBUSY;
		goto out;
	}
	/* Linux treats every already-powered state as an idempotent boot. */
	if(rproc->power){
		if(rproc->power==UINT_MAX)r=EOVERFLOW;
		else rproc->power++;
		goto out;
	}
	if(state!=REMOTEPROC_OFFLINE&&state!=REMOTEPROC_FAILED){
		r=EBUSY;
		goto out;
	}
	remoteproc_set_result(rproc,REMOTEPROC_LOADING,0);
	device_trace_probe(rproc->dev,"remoteproc-firmware-request");
	if((r=remoteproc_request_firmware(rproc,&fw,remoteproc_firmware_name(rproc),rproc->firmware_fallback_name))!=0){
		if(r==ENXIO||r==ENODEV||r==EPROBE_DEFER){
			if(rproc->firmware_defer_count++<REMOTEPROC_MAX_FIRMWARE_DEFERS){
				r=EPROBE_DEFER;
				remoteproc_set_result(rproc,REMOTEPROC_OFFLINE,r);
				goto out;
			}
			r=ENODEV;
			dev_error(
				rproc->dev,"remoteproc %s firmware remained unavailable: %s",
				rproc->name,strerror(r)
			);
			goto failed;
		}
		dev_error(
			rproc->dev,"remoteproc %s missing firmware %s: %s",
			rproc->name,remoteproc_firmware_name(rproc),strerror(r)
		);
		if(reported)*reported=true;
		goto failed;
	}
	rproc->stop_crashed=false;
	if(rproc->ops->prepare){
		if((r=rproc->ops->prepare(rproc))!=0)goto failed;
		rproc->prepared=true;
	}
	rproc->firmware_defer_count=0;
	device_trace_probe(rproc->dev,"remoteproc-load");
	if((r=rproc->ops->load(rproc,fw))!=0){
		dev_error(
			rproc->dev,
			"remoteproc %s load callback failed: %s",
			rproc->name,strerror(r)
		);
		if(reported)*reported=true;
		goto failed;
	}
	rproc->prepared=true;
	if((r=remoteproc_prepare_subdevices(rproc))!=0)goto failed;
	device_trace_probe(rproc->dev,"remoteproc-start");
	if((r=rproc->ops->start(rproc))!=0){
		dev_error(
			rproc->dev,
			"remoteproc %s start callback failed: %s",
			rproc->name,strerror(r)
		);
		if(reported)*reported=true;
		if(remoteproc_boot_rollback(rproc))goto retained;
		goto failed;
	}
	rproc->started=true;
	device_trace_probe(rproc->dev,"remoteproc-subdevices");
	if((r=remoteproc_start_subdevices(rproc))!=0){
		int cleanup=remoteproc_boot_rollback(rproc);
		if(reported)*reported=true;
		if(cleanup)
			dev_error(
				rproc->dev,
				"remoteproc %s subdevice rollback failed: %s",
				rproc->name,strerror(cleanup)
			);
		if(cleanup)goto retained;
		goto failed;
	}
	uintn_t flags = spinlock_lock_irqsave(&rproc->state_lock);

	if (rproc->state == REMOTEPROC_LOADING) {
		rproc->state = REMOTEPROC_RUNNING;
		rproc->last_error = 0;
		rproc->power=1;
	} else {
		r = EIO;
	}
	spinlock_unlock_irqrestore(&rproc->state_lock, flags);
	if (r) {
		if(remoteproc_boot_rollback(rproc))
			goto retained;
		goto failed;
	}
	release_firmware(fw);
	mutex_unlock(&rproc->operation_lock);
	return 0;
retained:
	device_trace_probe(rproc->dev,"remoteproc-rollback-retained");
	release_firmware(fw);
	mutex_unlock(&rproc->operation_lock);
	return rproc->last_error;
failed:
	device_trace_probe(rproc->dev,"remoteproc-unprepare");
	remoteproc_unprepare_subdevices(rproc);
	if(rproc->prepared&&rproc->ops->unprepare)rproc->ops->unprepare(rproc);
	rproc->prepared=false,rproc->started=false;
	remoteproc_set_result(rproc,REMOTEPROC_FAILED,r);
	release_firmware(fw);
out:
	mutex_unlock(&rproc->operation_lock);
	return r;
}

int remoteproc_boot(remoteproc*rproc){
	return remoteproc_boot_attempt(rproc,NULL);
}

static int remoteproc_shutdown_locked(remoteproc*rproc,bool exclusive){
	remoteproc_state state=remoteproc_get_state(rproc);
	int r;
	if(state!=REMOTEPROC_RUNNING&&state!=REMOTEPROC_CRASHED&&
	   state!=REMOTEPROC_STOPPING&&
	   !(state==REMOTEPROC_FAILED&&rproc->resources_retained)){
		return state==REMOTEPROC_OFFLINE||state==REMOTEPROC_FAILED?0:EBUSY;
	}
	if(!rproc->power)return EINVAL;
	if(exclusive&&rproc->power>1U){
		dev_warn(
			rproc->dev,
			"remote processor %s has %u power references; refusing handoff",
			rproc->name,rproc->power
		);
		return EBUSY;
	}
	if(state!=REMOTEPROC_STOPPING&&state!=REMOTEPROC_FAILED){
		if(--rproc->power)return 0;
		rproc->stop_crashed=state==REMOTEPROC_CRASHED;
	}
	remoteproc_set_result(rproc,REMOTEPROC_STOPPING,0);
	if((r=remoteproc_stop_subdevices(rproc,rproc->stop_crashed))!=0){
		rproc->power=1;
		remoteproc_set_result(rproc,REMOTEPROC_STOPPING,r);
		return r;
	}
	if((r=rproc->ops->stop(rproc))!=0)
		dev_error(
			rproc->dev,
			"remoteproc %s stop callback failed: %s",
			rproc->name,strerror(r)
		);
	if(r){
		rproc->power=1;
		if(++rproc->stop_fail_count>=REMOTEPROC_MAX_STOP_FAILURES){
			rproc->resources_retained=true;
			remoteproc_set_result(rproc,REMOTEPROC_FAILED,r);
			dev_error(rproc->dev,
				"remoteproc %s stop failed permanently; resources retained: %s",
				rproc->name,strerror(r));
		}else remoteproc_set_result(rproc,REMOTEPROC_STOPPING,r);
		return r;
	}
	rproc->started=false;
	if(rproc->stop_crashed&&rproc->ops->coredump){
		rproc->dump_error=rproc->ops->coredump(rproc);
		if(rproc->dump_error)dev_warn(rproc->dev,"remoteproc %s dump failed: %s",
			rproc->name,strerror(rproc->dump_error));
	}
	remoteproc_unprepare_subdevices(rproc);
	if(rproc->ops->unprepare)rproc->ops->unprepare(rproc);
	rproc->prepared=false;
	rproc->stop_fail_count=0;
	rproc->resources_retained=false;
	rproc->power=0;
	remoteproc_set_result(rproc,REMOTEPROC_OFFLINE,0);
	return 0;
}

int remoteproc_shutdown(remoteproc*rproc){
	int r;
	if(unlikely(!rproc))return EINVAL;
	if((r=mutex_lock(&rproc->operation_lock))!=0)return r;
	r=remoteproc_shutdown_locked(rproc,false);
	mutex_unlock(&rproc->operation_lock);
	return r;
}

static int remoteproc_handoff_check_resources(remoteproc*rproc){
	if(!rproc->ops->holds_resources||!rproc->ops->holds_resources(rproc))return 0;
	if(rproc->ops->holds_only_kept_resources&&
	   rproc->ops->holds_only_kept_resources(rproc)){
		dev_warn(
			rproc->dev,
			"remote processor %s is stopped but retains handoff resources",
			rproc->name
		);
		return 0;
	}
	dev_error(
		rproc->dev,
		"remoteproc %s failed handoff cleanup retained non-kept resources",
		rproc->name
	);
	return EBUSY;
}

static int remoteproc_failed_handoff_locked(remoteproc*rproc){
	bool retained=false;
	int r;
	if(!rproc->ops->holds_resources||!rproc->ops->holds_resources(rproc))return 0;
	if((r=rproc->ops->stop(rproc))!=0){
		dev_error(
			rproc->dev,
			"remoteproc %s failed handoff cleanup failed: %s",
			rproc->name,strerror(r)
		);
		return r;
	}
	if(rproc->ops->unprepare)rproc->ops->unprepare(rproc);
	retained=rproc->ops->holds_resources&&rproc->ops->holds_resources(rproc);
	if((r=remoteproc_handoff_check_resources(rproc))!=0)return r;
	if(!retained)dev_info(
		rproc->dev,"remote processor %s released failed boot resources for the handoff",rproc->name
	);
	return 0;
}

int remoteproc_recover(remoteproc*rproc){
	remoteproc_state state;
	remoteproc*held;
	int result;
	if(unlikely(!rproc))return EINVAL;
	held=remoteproc_get_by_device(rproc->dev);
	if(held!=rproc){
		if(held)remoteproc_put(held);
		return ENODEV;
	}
	state=remoteproc_get_state(rproc);
	if(state!=REMOTEPROC_CRASHED&&state!=REMOTEPROC_STOPPING&&
	   !(state==REMOTEPROC_FAILED&&rproc->resources_retained))result=EINVAL;
	else if(!(result=remoteproc_shutdown(rproc)))result=remoteproc_boot(rproc);
	remoteproc_put(held);
	return result;
}

static int remoteproc_handoff_offline(device_handoff_offline*hook){
	remoteproc*rproc=container_of(hook,remoteproc,handoff);
	remoteproc_state state;
	bool holds_resources=false;
	bool resume=false;
	int r;
	if((r=mutex_lock(&rproc->operation_lock))!=0)return r;
	rproc->handoff_resume=false;
	state=remoteproc_get_state(rproc);
	if(rproc->ops->holds_resources)
		holds_resources=rproc->ops->holds_resources(rproc);
	if(state==REMOTEPROC_OFFLINE){
		if(holds_resources)r=remoteproc_failed_handoff_locked(rproc);
		mutex_unlock(&rproc->operation_lock);
		return holds_resources?r:0;
	}
	if(state==REMOTEPROC_FAILED&&!rproc->resources_retained){
		r=remoteproc_failed_handoff_locked(rproc);
		mutex_unlock(&rproc->operation_lock);
		return r;
	}
	if(state!=REMOTEPROC_RUNNING&&state!=REMOTEPROC_CRASHED&&
	   state!=REMOTEPROC_STOPPING&&state!=REMOTEPROC_LOADING&&
	   !(state==REMOTEPROC_FAILED&&rproc->resources_retained)){
		mutex_unlock(&rproc->operation_lock);
		return 0;
	}
	resume=state==REMOTEPROC_RUNNING&&rproc->power==1U;
	rproc->handoff_resume=resume;
	r=remoteproc_shutdown_locked(rproc,true);
	if(r&&!rproc->resources_retained&&
		(state==REMOTEPROC_RUNNING||state==REMOTEPROC_CRASHED)&&
		remoteproc_get_state(rproc)==REMOTEPROC_STOPPING)
		remoteproc_set_result(rproc,state,r);
	if(!r){
		if((r=remoteproc_handoff_check_resources(rproc))!=0)
			rproc->handoff_resume=false;
		else dev_info(rproc->dev,"remote processor %s is offline for the handoff",rproc->name);
	}
	mutex_unlock(&rproc->operation_lock);
	return r;
}

static int remoteproc_handoff_online(device_handoff_offline*hook){
	remoteproc*rproc=container_of(hook,remoteproc,handoff);
	int r;
	if(!rproc->handoff_resume)return 0;
	if((r=remoteproc_shutdown(rproc))!=0){
		dev_error(
			rproc->dev,
			"remote processor %s failed handoff recovery stop: %s",
			rproc->name,strerror(r)
		);
		return r;
	}
	rproc->handoff_resume=false;
	return remoteproc_boot(rproc);
}

static bool remoteproc_firmware_available(remoteproc*rproc,bool storage){
#ifdef CONFIG_FULL_SELFTEST
	if(remoteproc_firmware_wait_hook)
		return remoteproc_firmware_wait_hook(rproc,storage,remoteproc_firmware_wait_hook_arg);
#else
	(void)rproc;
#endif
	return storage?firmware_storage_available():firmware_root_available();
}

static bool remoteproc_firmware_wait_available(bool storage,void*private){
	return remoteproc_firmware_available(private,storage);
}

static int remoteproc_wait_firmware(remoteproc*rproc,bool storage){
	if(remoteproc_firmware_available(rproc,storage))return 0;
	if(__atomic_load_n(&rproc->removing,__ATOMIC_ACQUIRE))return ECANCELED;
	return firmware_wait_cancelable(
		storage,&rproc->firmware_cancel,remoteproc_firmware_wait_available,rproc
	);
}

void remoteproc_autoboot_release(void){
	__atomic_store_n(&autoboot_released,true,__ATOMIC_RELEASE);
	wait_queue_wake_all(&autoboot_waitq);
}

static int remoteproc_autoboot(void*argument){
	remoteproc*rproc=argument;
	bool reported=false;
	device_trace_probe(rproc->dev,"remoteproc-wait-probe");
	int r=wait_event(
		&autoboot_waitq,
		__atomic_load_n(&autoboot_released,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&rproc->removing,__ATOMIC_ACQUIRE)
	);
	if(r||__atomic_load_n(&rproc->removing,__ATOMIC_ACQUIRE)){
		complete_all(&rproc->autoboot_done);
		return r;
	}
	device_trace_probe(rproc->dev,"remoteproc-wait-root");
	r=remoteproc_wait_firmware(rproc,false);
	if(!r)r=remoteproc_boot_attempt(rproc,&reported);
	if(r==EPROBE_DEFER&&!reported){
		device_trace_probe(rproc->dev,"remoteproc-wait-storage");
		r=remoteproc_wait_firmware(rproc,true);
		if(!r)r=remoteproc_boot_attempt(rproc,&reported);
	}
	if(!r)dev_info(rproc->dev,"remote processor %s is running",rproc->name);
	else if(r==EPROBE_DEFER&&!reported){
		r = ENODEV;
		remoteproc_set_result(rproc, REMOTEPROC_FAILED, r);
		if(mutex_lock(&rproc->operation_lock)==0){
			#ifdef CONFIG_FULL_SELFTEST
			if(remoteproc_autoboot_hook)
				remoteproc_autoboot_hook(rproc,remoteproc_autoboot_hook_arg);
			#endif
			const char*firmware=remoteproc_firmware_name(rproc);
			dev_error(
				rproc->dev,
				"remote processor %s firmware %s unavailable after storage probe",
				rproc->name,firmware
			);
			mutex_unlock(&rproc->operation_lock);
		}else dev_error(
			rproc->dev,
			"remote processor %s firmware unavailable after storage probe",
			rproc->name
		);
	} else if(!reported)
		dev_error(rproc->dev, "failed to boot remote processor %s: %s",
			  rproc->name, strerror(r));
	/* The last use of rproc: unregister may release it once this is complete. */
	complete_all(&rproc->autoboot_done);
	return r;
}

int remoteproc_register(remoteproc*rproc){
	task*worker=NULL;
	int r;
	if(unlikely(!rproc||!rproc->dev||!rproc->ops))return EINVAL;
	if(rproc->registered)return EEXIST;
	rproc->index=__atomic_fetch_add(&next_remoteproc_index,1,__ATOMIC_RELAXED);
	rproc->recovery_disabled=false;
	rproc->coredump=REMOTEPROC_COREDUMP_DISABLED;
	if((r=remoteproc_bus_register(rproc))!=0)return r;
	if((r=remoteproc_sysfs_register(rproc))!=0){
		remoteproc_bus_unregister(rproc);
		return r;
	}
	rproc->handoff=(device_handoff_offline){
		.name=rproc->name,
		.offline=remoteproc_handoff_offline,
		.online=remoteproc_handoff_online,
	};
	if((r=device_handoff_offline_register(&rproc->handoff))!=0){
		remoteproc_sysfs_unregister(rproc);
		remoteproc_bus_unregister(rproc);
		return r;
	}
	rproc->registered=true;
	__atomic_store_n(&rproc->removing,false,__ATOMIC_RELEASE);
	completion_reinit(&rproc->firmware_cancel);
	if(!rproc->auto_boot){publish(rproc);return 0;}
	completion_init(&rproc->autoboot_done,"remoteproc-autoboot");
	/* Detached, so a finished boot leaves no zombie behind. */
	worker=task_create_kernel_ex(rproc->name,remoteproc_autoboot,rproc,TASK_PRIORITY_DEFAULT,true);
	if(unlikely(!worker)){
		r=errno?:ENOMEM;
		goto fail;
	}
	rproc->autoboot_pending=true;
	if((r=task_start(worker))!=0){
		rproc->autoboot_pending=false;
		goto fail;
	}
	publish(rproc);
	return 0;
fail:
	if(worker)task_free(worker);
	rproc->registered=false;
	(void)device_handoff_offline_unregister(&rproc->handoff);
	remoteproc_sysfs_unregister(rproc);
	remoteproc_bus_unregister(rproc);
	return r;
}

int remoteproc_unregister(remoteproc*rproc){
	int r=0,join_result;
	if(unlikely(!rproc))return EINVAL;
	if((r=unpublish(rproc)))return r;
	__atomic_store_n(&rproc->removing,true,__ATOMIC_RELEASE);
	complete_all(&rproc->firmware_cancel);
	if((r=mutex_lock(&rproc->operation_lock))!=0){
		__atomic_store_n(&rproc->removing,false,__ATOMIC_RELEASE);
		publish(rproc);
		return r;
	}
	rproc->registered=false;
	mutex_unlock(&rproc->operation_lock);
	if(rproc->autoboot_pending){
		rproc->autoboot_pending=false;
		wait_queue_wake_all(&autoboot_waitq);
		wait_queue_wake_all(&autoboot_waitq);
		do{
			join_result=wait_for_completion(&rproc->autoboot_done);
		}while(join_result==EINTR);
		if(join_result)r=join_result;
	}
	if(remoteproc_get_state(rproc)==REMOTEPROC_RUNNING||
	   remoteproc_get_state(rproc)==REMOTEPROC_CRASHED||
	   remoteproc_get_state(rproc)==REMOTEPROC_STOPPING||
	   (remoteproc_get_state(rproc)==REMOTEPROC_FAILED&&rproc->resources_retained)){
		/* Temporarily publish the object so shutdown can serialize normally. */
		rproc->registered=true;
		join_result=remoteproc_shutdown(rproc);
		rproc->registered=false;
		if(join_result){
			if(!r)r=join_result;
		}
	}
	if(!r&&(join_result=device_handoff_offline_unregister(&rproc->handoff))!=0&&join_result!=ENOENT)r=join_result;
	if(!r){
		remoteproc_sysfs_unregister(rproc);
		remoteproc_bus_unregister(rproc);
		remoteproc_coredump_cleanup(rproc);
		free(rproc->firmware_override);
		rproc->firmware_override=NULL;
	}
	/* A failed subdevice stop leaves the remote processor published. */
	if(r)rproc->registered=true;
	if(r)dev_error(rproc->dev,
		"remoteproc %s unregister retained resources in state %s",
		rproc->name,remoteproc_state_name(remoteproc_get_state(rproc)));
	__atomic_store_n(&rproc->removing,false,__ATOMIC_RELEASE);
	if(r)publish(rproc);
	return r;
}

void remoteproc_report_crash(remoteproc*rproc,remoteproc_crash_type type){
	uintn_t flags;
	if(unlikely(!rproc))return;
	flags=spinlock_lock_irqsave(&rproc->state_lock);
	if(rproc->crash_count<UINT_MAX)rproc->crash_count++;
	rproc->last_crash=type;
	if (rproc->state == REMOTEPROC_RUNNING ||
		rproc->state == REMOTEPROC_LOADING) {
		rproc->state = REMOTEPROC_CRASHED;
		rproc->last_error = EIO;
	}
	spinlock_unlock_irqrestore(&rproc->state_lock,flags);
	dev_error(rproc->dev,"remote processor %s reported %s",rproc->name,remoteproc_crash_name(type));
}
