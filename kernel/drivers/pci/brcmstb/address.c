/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Broadcom BCM2711 STB PCIe ranges, configuration space, and windows.
 */

#include "brcmstb-pcie.h"
#include<kernel/core/of.h>

static bool brcmstb_apply_cells(const fdt32_t*c,unsigned count,uint64_t*value){
	uint64_t result=0;
	if(!c||!value||count>2)return false;
	for(unsigned i=0;i<count;i++)result=(result<<32)|fdt32_to_cpu(c[i]);
	*value=result;
	return true;
}

static uint64_t brcmstb_roundup_power_of_two(uint64_t value){
	uint64_t result=1;
	if(!value)return 0;
	while(result<value){
		if(result>=BIT(63))return 0;
		result<<=1;
	}
	return result;
}

static unsigned brcmstb_log2_power_of_two(uint64_t value){
	unsigned result=0;
	while(value>1){
		value>>=1;
		result++;
	}
	return result;
}

unsigned brcmstb_encode_inbound_size(uint64_t size){
	unsigned shift;
	if(!size||(size&(size-1)))return 0;
	shift=brcmstb_log2_power_of_two(size);
	if(shift>=12&&shift<=15)return shift-12+0x1c;
	if(shift>=16&&shift<=36)return shift-15;
	return 0;
}

int brcmstb_parse_bus_and_domain(brcmstb_pcie*pcie,fdt tree,int node){
	const fdt32_t*property;
	uint32_t domain=0;
	uint32_t bus_start=0;
	uint32_t bus_end=UINT8_MAX;
	int length;
	property=fdt_getprop(tree,node,"bus-range",&length);
	if(property){
		if(length!=8)return EINVAL;
		bus_start=fdt32_to_cpu(property[0]);
		bus_end=fdt32_to_cpu(property[1]);
	}
	if(bus_start>UINT8_MAX||bus_end>UINT8_MAX)return ERANGE;
	pcie->host.bus_start=(uint8_t)bus_start;
	pcie->host.bus_end=(uint8_t)bus_end;
	if(pcie->host.bus_start>pcie->host.bus_end)return EINVAL;
	property=fdt_getprop(tree,node,"linux,pci-domain",&length);
	if(property){
		if(length!=4)return EINVAL;
		domain=fdt32_to_cpu(*property);
	}
	if(domain>UINT16_MAX)return ERANGE;
	pcie->host.domain.number=(uint16_t)domain;
	return 0;
}

int brcmstb_parse_ranges(brcmstb_pcie*pcie,fdt tree,int node){
	const fdt32_t*property;
	int parent;
	int length;
	int parent_address_cells;
	int size_cells;
	int address_cells;
	unsigned cells;
	parent=of_parent_offset(tree,node);
	if(parent<0)return EINVAL;
	address_cells=fdt_get_address_cells(tree,node);
	parent_address_cells=fdt_get_address_cells(tree,parent);
	size_cells=fdt_get_size_cells(tree,node);
	if(address_cells!=3||parent_address_cells<1||parent_address_cells>2||size_cells<1||size_cells>2)return ENOTSUP;
	property=fdt_getprop(tree,node,"ranges",&length);
	if(!property||length<=0)return EINVAL;
	cells=(unsigned)(address_cells+parent_address_cells+size_cells);
	if(length%(int)(cells*4U))return EINVAL;
	while(length>0){
		struct pci_window*window;
		uint32_t type=fdt32_to_cpu(property[0])&0x03000000U;
		uint64_t bus;
		uint64_t cpu;
		uint64_t size;
		if(pcie->host.window_count>=PCI_MAX_WINDOWS)return E2BIG;
		if(
			!brcmstb_apply_cells(property+1,2,&bus)||
			!brcmstb_apply_cells(property+address_cells,(unsigned)parent_address_cells,&cpu)||
			!brcmstb_apply_cells(property+address_cells+parent_address_cells,(unsigned)size_cells,&size)||!size
		)return EINVAL;
		window=&pcie->host.windows[pcie->host.window_count++];
		window->bus_start=bus;
		window->cpu_start=cpu;
		window->size=size;
		if(type==0x01000000U)window->flags=PCI_RESOURCE_IO;
		else if(type==0x02000000U)window->flags=PCI_RESOURCE_MEM;
		else if(type==0x03000000U)window->flags=PCI_RESOURCE_MEM|PCI_RESOURCE_PREFETCH;
		else return EINVAL;
		property+=cells;
		length-=(int)(cells*4U);
	}
	return 0;
}

