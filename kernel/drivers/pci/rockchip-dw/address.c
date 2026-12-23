/* SPDX-License-Identifier: GPL-2.0 */
/* Rockchip DesignWare PCIe device-tree ranges and outbound iATU handling. */

#include "rockchip-dw-pcie.h"
#include<kernel/core/of.h>

bool rk_pcie_property_present(rockchip_dw_pcie*pcie,const char*name){
	fdt tree=pcie&&pcie->dev?of_node_get_fdt(&pcie->dev->of):NULL;
	return tree&&name&&fdt_getprop(tree,pcie->dev->of.node,name,NULL)!=NULL;
}

static bool rk_pcie_apply_cells(const fdt32_t*c,unsigned count,uint64_t*value){
	uint64_t result=0;
	if(!c||!value||count>2)return false;
	for(unsigned i=0;i<count;i++)result=(result<<32)|fdt32_to_cpu(c[i]);
	*value=result;
	return true;
}

int rk_pcie_parse_host(rockchip_dw_pcie*pcie,fdt tree,int node){
	const fdt32_t*property;
	uint32_t domain=0;
	uint32_t start=0;
	uint32_t end=UINT8_MAX;
	uint32_t lanes;
	uint32_t speed=0;
	int length;
	property=fdt_getprop(tree,node,"bus-range",&length);
	if(property){
		if(length!=8)return EINVAL;
		start=fdt32_to_cpu(property[0]);
		end=fdt32_to_cpu(property[1]);
	}
	if(start>UINT8_MAX||end>UINT8_MAX||start>=end)return ERANGE;
	property=fdt_getprop(tree,node,"linux,pci-domain",&length);
	if(property){
		if(length!=4)return EINVAL;
		domain=fdt32_to_cpu(*property);
	}
	if(domain>UINT16_MAX)return ERANGE;
	property=fdt_getprop(tree,node,"num-lanes",&length);
	if(!property||length!=4)return EINVAL;
	lanes=fdt32_to_cpu(*property);
	if(!lanes||lanes>16||(lanes&(lanes-1)))return EINVAL;
	property=fdt_getprop(tree,node,"max-link-speed",&length);
	if(property){
		if(length!=4)return EINVAL;
		speed=fdt32_to_cpu(*property);
		if(!speed||speed>6)return ERANGE;
	}
	pcie->host.bus_start=(uint8_t)start;
	pcie->host.bus_end=(uint8_t)end;
	pcie->host.domain.number=(uint16_t)domain;
	pcie->num_lanes=lanes;
	pcie->max_link_speed=speed;
	pcie->supports_clkreq=rk_pcie_property_present(pcie,"supports-clkreq");
	return 0;
}

int rk_pcie_parse_ranges(rockchip_dw_pcie*pcie,fdt tree,int node){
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
			!rk_pcie_apply_cells(property+1,2,&bus)||
			!rk_pcie_apply_cells(property+address_cells,(unsigned)parent_address_cells,&cpu)||
			!rk_pcie_apply_cells(property+address_cells+parent_address_cells,(unsigned)size_cells,&size)||!size
		)return EINVAL;
		if(bus>UINT64_MAX-(size-1)||cpu>UINT64_MAX-(size-1))return EOVERFLOW;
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

uint32_t rk_pcie_dbi_read32(rockchip_dw_pcie*pcie,unsigned reg){
	return mmio_read32(pcie->dbi+reg);
}

void rk_pcie_dbi_write32(rockchip_dw_pcie*pcie,unsigned reg,uint32_t value){
	mmio_write32(pcie->dbi+reg,value);
}

void rk_pcie_apb_write(rockchip_dw_pcie*pcie,unsigned reg,uint32_t value){
	mmio_write32(pcie->apb+reg,value);
}

uint32_t rk_pcie_wm16(uint32_t mask,uint32_t value){
	return (mask<<16)|(value&mask);
}

static void rk_pcie_atu_select(rockchip_dw_pcie*pcie,unsigned region){
	if(!pcie->atu_unrolled)rk_pcie_dbi_write32(pcie,PCIE_ATU_VIEWPORT,region);
}

static uint8_t*rk_pcie_atu_address(rockchip_dw_pcie*pcie,unsigned region,unsigned reg){
	if(pcie->atu_unrolled)return pcie->dbi+PCIE_ATU_UNROLL_OFFSET+(size_t)region*PCIE_ATU_UNROLL_STRIDE+reg;
	return pcie->dbi+PCIE_ATU_VIEWPORT_BASE+reg;
}

