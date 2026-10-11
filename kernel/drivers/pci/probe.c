/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * PCI bus and function enumeration
 */

#define TAG "pci-probe"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/iommu.h>
#include<kernel/pci/pci.h>
#include"pci-internal.h"
#include<kernel/core/device-handoff.h>

static pci_bus*pci_retired_hierarchies;
static spinlock pci_retired_lock=spinlock_initiator;

static bool bus_used(pci_host_bridge*host,unsigned number){
	return !!(host->bus_used[number>>3]&BIT(number&7));
}

static void mark_bus(pci_host_bridge*host,unsigned number){
	host->bus_used[number>>3]|=BIT(number&7);
}

static int next_bus_number(pci_host_bridge*host){
	unsigned n;
	for(n=host->next_bus;n<=host->bus_end;n++)if(!bus_used(host,n)){
		host->next_bus=n==255?255:n+1;
		return n;
	}
	RET(ENOSPC);
}

static pci_bus*new_bus(
	pci_host_bridge*host,pci_bus*parent,pci_dev*self,uint8_t number
){
	pci_bus*bus;
	if(unlikely(bus_used(host,number)))EPRET(EEXIST);
	if(unlikely(!(bus=zalloc(sizeof(*bus)))))EPRET(ENOMEM);
	bus->domain=&host->domain;
	bus->parent=parent,bus->self=self;
	bus->number=number,bus->primary=parent?parent->number:number;
	bus->subordinate=number;
	bus->next=host->domain.buses;
	host->domain.buses=bus;
	mark_bus(host,number);
	return bus;
}

static bool read_vendor(pci_bus*bus,uint8_t devfn,uint16_t*vendor){
	uint32_t value=0xffffffff;
	if(pci_bus_read_config(bus,devfn,PCI_VENDOR_ID,4,&value)!=0)return false;
	*vendor=value&0xffff;
	return *vendor!=0xffff&&*vendor!=0;
}

static void add_to_bus(pci_bus*bus,pci_dev*dev){
	pci_dev**at;
	for(at=&bus->devices;*at;at=&(*at)->next);
	*at=dev;
}

static int endpoint_device_init(pci_dev*pdev){
	device*endpoint;
	device*parent;
	if(unlikely(!pdev||!pdev->bus||!pdev->bus->domain||!pdev->bus->domain->host))RET(EINVAL);
	if(unlikely(!(endpoint=zalloc(sizeof(*endpoint)))))RET(ENOMEM);
	parent=pdev->bus->domain->host->dev;
	spinlock_init(&endpoint->lock);
	spinlock_init(&endpoint->tx_lock);
	strlcpy(endpoint->id,pdev->name,sizeof(endpoint->id));
	endpoint->parent=parent;
	endpoint->status=DEVICE_STARTED;
	endpoint->data=pdev;
	endpoint->dma_requester_id=((uint32_t)pdev->bus->number<<8)|pdev->devfn;
	endpoint->dma_requester_valid=true;
	if(parent)endpoint->of=parent->of;
	pdev->dev=endpoint;
	return 0;
}

static pci_dev*setup_function(pci_bus*bus,uint8_t devfn,uint16_t vendor){
	uint32_t value;
	pci_dev*dev;
	if(unlikely(!(dev=zalloc(sizeof(*dev)))))return NULL;
	dev->bus=bus,dev->devfn=devfn,dev->vendor=vendor;
	dev->irq=-1,dev->legacy_irq=-1;
	snprintf(dev->name,sizeof(dev->name),"%04x:%02x:%02x.%u",bus->domain->number,bus->number,PCI_SLOT(devfn),PCI_FUNC(devfn));
	if(pci_read_config_dword(dev,PCI_VENDOR_ID,&value)!=0)goto fail;
	dev->device=value>>16;
	if(pci_read_config_dword(dev,PCI_CLASS_REVISION,&value)!=0)goto fail;
	dev->revision=value&0xff,dev->class=value>>8;
	if(pci_read_config_byte(dev,PCI_HEADER_TYPE,&dev->header_type)!=0)goto fail;
	dev->header_type&=PCI_HEADER_TYPE_MASK;
	if(dev->header_type==PCI_HEADER_TYPE_NORMAL&&pci_read_config_dword(dev,0x2c,&value)==0){
		dev->subsystem_vendor=value&0xffff;
		dev->subsystem_device=value>>16;
	}
	dev->pcie_cap=pci_find_capability(dev,PCI_CAP_ID_EXP);
	dev->cfg_size=bus->domain->host->cfg_size?:
		(dev->pcie_cap?PCI_CFG_SPACE_EXP_SIZE:PCI_CFG_SPACE_SIZE);
	if(pci_probe_bars(dev)!=0)goto fail;
	dev->legacy_irq=pci_of_map_irq(dev);
	dev->irq=dev->legacy_irq;
	if(endpoint_device_init(dev)!=0)goto fail;
	add_to_bus(bus,dev);
	pci_publish_device(dev);
	bus->domain->host->device_count++;
	log_info(
		"%s: [%04x:%04x] class %06x%s%s",
		dev->name,dev->vendor,dev->device,dev->class,dev->pcie_cap?" PCIe":"",dev->legacy_irq>=0?" INTx":""
	);
	return dev;
	fail:
	free(dev->dev);
	free(dev);
	return NULL;
}