int brcmstb_parse_dma_ranges(brcmstb_pcie*pcie,fdt tree,int node){
	const fdt32_t*property;
	uint64_t lowest=UINT64_MAX;
	uint64_t total=0;
	uint64_t first_cpu=0;
	int parent;
	int length;
	int parent_address_cells;
	int size_cells;
	int address_cells;
	unsigned cells;
	unsigned count=0;
	parent=of_parent_offset(tree,node);
	if(parent<0)return EINVAL;
	address_cells=fdt_get_address_cells(tree,node);
	parent_address_cells=fdt_get_address_cells(tree,parent);
	size_cells=fdt_get_size_cells(tree,node);
	if(address_cells!=3||parent_address_cells<1||parent_address_cells>2||size_cells<1||size_cells>2)return ENOTSUP;
	property=fdt_getprop(tree,node,"dma-ranges",&length);
	if(!property||length<=0)return EINVAL;
	cells=(unsigned)(address_cells+parent_address_cells+size_cells);
	if(length%(int)(cells*4U))return EINVAL;
	while(length>0){
		uint64_t bus;
		uint64_t cpu;
		uint64_t size;
		if(
			!brcmstb_apply_cells(property+1,2,&bus)||
			!brcmstb_apply_cells(property+address_cells,(unsigned)parent_address_cells,&cpu)||
			!brcmstb_apply_cells(property+address_cells+parent_address_cells,(unsigned)size_cells,&size)||!size
		)return EINVAL;
		if(total>UINT64_MAX-size)return EOVERFLOW;
		if(!count||bus<lowest){
			lowest=bus;
			first_cpu=cpu;
		}
		total+=size;
		count++;
		property+=cells;
		length-=(int)(cells*4U);
	}
	pcie->dma_bus_start=lowest;
	pcie->dma_cpu_start=first_cpu;
	pcie->dma_size=total;
	return 0;
}

bool brcmstb_link_up(brcmstb_pcie*pcie){
	uint32_t value=mmio_read32(pcie->base+PCIE_MISC_PCIE_STATUS);
	return (value&(PCIE_STATUS_PHYLINKUP|PCIE_STATUS_DL_ACTIVE))==(PCIE_STATUS_PHYLINKUP|PCIE_STATUS_DL_ACTIVE);
}

int brcmstb_config_address(brcmstb_pcie*pcie,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,void**address){
	uint64_t offset;
	if(bus<pcie->host.bus_start||bus>pcie->host.bus_end||where>=4096||size>4096-where||(size!=1&&size!=2&&size!=4)||(where&(size-1)))return EINVAL;
	if(bus==pcie->host.bus_start){
		if(devfn)return ENODEV;
		offset=where;
	}else{
		if(!brcmstb_link_up(pcie))return ENODEV;
		offset=((uint64_t)bus<<20)|((uint64_t)devfn<<12);
		mmio_write32(pcie->base+PCIE_EXT_CFG_INDEX,(uint32_t)offset);
		offset=PCIE_EXT_CFG_DATA+where;
	}
	if(offset>pcie->mmio_size||size>pcie->mmio_size-offset)return EFAULT;
	*address=pcie->base+offset;
	return 0;
}

int brcmstb_config_read(
	pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t*value
){
	brcmstb_pcie*pcie=host->sysdata;
	uintn_t flags;
	void*address=NULL;
	int r;
	if(!pcie||!value)return EINVAL;
	*value=UINT32_MAX;
	flags=spinlock_lock_irqsave(&pcie->config_lock);
	r=brcmstb_config_address(pcie,bus,devfn,where,size,&address);
	if(!r)switch(size){
		case 1:*value=mmio_read8(address);break;
		case 2:*value=mmio_read16(address);break;
		case 4:*value=mmio_read32(address);break;
	}
	spinlock_unlock_irqrestore(&pcie->config_lock,flags);
	return r;
}

int brcmstb_config_write(
	pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t value
){
	brcmstb_pcie*pcie=host->sysdata;
	uintn_t flags;
	void*address=NULL;
	int r;
	if(!pcie)return EINVAL;
	flags=spinlock_lock_irqsave(&pcie->config_lock);
	r=brcmstb_config_address(pcie,bus,devfn,where,size,&address);
	if(!r)switch(size){
		case 1:mmio_write8(address,(uint8_t)value);break;
		case 2:mmio_write16(address,(uint16_t)value);break;
		case 4:mmio_write32(address,value);break;
	}
	spinlock_unlock_irqrestore(&pcie->config_lock,flags);
	return r;
}

