/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Generic Open Firmware PCI ECAM host bridge
 */

#define TAG "pci-ecam"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/pci.h>

struct pci_ecam{
	pci_host_bridge host;
	uint8_t*base;
	uint64_t size;
};

static int ecam_address(
	pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned where,
	unsigned size,void**address
){
	struct pci_ecam*ecam=host->sysdata;
	uint64_t offset;
	if(unlikely(!ecam||!address||bus<host->bus_start||bus>host->bus_end))RET(EINVAL);
	offset=((uint64_t)(bus-host->bus_start)<<20)|((uint64_t)devfn<<12)|where;
	if(unlikely(offset>ecam->size||size>ecam->size-offset))RET(EFAULT);
	*address=ecam->base+offset;
	return 0;
}

static int ecam_read(
	pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t*value
){
	void*address=NULL;
	CHKRET(ecam_address(host,bus,devfn,where,size,&address));
	switch(size){
		case 1:*value=mmio_read8(address);break;
		case 2:*value=mmio_read16(address);break;
		case 4:*value=mmio_read32(address);break;
		default:RET(EINVAL);
	}
	return 0;
}

static int ecam_write(
	pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t value
){
	void*address=NULL;
	CHKRET(ecam_address(host,bus,devfn,where,size,&address));
	switch(size){
		case 1:mmio_write8(address,value);break;
		case 2:mmio_write16(address,value);break;
		case 4:mmio_write32(address,value);break;
		default:RET(EINVAL);
	}
	return 0;
}

static bool apply_cells(const fdt32_t*c,unsigned count,uint64_t*value){
	uint64_t v=0;
	if(count>2)return false;
	for(unsigned i=0;i<count;i++)v=(v<<32)|fdt32_to_cpu(c[i]);
	*value=v;
	return true;
}

static int map_ecam_resource(device*dev,fdt tree,int node){
	const fdt32_t*p;
	device_mem*mem;
	uint64_t base,size;
	int parent,len,ac,sc;
	parent=fdt_parent_offset(tree,node);
	if(parent<0)RET(EINVAL);
	ac=fdt_get_address_cells(tree,parent);
	sc=fdt_get_size_cells(tree,parent);
	if(ac<1||ac>2||sc<1||sc>2)RET(ENOTSUP);
	p=fdt_getprop(tree,node,"reg",&len);
	if(!p||len<(ac+sc)*4)RET(EINVAL);
	if(!apply_cells(p,ac,&base)||!apply_cells(p+ac,sc,&size)||!size)
		RET(EINVAL);
	if(base>UINTN_MAX||size>UINTN_MAX||base>UINTN_MAX-size)RET(EOVERFLOW);
	if(unlikely(!(mem=device_mem_add_locked(dev,(uintptr_t)base,(uintn_t)size))))
		return errno?:ENOMEM;
	return 0;
}

static int parse_ranges(struct pci_ecam*ecam,fdt tree,int node){
	const fdt32_t*p;
	int parent,len,pac,sc;
	unsigned cells;
	p=fdt_getprop(tree,node,"ranges",&len);
	if(!p||len<=0)RET(EINVAL);
	parent=fdt_parent_offset(tree,node);
	pac=parent<0?2:fdt_get_address_cells(tree,parent);
	sc=fdt_get_size_cells(tree,node);
	if(pac<1||pac>2||sc<1||sc>2)RET(ENOTSUP);
	cells=3+pac+sc;
	if(len%(cells*4))RET(EINVAL);
	while(len>0){
		struct pci_window*w;
		uint32_t type=fdt32_to_cpu(p[0])&0x03000000;
		uint64_t bus,cpu,size;
		if(ecam->host.window_count>=PCI_MAX_WINDOWS)RET(E2BIG);
		if(!apply_cells(p+1,2,&bus)||!apply_cells(p+3,pac,&cpu)||
			!apply_cells(p+3+pac,sc,&size)||!size)RET(EINVAL);
		w=&ecam->host.windows[ecam->host.window_count++];
		w->bus_start=bus,w->cpu_start=cpu,w->size=size;
		if(type==0x01000000)w->flags=PCI_RESOURCE_IO;
		else if(type==0x02000000)w->flags=PCI_RESOURCE_MEM;
		else if(type==0x03000000)
			w->flags=PCI_RESOURCE_MEM|PCI_RESOURCE_PREFETCH;
		else RET(EINVAL);
		p+=cells,len-=cells*4;
	}
	return 0;
}

static int pci_ecam_probe(device*dev){
	struct pci_ecam*ecam;
	fdt tree;
	const fdt32_t*p;
	uint32_t domain=0;
	uint64_t buses;
	int len;
	if(unlikely(!dev||!dev->data))RET(EINVAL);
	ecam=dev->data,tree=of_node_get_fdt(&dev->of);
	if(unlikely(!tree))RET(ENODEV);
	if(!dev->res)CHKRET(map_ecam_resource(dev,tree,dev->of.node));
	ecam->base=(uint8_t*)(uintptr_t)dev->res->base;
	ecam->size=dev->res->length;
	if(!ecam->base||ecam->size<(1U<<20))RET(EINVAL);
	p=fdt_getprop(tree,dev->of.node,"bus-range",&len);
	if(p&&len==8)buses=((uint64_t)fdt32_to_cpu(p[0])<<32)|fdt32_to_cpu(p[1]);
	else buses=0xff;
	ecam->host.bus_start=buses>>32,ecam->host.bus_end=buses;
	if(ecam->host.bus_start>ecam->host.bus_end)RET(EINVAL);
	if((uint64_t)(ecam->host.bus_end-ecam->host.bus_start+1)>(ecam->size>>20))
		ecam->host.bus_end=ecam->host.bus_start+(ecam->size>>20)-1;
	p=fdt_getprop(tree,dev->of.node,"linux,pci-domain",&len);
	if(p&&len==4)domain=fdt32_to_cpu(*p);
	if(domain>UINT16_MAX)RET(ERANGE);
	ecam->host.dev=dev,ecam->host.sysdata=ecam;
	ecam->host.domain.number=domain;
	ecam->host.ops.read=ecam_read,ecam->host.ops.write=ecam_write;
	ecam->host.of_fdt=tree,ecam->host.of_node=dev->of.node;
	CHKRET(parse_ranges(ecam,tree,dev->of.node));
	CHKRET(pci_register_host_bridge(&ecam->host));
	dev_info(dev,"PCI ECAM domain %u, buses %u-%u",domain,
		ecam->host.bus_start,ecam->host.bus_end);
	return 0;
}

static of_match pci_ecam_of_match[]={{"pci-host-ecam-generic",NULL},{NULL,NULL}};

static driver pci_ecam_driver={
	.id        = "pci-ecam",
	.name      = "Generic PCI ECAM host bridge",
	.type      = DRIVER_BUS,
	.data_size = sizeof(struct pci_ecam),
	.probe     = pci_ecam_probe,
	.of        = pci_ecam_of_match,
	.features  = {.mmio=true},
};

REGISTER_DRIVER(pci_ecam_driver);
