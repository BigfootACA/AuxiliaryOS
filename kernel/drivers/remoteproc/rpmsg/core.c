/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * RPMsg bus core, derived from Linux drivers/rpmsg/rpmsg_core.c.
 */

#define TAG "rpmsg"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/remoteproc/rpmsg.h>

static spinlock rpmsg_registry_lock=spinlock_initiator;
static rpmsg_device*rpmsg_devices;
static rpmsg_driver*rpmsg_drivers;

static bool rpmsg_name_valid(const char*name){
	return name&&name[0]&&strnlen(name,RPMSG_NAME_SIZE)<RPMSG_NAME_SIZE;
}

static bool rpmsg_name_matches(const rpmsg_driver*driver,const char*name){
	const rpmsg_device_id*id;
	if(!driver||!rpmsg_name_valid(name))return false;
	if(!driver->id_table)return driver->name&&strcmp(driver->name,name)==0;
	for(id=driver->id_table;id->name[0];id++)
		if(strncmp(id->name,name,RPMSG_NAME_SIZE)==0)return true;
	return false;
}

static bool rpmsg_of_matches(const rpmsg_driver*driver,const rpmsg_device*rpdev){
	const of_match*match;
	if(!driver||!driver->of||!rpdev||!rpdev->of)return false;
	for(match=driver->of;match->compatible;match++)
		if(of_is_compatible(rpdev->of,match->compatible))return true;
	return false;
}

static bool rpmsg_driver_matches(const rpmsg_driver*driver,const rpmsg_device*rpdev){
	return rpmsg_name_matches(driver,rpdev->id.name)||rpmsg_of_matches(driver,rpdev);
}

static rpmsg_driver*rpmsg_select_driver(rpmsg_device*rpdev){
	rpmsg_driver*driver;
	/* Name and id_table matching stay ahead of the OF-only fallback. */
	for(driver=rpmsg_drivers;driver;driver=driver->next)
		if(driver->registered&&rpmsg_name_matches(driver,rpdev->id.name))return driver;
	for(driver=rpmsg_drivers;driver;driver=driver->next)
		if(driver->registered&&rpmsg_of_matches(driver,rpdev))return driver;
	return NULL;
}

static void rpmsg_channel_from_device(const rpmsg_device*rpdev,rpmsg_channel_info*channel){
	memzero(channel,sizeof(*channel));
	strlcpy(channel->name,rpdev->id.name,sizeof(channel->name));
	channel->src=rpdev->src,channel->dst=rpdev->dst;
}

static void rpmsg_unbind_device(rpmsg_device*rpdev,rpmsg_driver*driver){
	if(rpdev->endpoint&&rpdev->endpoint->ops&&rpdev->endpoint->ops->quiesce)
		rpdev->endpoint->ops->quiesce(rpdev->endpoint);
	if(driver&&driver->remove)driver->remove(rpdev);
	if(rpdev->announce&&rpdev->ops&&rpdev->ops->announce_destroy)(void)rpdev->ops->announce_destroy(rpdev);
	if(rpdev->endpoint)rpmsg_destroy_ept(rpdev->endpoint);
	rpdev->endpoint=NULL;
	__atomic_store_n(&rpdev->driver_private,NULL,__ATOMIC_RELEASE);
	spinlock_lock(&rpmsg_registry_lock);
	if(rpdev->driver==driver)rpdev->driver=NULL;
	rpdev->binding=false;
	spinlock_unlock(&rpmsg_registry_lock);
}

rpmsg_endpoint*rpmsg_create_ept(rpmsg_device*rpdev,rpmsg_rx_callback callback,void*private,const rpmsg_channel_info*channel){
	if(unlikely(!rpdev||!rpdev->ops||!rpdev->ops->create_ept||!callback||!channel||!rpmsg_name_valid(channel->name))){
		SETERR(EINVAL);
		return NULL;
	}
	return rpdev->ops->create_ept(rpdev,callback,private,channel);
}

void rpmsg_destroy_ept(rpmsg_endpoint*endpoint){
	if(endpoint&&endpoint->ops&&endpoint->ops->destroy_ept)
		endpoint->ops->destroy_ept(endpoint);
}

int rpmsg_send(rpmsg_endpoint*endpoint,const void*data,size_t length){
	if(unlikely(!endpoint||(!data&&length)))return EINVAL;
	if(endpoint->ops&&endpoint->ops->send)
		return endpoint->ops->send(endpoint,data,length);
	return ENOTSUP;
}

int rpmsg_sendto(rpmsg_endpoint*endpoint,const void*data,size_t length,uint32_t destination){
	if(unlikely(!endpoint||(!data&&length)))return EINVAL;
	if(endpoint->ops&&endpoint->ops->sendto)
		return endpoint->ops->sendto(endpoint,data,length,destination);
	return ENOTSUP;
}

