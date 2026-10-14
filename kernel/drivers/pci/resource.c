/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * PCI BAR probing, assignment and enable helpers
 */

#define TAG "pci-resource"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/pci/pci.h>
#include"pci-internal.h"

static int probe_one_bar(pci_dev*dev,unsigned bar,unsigned*consumed){
	uint32_t orig,mask,orig_hi=0,mask_hi=0,attr;
	uint64_t base,size,bits;
	unsigned where=PCI_BASE_ADDRESS_0+bar*4;
	struct pci_resource*res=&dev->resource[bar];
	int r;
	*consumed=1;
	CHKRET(pci_read_config_dword(dev,where,&orig));
	CHKRET(pci_write_config_dword(dev,where,0xffffffff));
	if((r=pci_read_config_dword(dev,where,&mask))!=0){
		pci_write_config_dword(dev,where,orig);
		return r;
	}
	CHKRET(pci_write_config_dword(dev,where,orig));
	if(mask==0||mask==0xffffffff)return 0;
	attr=orig?orig:mask;
	if(attr&1){
		uint32_t m=mask&~3U;
		if(!m)return 0;
		size=(uint32_t)(~m)+1U;
		base=orig&~3U;
		res->flags=PCI_RESOURCE_IO;
	}else{
		bool is64=((attr>>1)&3)==2;
		if(is64){
			if(bar+1>=PCI_NUM_BARS)return 0;
			CHKRET(pci_read_config_dword(dev,where+4,&orig_hi));
			CHKRET(pci_write_config_dword(dev,where+4,0xffffffff));
			if((r=pci_read_config_dword(dev,where+4,&mask_hi))!=0){
				pci_write_config_dword(dev,where+4,orig_hi);
				return r;
			}
			CHKRET(pci_write_config_dword(dev,where+4,orig_hi));
			*consumed=2;
			bits=((uint64_t)mask_hi<<32)|(mask&~0xfU);
			if(!bits)return 0;
			size=~bits+1;
			base=((uint64_t)orig_hi<<32)|(orig&~0xfU);
		}else{
			uint32_t m=mask&~0xfU;
			if(!m)return 0;
			size=(uint32_t)(~m)+1U;
			base=orig&~0xfU;
			if(base>UINT32_MAX-size+1)base=0;
		}
		res->flags=PCI_RESOURCE_MEM;
		if(attr&BIT(3))res->flags|=PCI_RESOURCE_PREFETCH;
		if(is64)res->flags|=PCI_RESOURCE_MEM64;
	}
	if(!size||(size&(size-1)))return 0;
	res->bus_addr=base,res->size=size,res->assigned=base!=0;
	return 0;
}

static void probe_rom(pci_dev*dev,unsigned where){
	uint32_t orig=0,mask=0,m;
	struct pci_resource*res=&dev->resource[PCI_ROM_RESOURCE];
	if(pci_read_config_dword(dev,where,&orig)!=0)return;
	if(pci_write_config_dword(dev,where,0xfffffffe)!=0)return;
	if(pci_read_config_dword(dev,where,&mask)!=0)return;
	pci_write_config_dword(dev,where,orig);
	m=mask&~0x7ffU;
	if(!m||m==0xfffff800)return;
	res->size=(uint32_t)(~m)+1U;
	res->bus_addr=orig&~0x7ffU;
	res->flags=PCI_RESOURCE_MEM|PCI_RESOURCE_ROM;
	res->assigned=res->bus_addr!=0;
}

int pci_probe_bars(pci_dev*dev){
	uint16_t command;
	unsigned count,i,used;
	if(unlikely(!dev))RET(EINVAL);
	if(dev->header_type==PCI_HEADER_TYPE_NORMAL)count=6;
	else if(dev->header_type==PCI_HEADER_TYPE_BRIDGE)count=2;
	else return 0;
	CHKRET(pci_read_config_word(dev,PCI_COMMAND,&command));
	pci_write_config_word(dev,PCI_COMMAND,command&~(PCI_COMMAND_IO|PCI_COMMAND_MEMORY));
	for(i=0;i<count;i+=used){
		int r;
		used=1;
		if((r=probe_one_bar(dev,i,&used))!=0){
			pci_write_config_word(dev,PCI_COMMAND,command);
			return r;
		}
	}
	probe_rom(dev,dev->header_type==PCI_HEADER_TYPE_BRIDGE?0x38:0x30);
	pci_write_config_word(dev,PCI_COMMAND,command);
	return 0;
}

static bool window_type(const struct pci_window*w,const struct pci_resource*r){
	if(!!(w->flags&PCI_RESOURCE_IO)!=!!(r->flags&PCI_RESOURCE_IO))return false;
	if((r->flags&PCI_RESOURCE_PREFETCH)&&!(w->flags&PCI_RESOURCE_PREFETCH))return false;
	return true;
}