static uint32_t rk_pcie_atu_read(rockchip_dw_pcie*pcie,unsigned region,unsigned reg){
	rk_pcie_atu_select(pcie,region);
	return mmio_read32(rk_pcie_atu_address(pcie,region,reg));
}

static void rk_pcie_atu_write(rockchip_dw_pcie*pcie,unsigned region,unsigned reg,uint32_t value){
	rk_pcie_atu_select(pcie,region);
	mmio_write32(rk_pcie_atu_address(pcie,region,reg),value);
}

static unsigned rk_pcie_fls32(uint32_t value){
	return value?32U-(unsigned)__builtin_clz(value):0;
}

int rk_pcie_detect_iatu(rockchip_dw_pcie*pcie){
	uint32_t viewport;
	uint32_t max_upper=0;
	uint32_t min_limit;
	uint32_t old;
	uint32_t probe;
	unsigned maximum;
	unsigned count=0;
	unsigned shift;
	if(pcie->dbi_size<PCIE_ATU_VIEWPORT_BASE+0x2cU)return EFAULT;
	viewport=rk_pcie_dbi_read32(pcie,PCIE_ATU_VIEWPORT);
	pcie->atu_unrolled=viewport==UINT32_MAX;
	if(pcie->atu_unrolled){
		if(pcie->dbi_size<PCIE_ATU_UNROLL_OFFSET+PCIE_ATU_UNROLL_STRIDE)return EFAULT;
		maximum=(unsigned)MIN((pcie->dbi_size-PCIE_ATU_UNROLL_OFFSET)/PCIE_ATU_UNROLL_STRIDE,(size_t)RK_PCIE_MAX_ATU_REGIONS);
	}else{
		rk_pcie_dbi_write32(pcie,PCIE_ATU_VIEWPORT,0xffU);
		probe=rk_pcie_dbi_read32(pcie,PCIE_ATU_VIEWPORT);
		maximum=MIN((probe&0xffU)+1U,RK_PCIE_MAX_ATU_REGIONS);
	}
	for(unsigned i=0;i<maximum;i++){
		old=rk_pcie_atu_read(pcie,i,PCIE_ATU_LOWER_TARGET);
		rk_pcie_atu_write(pcie,i,PCIE_ATU_LOWER_TARGET,0x11110000U);
		probe=rk_pcie_atu_read(pcie,i,PCIE_ATU_LOWER_TARGET);
		rk_pcie_atu_write(pcie,i,PCIE_ATU_LOWER_TARGET,old);
		if(probe!=0x11110000U)break;
		count++;
	}
	if(!count)return ENODEV;
	pcie->atu_region_count=count;
	pcie->version=pcie->dbi_size>=PCIE_VERSION_NUMBER+4?rk_pcie_dbi_read32(pcie,PCIE_VERSION_NUMBER):0;
	pcie->atu_upper_limit=pcie->atu_unrolled||pcie->version>=DW_PCIE_VER_460A;
	rk_pcie_atu_write(pcie,0,PCIE_ATU_LIMIT,0);
	min_limit=rk_pcie_atu_read(pcie,0,PCIE_ATU_LIMIT);
	if(min_limit==UINT32_MAX)return ENODEV;
	shift=rk_pcie_fls32(min_limit);
	pcie->atu_region_align=1ULL<<shift;
	if(pcie->atu_upper_limit){
		rk_pcie_atu_write(pcie,0,PCIE_ATU_UPPER_LIMIT,UINT32_MAX);
		max_upper=rk_pcie_atu_read(pcie,0,PCIE_ATU_UPPER_LIMIT);
	}
	pcie->atu_region_limit=((uint64_t)max_upper<<32)|UINT32_MAX;
	rk_pcie_atu_write(pcie,0,PCIE_ATU_REGION_CTRL2,0);
	dev_info(
		pcie->dev,"iATU %s: %u outbound regions, align %llu bytes",
		pcie->atu_unrolled?"unrolled":"viewport",count,(unsigned long long)pcie->atu_region_align
	);
	return 0;
}