static int scan_bus(pci_bus*bus,uint8_t*highest);

static int scan_bridge(pci_dev*dev,uint8_t*highest){
	uint32_t value;
	int number,r;
	uint8_t secondary;
	pci_host_bridge*host=dev->bus->domain->host;
	if(pci_read_config_dword(dev,PCI_PRIMARY_BUS,&value)!=0)RET(EIO);
	secondary=(value>>8)&0xff;
	if(secondary<=dev->bus->number||secondary>host->bus_end||bus_used(host,secondary)){
		if((number=next_bus_number(host))<0)return errno?:ENOSPC;
		secondary=number;
	}
	value=(value&0xff000000)|dev->bus->number|(secondary<<8)|(0xff<<16);
	CHKRET(pci_write_config_dword(dev,PCI_PRIMARY_BUS,value));
	pci_bus*child=new_bus(host,dev->bus,dev,secondary);
	if(unlikely(!child))return errno?:ENOMEM;
	if(secondary>*highest)*highest=secondary;
	r=scan_bus(child,highest);
	child->subordinate=*highest;
	value=(value&0xff00ffff)|((uint32_t)*highest<<16);
	pci_write_config_dword(dev,PCI_PRIMARY_BUS,value);
	return r;
}

static int scan_slot(pci_bus*bus,unsigned slot,uint8_t*highest){
	uint8_t header=0;
	uint16_t vendor;
	pci_dev*dev;
	uint8_t devfn=PCI_DEVFN(slot,0);
	if(!read_vendor(bus,devfn,&vendor))return 0;
	if(!(dev=setup_function(bus,devfn,vendor)))RET(ENOMEM);
	if((dev->class>>8)==PCI_CLASS_BRIDGE_PCI&&dev->header_type==PCI_HEADER_TYPE_BRIDGE)
		scan_bridge(dev,highest);
	if(pci_read_config_byte(dev,PCI_HEADER_TYPE,&header)!=0||!(header&PCI_HEADER_TYPE_MULTI))return 0;
	for(unsigned fn=1;fn<8;fn++){
		devfn=PCI_DEVFN(slot,fn);
		if(!read_vendor(bus,devfn,&vendor))continue;
		if(!(dev=setup_function(bus,devfn,vendor)))RET(ENOMEM);
		if((dev->class>>8)==PCI_CLASS_BRIDGE_PCI&&dev->header_type==PCI_HEADER_TYPE_BRIDGE){
			int r=scan_bridge(dev,highest);
			if(r)return r;
		}
	}
	return 0;
}

static int scan_bus(pci_bus*bus,uint8_t*highest){
	int r,ret=0;
	for(unsigned slot=0;slot<32;slot++)
		if((r=scan_slot(bus,slot,highest))!=0&&!ret)ret=r;
	if(*highest>bus->subordinate)bus->subordinate=*highest;
	return ret;
}

