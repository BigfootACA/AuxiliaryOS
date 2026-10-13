/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * PCI-to-PCI bridge forwarding-window setup
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<kernel/pci/pci.h>
#include"pci-internal.h"

struct bridge_limit{
	uint64_t min;
	uint64_t max;
	bool valid;
};

struct bridge_ranges{
	struct bridge_limit io;
	struct bridge_limit mem;
	struct bridge_limit pref;
};

static pci_bus*bridge_child(pci_dev*bridge){
	pci_bus*bus;
	for(bus=bridge->bus->domain->buses;bus;bus=bus->next)
		if(bus->self==bridge)return bus;
	return NULL;
}

static void add_limit(struct bridge_limit*l,uint64_t start,uint64_t size){
	uint64_t end=start+size-1;
	if(!l->valid)l->min=start,l->max=end,l->valid=true;
	else l->min=MIN(l->min,start),l->max=MAX(l->max,end);
}

static void collect_bus(pci_bus*bus,struct bridge_ranges*ranges){
	pci_dev*dev;
	for(dev=bus->devices;dev;dev=dev->next){
		for(unsigned i=0;i<PCI_NUM_RESOURCES;i++){
			struct pci_resource*r=&dev->resource[i];
			if(!r->assigned||!r->size)continue;
			if(r->flags&PCI_RESOURCE_IO)
				add_limit(&ranges->io,r->bus_addr,r->size);
			else if(r->flags&PCI_RESOURCE_PREFETCH)
				add_limit(&ranges->pref,r->bus_addr,r->size);
			else add_limit(&ranges->mem,r->bus_addr,r->size);
		}
		pci_bus*child=bridge_child(dev);
		if(child)collect_bus(child,ranges);
	}
}

static void program_io(pci_dev*dev,const struct bridge_limit*l){
	uint64_t base,end;
	if(!l->valid){
		pci_write_config_word(dev,0x1c,0x01f1);
		pci_write_config_word(dev,0x30,0xffff);
		pci_write_config_word(dev,0x32,0);
		return;
	}
	base=round_down(l->min,0x1000);
	end=round_up(l->max+1,0x1000)-1;
	pci_write_config_byte(dev,0x1c,((base>>8)&0xf0)|1);
	pci_write_config_byte(dev,0x1d,((end>>8)&0xf0)|1);
	pci_write_config_word(dev,0x30,base>>16);
	pci_write_config_word(dev,0x32,end>>16);
}

static void program_mem(pci_dev*dev,const struct bridge_limit*l){
	uint64_t base,end;
	if(!l->valid){
		pci_write_config_word(dev,0x20,0xfff0);
		pci_write_config_word(dev,0x22,0);
		return;
	}
	base=round_down(l->min,0x100000);
	end=round_up(l->max+1,0x100000)-1;
	pci_write_config_word(dev,0x20,(base>>16)&0xfff0);
	pci_write_config_word(dev,0x22,(end>>16)&0xfff0);
}

static void program_pref(pci_dev*dev,const struct bridge_limit*l){
	uint64_t base,end;
	if(!l->valid){
		pci_write_config_word(dev,0x24,0xfff1);
		pci_write_config_word(dev,0x26,0x0001);
		pci_write_config_dword(dev,0x28,0xffffffff);
		pci_write_config_dword(dev,0x2c,0);
		return;
	}
	base=round_down(l->min,0x100000);
	end=round_up(l->max+1,0x100000)-1;
	pci_write_config_word(dev,0x24,((base>>16)&0xfff0)|1);
	pci_write_config_word(dev,0x26,((end>>16)&0xfff0)|1);
	pci_write_config_dword(dev,0x28,base>>32);
	pci_write_config_dword(dev,0x2c,end>>32);
}

static void program_bridge(pci_dev*dev){
	uint16_t command;
	pci_bus*child=bridge_child(dev);
	struct bridge_ranges ranges={0};
	if(!child)return;
	for(pci_dev*d=child->devices;d;d=d->next)if(bridge_child(d))
		program_bridge(d);
	collect_bus(child,&ranges);
	program_io(dev,&ranges.io);
	program_mem(dev,&ranges.mem);
	program_pref(dev,&ranges.pref);
	if(pci_read_config_word(dev,PCI_COMMAND,&command)!=0)return;
	command&=~(PCI_COMMAND_IO|PCI_COMMAND_MEMORY);
	if(ranges.io.valid)command|=PCI_COMMAND_IO;
	if(ranges.mem.valid||ranges.pref.valid)command|=PCI_COMMAND_MEMORY;
	pci_write_config_word(dev,PCI_COMMAND,command);
}

void pci_program_bridges(pci_host_bridge*host){
	pci_dev*dev;
	if(unlikely(!host||!host->root_bus))return;
	for(dev=host->root_bus->devices;dev;dev=dev->next)
		if(bridge_child(dev))program_bridge(dev);
}