int rpmsg_trysend(rpmsg_endpoint*endpoint,const void*data,size_t length){
	if(unlikely(!endpoint||(!data&&length)))return EINVAL;
	if(endpoint->ops&&endpoint->ops->trysend)
		return endpoint->ops->trysend(endpoint,data,length);
	return ENOTSUP;
}

int rpmsg_trysendto(rpmsg_endpoint*endpoint,const void*data,size_t length,uint32_t destination){
	if(unlikely(!endpoint||(!data&&length)))return EINVAL;
	if(endpoint->ops&&endpoint->ops->trysendto)
		return endpoint->ops->trysendto(endpoint,data,length,destination);
	return ENOTSUP;
}

int rpmsg_set_flow_control(rpmsg_endpoint*endpoint,bool pause,uint32_t destination){
	if(unlikely(!endpoint))return EINVAL;
	if(endpoint->ops&&endpoint->ops->set_flow_control)
		return endpoint->ops->set_flow_control(endpoint,pause,destination);
	return ENOTSUP;
}

int rpmsg_get_mtu(rpmsg_endpoint*endpoint,size_t*mtu){
	if(unlikely(!endpoint||!mtu))return EINVAL;
	if(endpoint->ops&&endpoint->ops->get_mtu)
		return endpoint->ops->get_mtu(endpoint,mtu);
	return ENOTSUP;
}

static int rpmsg_finish_bind(rpmsg_device*rpdev,rpmsg_driver*driver){
	rpmsg_channel_info channel;
	rpmsg_endpoint*endpoint;
	bool stale;
	int r=0;
	rpmsg_channel_from_device(rpdev,&channel);
	endpoint=rpmsg_create_ept(rpdev,driver->callback,rpdev,&channel);
	if(!endpoint){
		r=errno?:ENOMEM;
		goto done;
	}
	rpdev->endpoint=endpoint;
	endpoint->rpdev=rpdev;
	endpoint->flow_callback=driver->flow_control;
	if(rpdev->announce&&rpdev->ops->announce_create&&(r=rpdev->ops->announce_create(rpdev))!=0)goto destroy;
	if(driver->probe&&(r=driver->probe(rpdev))!=0)goto unannounce;
done:
	spinlock_lock(&rpmsg_registry_lock);
	stale=!r&&(!rpdev->registered||rpdev->removing||!driver->registered);
	if(stale){
		spinlock_unlock(&rpmsg_registry_lock);
		rpmsg_unbind_device(rpdev,driver);
		return ENODEV;
	}
	if(r||!rpdev->registered||rpdev->removing||!driver->registered){
		if(!r)r=ENODEV;
		rpdev->driver=NULL;
		rpdev->last_failed_driver=driver;
	}
	rpdev->binding=false;
	spinlock_unlock(&rpmsg_registry_lock);
	return r;
unannounce:
	if(rpdev->announce&&rpdev->ops->announce_destroy)
		(void)rpdev->ops->announce_destroy(rpdev);
destroy:
	rpmsg_destroy_ept(endpoint);
	rpdev->endpoint=NULL;
	__atomic_store_n(&rpdev->driver_private,NULL,__ATOMIC_RELEASE);
	goto done;
}

static int rpmsg_bind_pending(rpmsg_driver*driver){
	int first=0,r;
	for(;;){
		rpmsg_device*rpdev=NULL;
		spinlock_lock(&rpmsg_registry_lock);
		if(!driver->registered){
			spinlock_unlock(&rpmsg_registry_lock);
			break;
		}
		for(rpdev=rpmsg_devices;rpdev;rpdev=rpdev->next){
			if(!rpdev->registered||rpdev->removing||rpdev->binding||rpdev->driver||rpdev->last_failed_driver==driver)continue;
			if(rpmsg_driver_matches(driver,rpdev))break;
		}
		if(rpdev)rpdev->driver=driver,rpdev->binding=true;
		spinlock_unlock(&rpmsg_registry_lock);
		if(!rpdev)break;
		r=rpmsg_finish_bind(rpdev,driver);
		if(r&&!first)first=r;
	}
	return first;
}

int rpmsg_driver_register(rpmsg_driver*driver){
	rpmsg_driver*entry;
	if(unlikely(!driver||!driver->name||!driver->name[0]||!driver->callback))
		return EINVAL;
	spinlock_lock(&rpmsg_registry_lock);
	for(entry=rpmsg_drivers;entry;entry=entry->next)
		if(entry==driver||strcmp(entry->name,driver->name)==0){
			spinlock_unlock(&rpmsg_registry_lock);
			return EEXIST;
		}
	driver->next=rpmsg_drivers,rpmsg_drivers=driver,driver->registered=true;
	spinlock_unlock(&rpmsg_registry_lock);
	(void)rpmsg_bind_pending(driver);
	return 0;
}

