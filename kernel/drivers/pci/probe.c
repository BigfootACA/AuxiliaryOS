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
#include<kernel/log.h>
#include<kernel/pci.h>
#include"pci-internal.h"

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

static pci_dev*setup_function(pci_bus*bus,uint8_t devfn,uint16_t vendor){
	uint32_t value;
	pci_dev*dev;
	if(unlikely(!(dev=zalloc(sizeof(*dev)))))return NULL;
	dev->bus=bus,dev->devfn=devfn,dev->vendor=vendor;
	dev->irq=-1,dev->legacy_irq=-1;
	snprintf(dev->name,sizeof(dev->name),"%04x:%02x:%02x.%u",
		bus->domain->number,bus->number,PCI_SLOT(devfn),PCI_FUNC(devfn));
	if(pci_read_config_dword(dev,PCI_VENDOR_ID,&value)!=0)goto fail;
	dev->device=value>>16;
	if(pci_read_config_dword(dev,PCI_CLASS_REVISION,&value)!=0)goto fail;
	dev->revision=value&0xff,dev->class=value>>8;
	if(pci_read_config_byte(dev,PCI_HEADER_TYPE,&dev->header_type)!=0)goto fail;
	dev->header_type&=PCI_HEADER_TYPE_MASK;
	if(dev->header_type==PCI_HEADER_TYPE_NORMAL&&
		pci_read_config_dword(dev,0x2c,&value)==0){
		dev->subsystem_vendor=value&0xffff;
		dev->subsystem_device=value>>16;
	}
	dev->pcie_cap=pci_find_capability(dev,PCI_CAP_ID_EXP);
	dev->cfg_size=bus->domain->host->cfg_size?:
		(dev->pcie_cap?PCI_CFG_SPACE_EXP_SIZE:PCI_CFG_SPACE_SIZE);
	if(pci_probe_bars(dev)!=0)goto fail;
	dev->legacy_irq=pci_of_map_irq(dev);
	dev->irq=dev->legacy_irq;
	add_to_bus(bus,dev);
	pci_publish_device(dev);
	bus->domain->host->device_count++;
	log_info("%s: [%04x:%04x] class %06x%s%s",dev->name,
		dev->vendor,dev->device,dev->class,
		dev->pcie_cap?" PCIe":"",
		dev->legacy_irq>=0?" INTx":"");
	return dev;
	fail:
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
	if(secondary<=dev->bus->number||secondary>host->bus_end||
		bus_used(host,secondary)){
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
	if((dev->class>>8)==PCI_CLASS_BRIDGE_PCI&&
		dev->header_type==PCI_HEADER_TYPE_BRIDGE)
		scan_bridge(dev,highest);
	if(pci_read_config_byte(dev,PCI_HEADER_TYPE,&header)!=0||
		!(header&PCI_HEADER_TYPE_MULTI))return 0;
	for(unsigned fn=1;fn<8;fn++){
		devfn=PCI_DEVFN(slot,fn);
		if(!read_vendor(bus,devfn,&vendor))continue;
		if(!(dev=setup_function(bus,devfn,vendor)))RET(ENOMEM);
		if((dev->class>>8)==PCI_CLASS_BRIDGE_PCI&&
			dev->header_type==PCI_HEADER_TYPE_BRIDGE){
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

void pci_scan_cleanup(pci_host_bridge*host){
	pci_bus*bus,*next_bus;
	if(unlikely(!host))return;
	for(bus=host->domain.buses;bus;bus=next_bus){
		pci_dev*dev,*next_dev;
		next_bus=bus->next;
		for(dev=bus->devices;dev;dev=next_dev){
			next_dev=dev->next;
			pci_unpublish_device(dev);
			free(dev);
		}
		free(bus);
	}
	host->domain.buses=NULL,host->root_bus=NULL,host->device_count=0;
	memzero(host->bus_used,sizeof(host->bus_used));
}

int pci_scan_host(pci_host_bridge*host){
	uint8_t highest;
	if(unlikely(!host))RET(EINVAL);
	pci_scan_cleanup(host);
	host->next_bus=host->bus_start==255?255:host->bus_start+1;
	host->root_bus=new_bus(host,NULL,NULL,host->bus_start);
	if(unlikely(!host->root_bus))return errno?:ENOMEM;
	highest=host->bus_start;
	return scan_bus(host->root_bus,&highest);
}