static bool window_fits(
	const struct pci_window*w,const struct pci_resource*res,bool assigned
){
	uint64_t candidate;
	bool outside=assigned&&(res->bus_addr<w->bus_start||res->size>w->size||res->bus_addr-w->bus_start>w->size-res->size);
	bool exceeds_32=assigned&&(res->bus_addr>UINT32_MAX||res->size>UINT32_MAX||res->bus_addr>UINT32_MAX-res->size+1);
	if(outside)return false;
	if(!(res->flags&(PCI_RESOURCE_IO|PCI_RESOURCE_MEM64))&&exceeds_32)return false;
	if(!assigned){
		if(!res->size||res->size>w->size)return false;
		candidate=round_up(w->next,res->size);
		if(candidate<w->bus_start||candidate-w->bus_start>w->size-res->size)return false;
		if(
			!(res->flags&(PCI_RESOURCE_IO|PCI_RESOURCE_MEM64))&&
			(candidate>UINT32_MAX||candidate>UINT32_MAX-res->size+1)
		)return false;
	}
	return true;
}

static struct pci_window*find_window(
	pci_host_bridge*host,const struct pci_resource*res,bool assigned
){
	struct pci_window*fallback=NULL;
	for(unsigned i=0;i<host->window_count;i++){
		struct pci_window*w=&host->windows[i];
		if(!!(w->flags&PCI_RESOURCE_IO)!=!!(res->flags&PCI_RESOURCE_IO))continue;
		if(!!(res->flags&PCI_RESOURCE_PREFETCH)!=!!(w->flags&PCI_RESOURCE_PREFETCH)){
			if(window_fits(w,res,assigned))fallback=w;
			continue;
		}
		if(!window_type(w,res)||!window_fits(w,res,assigned))continue;
		return w;
	}
	return fallback;
}

static bool overlaps(
	pci_host_bridge*host,const struct pci_resource*self,uint64_t base,uint64_t size
){
	pci_bus*bus;
	pci_dev*dev;
	for(bus=host->domain.buses;bus;bus=bus->next)
		for(dev=bus->devices;dev;dev=dev->next)
			for(unsigned i=0;i<PCI_NUM_RESOURCES;i++){
				struct pci_resource*r=&dev->resource[i];
				if(r==self||!r->assigned||!r->size)continue;
				if(!!(r->flags&PCI_RESOURCE_IO)!=!!(self->flags&PCI_RESOURCE_IO))continue;
				if(base<r->bus_addr+r->size&&r->bus_addr<base+size)return true;
			}
	return false;
}

static int map_resource(struct pci_resource*res,struct pci_window*w){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	res->cpu_addr=w->cpu_start+(res->bus_addr-w->bus_start);
	if(res->cpu_addr>UINTN_MAX||res->size>SIZE_MAX)RET(EOVERFLOW);
	res->virt=(void*)mm_map_kernel_phy_mem(
		(uintn_t)res->cpu_addr,(size_t)res->size,MEM_MMIO,flags
	);
	if(unlikely(!res->virt))RET(ENOMEM);
	return 0;
}

static int write_bar(pci_dev*dev,unsigned bar){
	struct pci_resource*r=&dev->resource[bar];
	unsigned where;
	uint32_t low;
	if(bar==PCI_ROM_RESOURCE){
		where=dev->header_type==PCI_HEADER_TYPE_BRIDGE?0x38:0x30;
		return pci_write_config_dword(dev,where,(uint32_t)r->bus_addr);
	}
	where=PCI_BASE_ADDRESS_0+bar*4;
	if(r->flags&PCI_RESOURCE_IO)low=(uint32_t)r->bus_addr|1;
	else{
		low=(uint32_t)r->bus_addr;
		if(r->flags&PCI_RESOURCE_MEM64)low|=4;
		if(r->flags&PCI_RESOURCE_PREFETCH)low|=8;
	}
	CHKRET(pci_write_config_dword(dev,where,low));
	if(r->flags&PCI_RESOURCE_MEM64)
		CHKRET(pci_write_config_dword(dev,where+4,r->bus_addr>>32));
	return 0;
}

