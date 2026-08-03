/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * PCI host, device and driver registration
 */

#define TAG "pci"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/log.h>
#include<kernel/spinlock.h>
#include<kernel/pci.h>
#include"pci-internal.h"

static pci_host_bridge*hosts;
static pci_driver*drivers;
static pci_dev*devices;
static spinlock pci_lock=spinlock_initiator;

static bool id_end(const struct pci_device_id*id){
	return !id->vendor&&!id->device&&!id->subvendor&&!id->subdevice&&
		!id->class&&!id->class_mask&&!id->driver_data;
}

const struct pci_device_id*pci_match_id(
	const struct pci_device_id*ids,const pci_dev*dev
){
	if(unlikely(!ids||!dev))return NULL;
	for(;!id_end(ids);ids++){
		if(ids->vendor!=PCI_ANY_ID&&ids->vendor!=dev->vendor)continue;
		if(ids->device!=PCI_ANY_ID&&ids->device!=dev->device)continue;
		if(ids->subvendor!=PCI_ANY_ID&&
			ids->subvendor!=dev->subsystem_vendor)continue;
		if(ids->subdevice!=PCI_ANY_ID&&
			ids->subdevice!=dev->subsystem_device)continue;
		if((dev->class&ids->class_mask)!=(ids->class&ids->class_mask))continue;
		return ids;
	}
	return NULL;
}

void pci_publish_device(pci_dev*dev){
	spinlock_lock(&pci_lock);
	dev->global_next=devices;
	devices=dev;
	spinlock_unlock(&pci_lock);
}

void pci_unpublish_device(pci_dev*dev){
	pci_dev**at;
	if(unlikely(!dev))return;
	spinlock_lock(&pci_lock);
	for(at=&devices;*at;at=&(*at)->global_next)if(*at==dev){
		*at=dev->global_next;
		break;
	}
	dev->global_next=NULL;
	spinlock_unlock(&pci_lock);
}

pci_dev*pci_get_device(uint16_t vendor,uint16_t device,pci_dev*from){
	pci_dev*dev;
	spinlock_lock(&pci_lock);
	dev=from?from->global_next:devices;
	for(;dev;dev=dev->global_next){
		if(vendor!=PCI_ANY_ID&&vendor!=dev->vendor)continue;
		if(device!=PCI_ANY_ID&&device!=dev->device)continue;
		break;
	}
	spinlock_unlock(&pci_lock);
	return dev;
}

void pci_bind_device(pci_dev*dev){
	pci_driver*drv;
	const struct pci_device_id*id;
	int r;
	if(unlikely(!dev||dev->driver))return;
	for(drv=drivers;drv;drv=drv->next){
		if(!(id=pci_match_id(drv->id_table,dev)))continue;
		dev->driver=drv,dev->id=id;
		if(drv->probe&&(r=drv->probe(dev,id))!=0){
			if(r==ENODEV)
				log_debug("%s: probe declined by %s",dev->name,drv->name);
			else log_warn("%s: probe by %s failed: %s",dev->name,
				drv->name,strerror(r));
			dev->driver=NULL,dev->id=NULL;
			continue;
		}
		log_info("%s: bound to %s",dev->name,drv->name);
		return;
	}
}

void pci_bind_all(pci_driver*only){
	pci_dev*dev;
	for(dev=devices;dev;dev=dev->global_next){
		if(dev->driver)continue;
		if(!only)pci_bind_device(dev);
		else{
			const struct pci_device_id*id=pci_match_id(only->id_table,dev);
			if(!id)continue;
			dev->driver=only,dev->id=id;
			if(only->probe&&only->probe(dev,id)!=0)
				dev->driver=NULL,dev->id=NULL;
		}
	}
}

int pci_register_driver(pci_driver*driver){
	pci_driver*d;
	if(unlikely(!driver||!driver->name||!driver->id_table))RET(EINVAL);
	spinlock_lock(&pci_lock);
	for(d=drivers;d;d=d->next)if(d==driver||strcmp(d->name,driver->name)==0){
		spinlock_unlock(&pci_lock);
		RET(EEXIST);
	}
	driver->next=drivers,drivers=driver;
	spinlock_unlock(&pci_lock);
	pci_bind_all(driver);
	return 0;
}

void pci_unregister_driver(pci_driver*driver){
	pci_driver**at;
	pci_dev*dev;
	if(unlikely(!driver))return;
	for(dev=devices;dev;dev=dev->global_next)if(dev->driver==driver){
		if(driver->remove)driver->remove(dev);
		dev->driver=NULL,dev->id=NULL;
	}
	spinlock_lock(&pci_lock);
	for(at=&drivers;*at;at=&(*at)->next)if(*at==driver){
		*at=driver->next;
		break;
	}
	driver->next=NULL;
	spinlock_unlock(&pci_lock);
}

static void unlink_host(pci_host_bridge*host){
	pci_host_bridge*at,*prev=NULL;
	spinlock_lock(&pci_lock);
	for(at=hosts;at;at=at->domain.next?at->domain.next->host:NULL){
		if(at!=host){prev=at;continue;}
		if(prev)prev->domain.next=host->domain.next;
		else hosts=host->domain.next?host->domain.next->host:NULL;
		break;
	}
	host->domain.next=NULL;
	spinlock_unlock(&pci_lock);
}

int pci_register_host_bridge(pci_host_bridge*host){
	pci_host_bridge*h;
	int r;
	if(unlikely(!host||!host->ops.read||!host->ops.write||
		host->bus_start>host->bus_end))RET(EINVAL);
	host->domain.host=host;
	spinlock_lock(&pci_lock);
	for(h=hosts;h;h=h->domain.next?h->domain.next->host:NULL)
		if(h->domain.number==host->domain.number){
			spinlock_unlock(&pci_lock);
			RET(EEXIST);
		}
	host->domain.next=hosts?&hosts->domain:NULL;
	hosts=host;
	spinlock_unlock(&pci_lock);
	if(unlikely((r=pci_scan_host(host))!=0)){
		pci_scan_cleanup(host);
		unlink_host(host);
		return r;
	}
	if((r=pci_assign_resources(host))!=0)
		log_warn("domain %u has unassigned resources: %s",
			host->domain.number,strerror(r));
	pci_program_bridges(host);
	pci_bind_all(NULL);
	log_info("PCI domain %u: buses %u-%u, %u functions",
		host->domain.number,host->bus_start,host->bus_end,
		host->device_count);
	return 0;
}

void pci_set_drvdata(pci_dev*dev,void*data){if(dev)dev->driver_data=data;}
void*pci_get_drvdata(const pci_dev*dev){return dev?dev->driver_data:NULL;}