int rk_pcie_program_atu(rockchip_dw_pcie*pcie,unsigned region,uint32_t type,uint64_t cpu,uint64_t target,uint64_t size){
	uint64_t limit;
	uint32_t control=type;
	if(region>=pcie->atu_region_count||!size||cpu>UINT64_MAX-(size-1))return EINVAL;
	limit=cpu+size-1;
	if(
		(cpu&(pcie->atu_region_align-1))||(target&(pcie->atu_region_align-1))||
		((limit&~pcie->atu_region_limit)!=(cpu&~pcie->atu_region_limit))
	)return EINVAL;
	if(pcie->atu_upper_limit&&(limit>>32)!=(cpu>>32))control|=PCIE_ATU_INCREASE_REGION_SIZE;
	rk_pcie_atu_write(pcie,region,PCIE_ATU_REGION_CTRL2,0);
	rk_pcie_atu_write(pcie,region,PCIE_ATU_LOWER_BASE,(uint32_t)cpu);
	rk_pcie_atu_write(pcie,region,PCIE_ATU_UPPER_BASE,(uint32_t)(cpu>>32));
	rk_pcie_atu_write(pcie,region,PCIE_ATU_LIMIT,(uint32_t)limit);
	if(pcie->atu_upper_limit)rk_pcie_atu_write(pcie,region,PCIE_ATU_UPPER_LIMIT,(uint32_t)(limit>>32));
	rk_pcie_atu_write(pcie,region,PCIE_ATU_LOWER_TARGET,(uint32_t)target);
	rk_pcie_atu_write(pcie,region,PCIE_ATU_UPPER_TARGET,(uint32_t)(target>>32));
	rk_pcie_atu_write(pcie,region,PCIE_ATU_REGION_CTRL1,control);
	rk_pcie_atu_write(pcie,region,PCIE_ATU_REGION_CTRL2,PCIE_ATU_ENABLE);
	for(unsigned i=0;i<5;i++){
		if(rk_pcie_atu_read(pcie,region,PCIE_ATU_REGION_CTRL2)&PCIE_ATU_ENABLE)return 0;
		usleep(9);
	}
	return ETIMEDOUT;
}

int rk_pcie_program_window(rockchip_dw_pcie*pcie,unsigned region,const struct pci_window*window){
	uint32_t type=(window->flags&PCI_RESOURCE_IO)?PCIE_ATU_TYPE_IO:PCIE_ATU_TYPE_MEM;
	return rk_pcie_program_atu(pcie,region,type,window->cpu_start,window->bus_start,window->size);
}

int rk_pcie_program_windows(rockchip_dw_pcie*pcie){
	unsigned region=1;
	int r;
	for(unsigned i=0;i<pcie->host.window_count;i++){
		const struct pci_window*window=&pcie->host.windows[i];
		uint64_t cpu;
		uint64_t target;
		uint64_t remaining;
		if(!(window->flags&PCI_RESOURCE_MEM))continue;
		cpu=window->cpu_start;
		target=window->bus_start;
		remaining=window->size;
		while(remaining){
			uint64_t size=remaining;
			if(region>=pcie->atu_region_count)return ENOSPC;
			if(pcie->atu_region_limit!=UINT64_MAX){
				uint64_t boundary=pcie->atu_region_limit-(cpu&pcie->atu_region_limit)+1;
				if(size>boundary)size=boundary;
			}
			if((r=rk_pcie_program_atu(pcie,region++,PCIE_ATU_TYPE_MEM,cpu,target,size))!=0)return r;
			cpu+=size;
			target+=size;
			remaining-=size;
		}
	}
	for(unsigned i=0;i<pcie->host.window_count;i++){
		const struct pci_window*window=&pcie->host.windows[i];
		if(!(window->flags&PCI_RESOURCE_IO))continue;
		if(region<pcie->atu_region_count){
			if((r=rk_pcie_program_window(pcie,region++,window))!=0)return r;
			continue;
		}
		if(pcie->shared_io)return ENOSPC;
		pcie->shared_io=window;
	}
	if(pcie->shared_io&&(r=rk_pcie_program_window(pcie,0,pcie->shared_io))!=0)return r;
	return 0;
}

void rk_pcie_disable_iatu(rockchip_dw_pcie*pcie){
	for(unsigned i=0;i<pcie->atu_region_count;i++)rk_pcie_atu_write(pcie,i,PCIE_ATU_REGION_CTRL2,0);
}