static int brcmstb_program_outbound_window(brcmstb_pcie*pcie,unsigned index,const struct pci_window*window){
	uint64_t cpu_mb;
	uint64_t limit_mb;
	uint32_t value;
	if(index>=PCIE_OUT_WIN_COUNT)return E2BIG;
	if((window->cpu_start&(PCIE_OUT_WIN_GRANULARITY-1))||(window->size&(PCIE_OUT_WIN_GRANULARITY-1)))return EINVAL;
	if(window->cpu_start>UINT64_MAX-window->size)return EINVAL;
	cpu_mb=window->cpu_start>>20;
	limit_mb=(window->cpu_start+window->size-1)>>20;
	if(cpu_mb>0xfffff||limit_mb>0xfffff)return ERANGE;
	mmio_write32(pcie->base+PCIE_MISC_CPU_2_PCIE_MEM_WIN0_LO+index*8,(uint32_t)window->bus_start);
	mmio_write32(pcie->base+PCIE_MISC_CPU_2_PCIE_MEM_WIN0_LO+index*8+4,(uint32_t)(window->bus_start>>32));
	value=mmio_read32(pcie->base+PCIE_MISC_CPU_2_PCIE_WIN0_BASE_LIMIT+index*4);
	value&=~(0xfff0U|0xfff00000U);
	value|=(uint32_t)(cpu_mb&0xfff)<<4;
	value|=(uint32_t)(limit_mb&0xfff)<<20;
	mmio_write32(pcie->base+PCIE_MISC_CPU_2_PCIE_WIN0_BASE_LIMIT+index*4,value);
	value=mmio_read32(pcie->base+PCIE_MISC_CPU_2_PCIE_WIN0_BASE_HI+index*8);
	value=(value&~0xffU)|((cpu_mb>>12)&0xff);
	mmio_write32(pcie->base+PCIE_MISC_CPU_2_PCIE_WIN0_BASE_HI+index*8,value);
	value=mmio_read32(pcie->base+PCIE_MISC_CPU_2_PCIE_WIN0_LIMIT_HI+index*8);
	value=(value&~0xffU)|((limit_mb>>12)&0xff);
	mmio_write32(pcie->base+PCIE_MISC_CPU_2_PCIE_WIN0_LIMIT_HI+index*8,value);
	return 0;
}

int brcmstb_program_inbound_window(brcmstb_pcie*pcie){
	uint64_t size=brcmstb_roundup_power_of_two(pcie->dma_size);
	unsigned encoding;
	unsigned scb_size;
	uint32_t value;
	if(!size||pcie->dma_cpu_start!=0||(pcie->dma_bus_start&(size-1)))return EINVAL;
	if(pcie->dma_bus_start<(1ULL<<32)&&pcie->dma_bus_start>(1ULL<<31))return EINVAL;
	encoding=brcmstb_encode_inbound_size(size);
	if(!encoding)return ERANGE;
	scb_size=brcmstb_log2_power_of_two(size);
	if(scb_size<15||scb_size-15>0x1f)return ERANGE;
	mmio_write32(pcie->base+PCIE_MISC_RC_BAR1_CONFIG_LO,0);
	mmio_write32(pcie->base+PCIE_MISC_RC_BAR1_CONFIG_LO+4,0);
	value=(uint32_t)pcie->dma_bus_start&~PCIE_RC_BAR_SIZE_MASK;
	value|=encoding;
	mmio_write32(pcie->base+PCIE_MISC_RC_BAR1_CONFIG_LO+8,value);
	mmio_write32(pcie->base+PCIE_MISC_RC_BAR1_CONFIG_LO+12,(uint32_t)(pcie->dma_bus_start>>32));
	mmio_write32(pcie->base+PCIE_MISC_RC_BAR1_CONFIG_LO+16,0);
	mmio_write32(pcie->base+PCIE_MISC_RC_BAR1_CONFIG_LO+20,0);
	value=mmio_read32(pcie->base+PCIE_MISC_MISC_CTRL);
	value&=~PCIE_MISC_CTRL_SCB0_SIZE;
	value|=(uint32_t)(scb_size-15)<<27;
	mmio_write32(pcie->base+PCIE_MISC_MISC_CTRL,value);
	return 0;
}

int brcmstb_program_outbound_windows(brcmstb_pcie*pcie){
	unsigned outbound=0;
	int r;
	for(unsigned i=0;i<pcie->host.window_count;i++){
		const struct pci_window*window=&pcie->host.windows[i];
		if(!(window->flags&PCI_RESOURCE_MEM))continue;
		if(outbound>=PCIE_OUT_WIN_COUNT)return E2BIG;
		if((r=brcmstb_program_outbound_window(pcie,outbound++,window))!=0)return r;
	}
	return 0;
}
