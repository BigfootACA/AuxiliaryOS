/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Generic Open Firmware PCI CAM/ECAM host bridge
 */

#define TAG "pci-host-generic"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/firmware/acpi-input.h>
#include<kernel/pci/pci.h>

struct pci_config_mode{
	const char*name;
	unsigned bus_shift;
	unsigned config_size;
};

struct pci_ecam{
	pci_host_bridge host;
	const struct pci_config_mode*mode;
	uint8_t*base;
	uint64_t size;
	bool host_registered;
	bool acpi;
};

static const struct pci_config_mode pci_cam_mode={
	.name="CAM",
	.bus_shift=16,
	.config_size=PCI_CFG_SPACE_SIZE,
};

static const struct pci_config_mode pci_ecam_mode={
	.name="ECAM",
	.bus_shift=20,
	.config_size=PCI_CFG_SPACE_EXP_SIZE,
};

static int ecam_address(
	pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned where,
	unsigned size,void**address
){
	struct pci_ecam*ecam=host->sysdata;
	uint64_t offset;
	if(unlikely(!ecam||!ecam->mode||!address||bus<host->bus_start||bus>host->bus_end))RET(EINVAL);
	if(unlikely((size!=1&&size!=2&&size!=4)||(where&(size-1))||where>=ecam->mode->config_size||size>ecam->mode->config_size-where))RET(EINVAL);
	offset=((uint64_t)(bus-host->bus_start)<<ecam->mode->bus_shift)|
		((uint64_t)devfn<<(ecam->mode->bus_shift-8))|where;
	if(unlikely(offset>ecam->size||size>ecam->size-offset))RET(EFAULT);
	*address=(void*)((uintptr_t)ecam->base+(uintptr_t)offset);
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

static int ecam_map_irq(pci_dev*dev){
	uint8_t pin;
	unsigned irq;
	if(!dev||!dev->bus||!dev->bus->domain||!dev->bus->domain->host||
		!dev->bus->domain->host->dev||!dev->bus->domain->host->dev->acpi)return -1;
	if(pci_read_config_byte(dev,PCI_INTERRUPT_PIN,&pin)||pin<1||pin>4)return -1;
	uint32_t address=((uint32_t)PCI_SLOT(dev->devfn)<<16)|PCI_FUNC(dev->devfn);
	if(acpi_pci_route_irq(dev->bus->domain->host->dev->acpi,
		address,pin-1,&irq))return -1;
	return (int)irq;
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
		if(!apply_cells(p+1,2,&bus)||!apply_cells(p+3,pac,&cpu)||!apply_cells(p+3+pac,sc,&size)||!size)RET(EINVAL);
		w=&ecam->host.windows[ecam->host.window_count++];
		w->bus_start=bus,w->cpu_start=cpu,w->size=size;
		if(type==0x01000000)w->flags=PCI_RESOURCE_IO;
		else if(type==0x02000000)w->flags=PCI_RESOURCE_MEM;
		else if (type == 0x03000000)
			w->flags = PCI_RESOURCE_MEM;
		else RET(EINVAL);
		if ((w->flags & PCI_RESOURCE_MEM) && (fdt32_to_cpu(p[0]) & BIT(30)))
			w->flags |= PCI_RESOURCE_PREFETCH;
		p+=cells,len-=cells*4;
	}
	return 0;
}