static int assign_one(pci_host_bridge*host,pci_dev*dev,unsigned bar){
	struct pci_resource*r=&dev->resource[bar];
	struct pci_window*w;
	uint64_t candidate;
	if(!r->size)return 0;
	w=find_window(host,r,r->assigned);
	if(unlikely(!w))RET(ENOSPC);
	if(r->assigned)return map_resource(r,w);
	candidate=round_up(w->next,r->size);
	while(candidate>=w->bus_start&&candidate-w->bus_start<=w->size-r->size&&overlaps(host,r,candidate,r->size))candidate+=r->size;
	if(
		candidate<w->bus_start||r->size>w->size||candidate-w->bus_start>w->size-r->size||
		(!(r->flags&(PCI_RESOURCE_IO|PCI_RESOURCE_MEM64))&&(candidate>UINT32_MAX||candidate>UINT32_MAX-r->size+1))
	)RET(ENOSPC);
	r->bus_addr=candidate,r->assigned=true,w->next=candidate+r->size;
	if(write_bar(dev,bar)!=0){
		r->bus_addr=0,r->assigned=false,w->next=candidate;
		return errno?:EIO;
	}
	if(map_resource(r,w)!=0){
		r->bus_addr=0;
		write_bar(dev,bar);
		r->cpu_addr=0,r->virt=NULL,r->assigned=false;
		w->next=candidate;
		return errno?:ENOMEM;
	}
	return 0;
}

int pci_assign_resources(pci_host_bridge*host){
	pci_bus*bus;
	pci_dev*dev;
	int r,ret=0;
	if(unlikely(!host))RET(EINVAL);
	for(unsigned i=0;i<host->window_count;i++)
		host->windows[i].next=host->windows[i].bus_start;
	for(bus=host->domain.buses;bus;bus=bus->next)
		for(dev=bus->devices;dev;dev=dev->next)
			for(unsigned i=0;i<PCI_NUM_RESOURCES;i++)if(
				(r=assign_one(host,dev,i))!=0
				){
					if(!ret)ret=r;
					log_warn(
						"%s BAR%u (%llu bytes) unassigned: %s",
						dev->name,i,(unsigned long long)dev->resource[i].size,strerror(r)
					);
			}
	return ret;
}

static int pci_enable_upstream(pci_dev *dev)
{
	pci_dev *bridge = dev->bus ? dev->bus->self : NULL;
	uint16_t command;

	if (!bridge)
		return 0;
	CHKRET(pci_enable_device(bridge));
	CHKRET(pci_read_config_word(bridge, PCI_COMMAND, &command));
	if (command & PCI_COMMAND_MASTER)
		return 0;
	CHKRET(pci_write_config_word(bridge, PCI_COMMAND,
				     command | PCI_COMMAND_MASTER));
	CHKRET(pci_read_config_word(bridge, PCI_COMMAND, &command));
	return command & PCI_COMMAND_MASTER ? 0 : EIO;
}

int pci_enable_device(pci_dev*dev){
	uint16_t command,enable=0;
	if(unlikely(!dev))RET(EINVAL);
	if(unlikely(dev->removed))RET(ENODEV);
	for(unsigned i=0;i<PCI_NUM_RESOURCES;i++){
		struct pci_resource*r=&dev->resource[i];
		if(r->size&&!r->assigned)RET(ENOSPC);
		if(!r->size)continue;
		enable|=(r->flags&PCI_RESOURCE_IO)?PCI_COMMAND_IO:PCI_COMMAND_MEMORY;
	}
	CHKRET(pci_enable_upstream(dev));
	CHKRET(pci_read_config_word(dev,PCI_COMMAND,&command));
	if ((command & enable) == enable)
		return 0;
	return pci_write_config_word(dev,PCI_COMMAND,command|enable);
}

void pci_disable_device(pci_dev*dev){
	uint16_t command;
	if(dev&&pci_read_config_word(dev,PCI_COMMAND,&command)==0)
		pci_write_config_word(dev,PCI_COMMAND,command&~(PCI_COMMAND_IO|PCI_COMMAND_MEMORY));
}

static void command_bit(pci_dev*dev,uint16_t bit,bool set){
	uint16_t command;
	if(dev&&pci_read_config_word(dev,PCI_COMMAND,&command)==0)
		pci_write_config_word(dev,PCI_COMMAND,set?command|bit:command&~bit);
}

void pci_set_master(pci_dev*dev){
	command_bit(dev,PCI_COMMAND_MASTER,true);
}
void pci_clear_master(pci_dev*dev){
	command_bit(dev,PCI_COMMAND_MASTER,false);
}
void*pci_iomap(pci_dev*dev,unsigned bar){
	if(!dev||dev->removed||bar>=PCI_NUM_RESOURCES)return NULL;
	return dev->resource[bar].virt;
}
uint64_t pci_resource_start(const pci_dev*dev,unsigned bar){
	return dev&&!dev->removed&&bar<PCI_NUM_RESOURCES?
		dev->resource[bar].cpu_addr:0;
}
uint64_t pci_resource_len(const pci_dev*dev,unsigned bar){
	return dev&&!dev->removed&&bar<PCI_NUM_RESOURCES?
		dev->resource[bar].size:0;
}