static int pci_scan_cleanup_impl(pci_host_bridge*host){
	pci_bus*bus,*root;
	int r,rollback=0;
	if(unlikely(!host))return EINVAL;
	root=host->root_bus;
	if(host->domain.buses&&!root)return EFAULT;
	/* Do not partially dismantle a hierarchy.  Every bound endpoint must first
	* prove that remove cannot leave live DMA behind. */
	for(bus=host->domain.buses;bus;bus=bus->next)
		for(pci_dev*dev=bus->devices;dev;dev=dev->next)
			if((r=pci_quiesce_bound_device(dev))!=0)return r;
	for(bus=host->domain.buses;bus;bus=bus->next)
		for(pci_dev*dev=bus->devices;dev;dev=dev->next){
			if(dev->dev&&dma_device_has_mappings(dev->dev))return EBUSY;
		}
	for(bus=host->domain.buses;bus;bus=bus->next)
		for(pci_dev*dev=bus->devices;dev;dev=dev->next){
			dev->cleanup_iommu_attached=dev->dev&&
				iommu_device_is_attached(dev->dev);
		}
	/* Detach every endpoint before the first successful remove callback.  A
	* refusal therefore leaves all driver bindings and endpoint allocations
	* available for a later retry. */
	for(bus=host->domain.buses;bus;bus=bus->next)
		for(pci_dev*dev=bus->devices;dev;dev=dev->next)
			if(dev->cleanup_iommu_attached&&(r=iommu_detach_device(dev->dev))!=0)goto reattach;
	for(bus=host->domain.buses;bus;bus=bus->next)
		for(pci_dev*dev=bus->devices;dev;dev=dev->next)
			dev->cleanup_iommu_attached=false;
	for(bus=host->domain.buses;bus;bus=bus->next){
		pci_dev*dev;
		for(dev=bus->devices;dev;dev=dev->next){
			pci_release_bound_device(dev);
			pci_free_irq_vectors(dev);
			pci_clear_master(dev);
			pci_disable_device(dev);
			dev->removed=true;
			dev->driver_data=NULL;
			dev->irq=dev->legacy_irq=-1;
			memzero(dev->resource,sizeof(dev->resource));
			pci_unpublish_device(dev);
			if(dev->dev){
				dev->dev->parent=NULL;
				dev->dev->status=DEVICE_STOPPED;
			}
		}
	}
	/* pci_get_device() exposes uncounted pointers. Keep a disconnected
	* hierarchy as a tombstone so an in-flight reader cannot observe freed or
	* subsequently reused host-controller memory. */
	if(root){
		root->retired_domain.number=host->domain.number;
		root->retired_domain.buses=host->domain.buses;
		for(bus=root->retired_domain.buses;bus;bus=bus->next)
			bus->domain=&root->retired_domain;
		spinlock_lock(&pci_retired_lock);
		root->retired_next=pci_retired_hierarchies;
		pci_retired_hierarchies=root;
		spinlock_unlock(&pci_retired_lock);
	}
	host->domain.buses=NULL,host->root_bus=NULL,host->device_count=0;
	memzero(host->bus_used,sizeof(host->bus_used));
	return 0;
	reattach:
	for(bus=host->domain.buses;bus;bus=bus->next)
		for(pci_dev*dev=bus->devices;dev;dev=dev->next){
			int restore;
			if(dev->cleanup_iommu_attached&&dev->dev&&!iommu_device_is_attached(dev->dev)&&(restore=iommu_attach_device(dev->dev))!=0){
				if(!rollback)rollback=restore;
				log_error("%s: failed to restore endpoint IOMMU attachment: %s",dev->name,strerror(restore));
			}
			dev->cleanup_iommu_attached=false;
		}
	return rollback?:r;
}

int pci_scan_cleanup(pci_host_bridge*host){
	int error=device_handoff_mutation_begin();
	if(error)return error;
	error=pci_scan_cleanup_impl(host);
	device_handoff_mutation_end();
	return error;
}

static int pci_scan_host_impl(pci_host_bridge*host){
	uint8_t highest;
	int r;
	if(unlikely(!host))RET(EINVAL);
	if((r=pci_scan_cleanup(host))!=0)return r;
	host->next_bus=host->bus_start==255?255:host->bus_start+1;
	host->root_bus=new_bus(host,NULL,NULL,host->bus_start);
	if(unlikely(!host->root_bus))return errno?:ENOMEM;
	highest=host->bus_start;
	return scan_bus(host->root_bus,&highest);
}

int pci_scan_host(pci_host_bridge*host){
	int error=device_handoff_mutation_begin();
	if(error)return error;
	error=pci_scan_host_impl(host);
	device_handoff_mutation_end();
	return error;
}