static int pci_ecam_probe(device*dev){
	struct pci_ecam*ecam;
	fdt tree;
	const fdt32_t*p;
	uint32_t domain=0;
	uint64_t bus_count;
	unsigned bus_start=0,bus_end=255;
	int len;
	if(unlikely(!dev||!dev->data))RET(EINVAL);
	ecam=dev->data;
	memzero(ecam,sizeof(*ecam));
	if(dev->acpi){
		uint16_t segment;
		uint8_t bus_start,bus_end;
		uint64_t base;
		device_mem*ecam_mem;
		unsigned index=0;
		int error;
		do{
			error=acpi_pci_mcfg_get(index++,&base,&segment,&bus_start,&bus_end);
		}while(!error&&segment!=(uint16_t)dev->acpi->uid);
		if(error||segment!=(uint16_t)dev->acpi->uid)RET(ENODEV);
		ecam->mode=&pci_ecam_mode;
		ecam->size=((uint64_t)bus_end-bus_start+1)<<ecam->mode->bus_shift;
		if(!ecam->size||base>UINTPTR_MAX||ecam->size>UINTN_MAX||
			base>UINTPTR_MAX-ecam->size)RET(EOVERFLOW);
		if(!(ecam_mem=device_mem_add(dev,(uintptr_t)base,(uintn_t)ecam->size)))
			RET(errno?:ENOMEM);
		ecam->base=(uint8_t*)(uintptr_t)ecam_mem->base;
		ecam->acpi=true;
		ecam->host.bus_start=bus_start;
		ecam->host.bus_end=bus_end;
		ecam->host.dev=dev,ecam->host.sysdata=ecam;
		ecam->host.cfg_size=ecam->mode->config_size;
		ecam->host.ecam=ecam_mem->real;
		ecam->host.domain.number=segment;
		ecam->host.ops.read=ecam_read,ecam->host.ops.write=ecam_write;
		ecam->host.ops.map_irq=ecam_map_irq;
		ecam->host.of_fdt=NULL,ecam->host.of_node=-1;
		for(unsigned i=0;i<dev->acpi->resource_count;i++){
			const struct acpi_input_resource*resource=&dev->acpi->resource[i];
			struct pci_window*w;
			uint64_t cpu;
			if(resource->kind!=ACPI_INPUT_RESOURCE_IO&&
				resource->kind!=ACPI_INPUT_RESOURCE_MEMORY)continue;
			if(resource->base>UINT64_MAX-resource->translation)RET(EOVERFLOW);
			cpu=resource->base+resource->translation;
			if(ecam->host.window_count==PCI_MAX_WINDOWS)RET(E2BIG);
			w=&ecam->host.windows[ecam->host.window_count++];
			w->bus_start=resource->base;
			w->cpu_start=cpu,w->size=resource->length;
			w->flags=resource->kind==ACPI_INPUT_RESOURCE_IO?
				PCI_RESOURCE_IO:PCI_RESOURCE_MEM;
			dev_debug(dev,"PCI window %s bus 0x%"FMT_H64" cpu 0x%"FMT_H64"+0x%"FMT_H64,
				resource->kind==ACPI_INPUT_RESOURCE_IO?"I/O":"memory",
				resource->base,cpu,resource->length);
		}
		CHKRET(pci_register_host_bridge(&ecam->host));
		ecam->host_registered=true;
		dev_info(dev,"PCI ECAM domain %u, buses %u-%u",segment,bus_start,bus_end);
		return 0;
	}
	tree=of_node_get_fdt(&dev->of);
	if(unlikely(!tree))RET(ENODEV);
	ecam->mode=dev->of.match?dev->of.match->data:NULL;
	if(unlikely(!ecam->mode||ecam->mode->bus_shift<8||!ecam->mode->config_size))RET(EINVAL);
	if(!dev->res)CHKRET(map_ecam_resource(dev,tree,dev->of.node));
	ecam->base=(uint8_t*)(uintptr_t)dev->res->base;
	ecam->size=dev->res->length;
	if(!ecam->base||ecam->size<(1ULL<<ecam->mode->bus_shift))RET(EINVAL);
	p=fdt_getprop(tree,dev->of.node,"bus-range",&len);
	if(p){
		if(len!=8)RET(EINVAL);
		bus_start=fdt32_to_cpu(p[0]),bus_end=fdt32_to_cpu(p[1]);
		if(bus_start>255||bus_end>255||bus_start>bus_end)RET(EINVAL);
	}
	bus_count=ecam->size>>ecam->mode->bus_shift;
	if(!bus_count)RET(EINVAL);
	if(bus_count>(uint64_t)(256-bus_start))bus_count=256-bus_start;
	if(bus_end>=bus_start+bus_count)bus_end=bus_start+(unsigned)bus_count-1;
	ecam->host.bus_start=(uint8_t)bus_start;
	ecam->host.bus_end=(uint8_t)bus_end;
	p=fdt_getprop(tree,dev->of.node,"linux,pci-domain",&len);
	if(p&&len==4)domain=fdt32_to_cpu(*p);
	if(domain>UINT16_MAX)RET(ERANGE);
	ecam->host.dev=dev,ecam->host.sysdata=ecam;
	ecam->host.cfg_size=ecam->mode->config_size;
	if(ecam->mode==&pci_ecam_mode)ecam->host.ecam=dev->res->real;
	ecam->host.domain.number=domain;
	ecam->host.ops.read=ecam_read,ecam->host.ops.write=ecam_write;
	ecam->host.of_fdt=tree,ecam->host.of_node=dev->of.node;
	CHKRET(parse_ranges(ecam,tree,dev->of.node));
	CHKRET(pci_register_host_bridge(&ecam->host));
	ecam->host_registered=true;
	dev_info(dev,"PCI %s domain %u, buses %u-%u",ecam->mode->name,domain,ecam->host.bus_start,ecam->host.bus_end);
	return 0;
}

static int pci_ecam_remove(device*dev){
	struct pci_ecam*ecam;
	int r;
	if(unlikely(!dev||!(ecam=dev->data)))return EINVAL;
	if(!ecam->host_registered)return 0;
	if((r=pci_unregister_host_bridge(&ecam->host))!=0)return r;
	ecam->host_registered=false;
	return 0;
}

#endif
static of_match pci_ecam_of_match[]={
	OF_MATCH("pci-host-cam-generic",(void*)&pci_cam_mode),
	OF_MATCH("pci-host-ecam-generic",(void*)&pci_ecam_mode),
	{NULL,NULL},
};

static const acpi_device_id pci_ecam_acpi_match[]={
	{"PNP0A03",NULL},
	{"PNP0A08",NULL},
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(pci_ecam_acpi,pci_ecam_of_match,false);
#else
extern const struct driver_acpi_ops pci_ecam_acpi;

static driver pci_ecam_driver={
	.acpi      = &pci_ecam_acpi,
	.id        = "pci-ecam",
	.name      = "Generic PCI CAM/ECAM host bridge",
	.type      = DRIVER_BUS,
	.data_size = sizeof(struct pci_ecam),
	.probe     = pci_ecam_probe,
	.remove    = pci_ecam_remove,
	.of        = pci_ecam_of_match,
	.acpi_ids  = pci_ecam_acpi_match,
	.features  = {.mmio=true},
};

REGISTER_DRIVER(pci_ecam_driver);
#endif