int rpmsg_driver_unregister(rpmsg_driver*driver){
	rpmsg_driver**at;
	if(unlikely(!driver))return EINVAL;
	spinlock_lock(&rpmsg_registry_lock);
	for(at=&rpmsg_drivers;*at&&*at!=driver;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&rpmsg_registry_lock);
		return ENOENT;
	}
	*at=driver->next,driver->next=NULL,driver->registered=false;
	spinlock_unlock(&rpmsg_registry_lock);
	for(;;){
		rpmsg_device*rpdev;
		spinlock_lock(&rpmsg_registry_lock);
		for(rpdev=rpmsg_devices;rpdev;rpdev=rpdev->next)
			if(rpdev->driver==driver&&!rpdev->binding){
				rpdev->binding=true;break;
			}
		spinlock_unlock(&rpmsg_registry_lock);
		if(!rpdev)break;
		rpmsg_unbind_device(rpdev,driver);
	}
	return 0;
}

static bool rpmsg_channel_matches(const rpmsg_device*rpdev,device*parent,const rpmsg_channel_info*channel){
	if(rpdev->parent!=parent||strncmp(rpdev->id.name,channel->name,RPMSG_NAME_SIZE)!=0)return false;
	if(channel->src!=RPMSG_ADDR_ANY&&channel->src!=rpdev->src)return false;
	if(channel->dst!=RPMSG_ADDR_ANY&&channel->dst!=rpdev->dst)return false;
	return true;
}

rpmsg_device*rpmsg_device_find(device*parent,const rpmsg_channel_info*channel){
	rpmsg_device*rpdev;
	if(unlikely(!channel||!rpmsg_name_valid(channel->name))){
		SETERR(EINVAL);
		return NULL;
	}
	spinlock_lock(&rpmsg_registry_lock);
	for(rpdev=rpmsg_devices;rpdev;rpdev=rpdev->next)
		if(rpdev->registered&&rpmsg_channel_matches(rpdev,parent,channel))break;
	spinlock_unlock(&rpmsg_registry_lock);
	if(!rpdev)SETERR(ENOENT);
	return rpdev;
}

int rpmsg_device_register(rpmsg_device*rpdev){
	rpmsg_device*entry;
	rpmsg_driver*driver=NULL;
	if(unlikely(!rpdev||!rpmsg_name_valid(rpdev->id.name)||!rpdev->ops||!rpdev->ops->create_ept))return EINVAL;
	spinlock_lock(&rpmsg_registry_lock);
	if(rpdev->registered){
		spinlock_unlock(&rpmsg_registry_lock);
		return EEXIST;
	}
	for(entry=rpmsg_devices;entry;entry=entry->next){
		bool duplicate=entry->registered&&entry->parent==rpdev->parent&&entry->src==rpdev->src&&entry->dst==rpdev->dst;
		if(duplicate)duplicate=strncmp(entry->id.name,rpdev->id.name,RPMSG_NAME_SIZE)==0;
		if(entry==rpdev||duplicate){
			spinlock_unlock(&rpmsg_registry_lock);
			return EEXIST;
		}
	}
	driver=rpmsg_select_driver(rpdev);
	rpdev->registered=true,rpdev->removing=false,rpdev->binding=driver!=NULL;
	rpdev->driver=driver,rpdev->last_failed_driver=NULL;
	rpdev->next=rpmsg_devices,rpmsg_devices=rpdev;
	spinlock_unlock(&rpmsg_registry_lock);
	if(driver){
		int r=rpmsg_finish_bind(rpdev,driver);
		if(r)dev_warn(rpdev->parent,"RPMsg channel %s probe failed: %s",rpdev->id.name,strerror(r));
	}
	return 0;
}

int rpmsg_device_unregister(rpmsg_device*rpdev){
	rpmsg_device**at;
	rpmsg_driver*driver;
	if(unlikely(!rpdev))return EINVAL;
	spinlock_lock(&rpmsg_registry_lock);
	if(rpdev->binding){
		spinlock_unlock(&rpmsg_registry_lock);
		return EBUSY;
	}
	for(at=&rpmsg_devices;*at&&*at!=rpdev;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&rpmsg_registry_lock);
		return ENOENT;
	}
	*at=rpdev->next,rpdev->next=NULL;
	rpdev->registered=false,rpdev->removing=true,rpdev->binding=true;
	driver=rpdev->driver;
	spinlock_unlock(&rpmsg_registry_lock);
	if(driver)rpmsg_unbind_device(rpdev,driver);
	else{
		spinlock_lock(&rpmsg_registry_lock);
		rpdev->binding=false;
		spinlock_unlock(&rpmsg_registry_lock);
	}
	rpdev->removing=false;
	return 0;
}
