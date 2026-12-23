/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm DesignWare PCIe resources, device-tree ranges, and outbound iATU. */

#include "qcom-dw-pcie.h"
#include<kernel/core/of.h>

bool qcom_pcie_property_present(qcom_pcie*pcie,const char*name){
	fdt tree=pcie&&pcie->dev?of_node_get_fdt(&pcie->dev->of):NULL;
	return tree&&name&&fdt_getprop(tree,pcie->dev->of.node,name,NULL)!=NULL;
}

device_mem*qcom_pcie_nth_resource(device*dev,unsigned index){
	device_mem*resource=dev?dev->res:NULL;
	while(resource&&index--)resource=resource->next;
	return resource;
}

device_mem*qcom_pcie_named_resource(device*dev,const char*name){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	int index;
	if(!tree||!name)return NULL;
	index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name);
	if(index<0)return NULL;
	return qcom_pcie_nth_resource(dev,(unsigned)index);
}

static bool qcom_pcie_apply_cells(const fdt32_t*c,unsigned count,uint64_t*value){
	uint64_t result=0;
	if(!c||!value||count>2)return false;
	for(unsigned i=0;i<count;i++)result=(result<<32)|fdt32_to_cpu(c[i]);
	*value=result;
	return true;
}

int qcom_pcie_parse_host(qcom_pcie*pcie,fdt tree,int node){
	const fdt32_t*property;
	uint32_t domain=0;
	uint32_t start=0;
	uint32_t end=UINT8_MAX;
	uint32_t lanes=pcie->cfg->downstream_binding?0U:1U;
	uint32_t speed=0;
	uint32_t boot_option=0;
	int length;
	property=fdt_getprop(tree,node,"bus-range",&length);
	if(property){
		if(length!=8)return EINVAL;
		start=fdt32_to_cpu(property[0]);
		end=fdt32_to_cpu(property[1]);
	}
	if(start>UINT8_MAX||end>UINT8_MAX||start>end)return ERANGE;
	property=fdt_getprop(tree,node,"linux,pci-domain",&length);
	if(property){
		if(length!=4)return EINVAL;
		domain=fdt32_to_cpu(*property);
	}
	if(domain>UINT16_MAX)return ERANGE;
	property=fdt_getprop(tree,node,"num-lanes",&length);
	if(!property&&pcie->cfg->downstream_binding)
		property=fdt_getprop(tree,node,"qcom,target-link-width",&length);
	if(property){
		if(length!=4)return EINVAL;
		lanes=fdt32_to_cpu(*property);
	}
	if(lanes>16||(lanes&&(lanes&(lanes-1)))||(!lanes&&!pcie->cfg->downstream_binding))return EINVAL;
	property=fdt_getprop(tree,node,"max-link-speed",&length);
	if(!property&&pcie->cfg->downstream_binding)
		property=fdt_getprop(tree,node,"qcom,max-link-speed",&length);
	if(!property&&pcie->cfg->downstream_binding)
		property=fdt_getprop(tree,node,"qcom,target-link-speed",&length);
	if(property){
		if(length!=4)return EINVAL;
		speed=fdt32_to_cpu(*property);
		if(speed>6)return ERANGE;
	}
	if(pcie->cfg->downstream_binding){
		property=fdt_getprop(tree,node,"qcom,boot-option",&length);
		if(property){
			if(length!=4)return EINVAL;
			boot_option=fdt32_to_cpu(*property);
			if(boot_option&~QCOM_PCIE_BOOT_OPTION_MASK)return EINVAL;
		}else if(length!=-FDT_ERR_NOTFOUND)return EINVAL;
	}
	pcie->host.bus_start=(uint8_t)start;
	pcie->host.bus_end=(uint8_t)end;
	pcie->host.domain.number=(uint16_t)domain;
	pcie->num_lanes=lanes;
	pcie->max_link_speed=speed;
	pcie->boot_option=boot_option;
	return 0;
}

int qcom_pcie_parse_ranges(qcom_pcie*pcie,fdt tree,int node){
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
			!qcom_pcie_apply_cells(property+1,2,&bus)||
			!qcom_pcie_apply_cells(property+address_cells,(unsigned)parent_address_cells,&cpu)||
			!qcom_pcie_apply_cells(property+address_cells+parent_address_cells,(unsigned)size_cells,&size)||!size
		)return EINVAL;
		if(bus>UINT64_MAX-(size-1)||cpu>UINT64_MAX-(size-1))return EOVERFLOW;
		window=&pcie->host.windows[pcie->host.window_count++];
		window->bus_start=bus;
		window->cpu_start=cpu;
		window->size=size;
		if(type==0x01000000U)window->flags=PCI_RESOURCE_IO;
		else if(type==0x02000000U)window->flags=PCI_RESOURCE_MEM;
		else if (type == 0x03000000U)
			window->flags = PCI_RESOURCE_MEM;
		else return EINVAL;
		if ((window->flags & PCI_RESOURCE_MEM) &&
		    (fdt32_to_cpu(property[0]) & BIT(30)))
			window->flags |= PCI_RESOURCE_PREFETCH;
		property+=cells;
		length-=(int)(cells*4U);
	}
	return 0;
}

uint32_t qcom_pcie_dbi_read32(qcom_pcie*pcie,unsigned reg){
	return mmio_read32(pcie->dbi+reg);
}

void qcom_pcie_dbi_write32(qcom_pcie*pcie,unsigned reg,uint32_t value){
	mmio_write32(pcie->dbi+reg,value);
}

void qcom_pcie_dbi_ro_write(qcom_pcie*pcie,bool enable){
	uint32_t value=qcom_pcie_dbi_read32(pcie,PCIE_MISC_CONTROL_1);
	if(enable)value|=PCIE_DBI_RO_WR_EN;
	else value&=~PCIE_DBI_RO_WR_EN;
	qcom_pcie_dbi_write32(pcie,PCIE_MISC_CONTROL_1,value);
}

int qcom_pcie_parf_write(qcom_pcie*pcie,unsigned reg,uint32_t value){
	if(!pcie->parf||reg>pcie->parf_size||4U>pcie->parf_size-reg)return EFAULT;
	mmio_write32(pcie->parf+reg,value);
	return 0;
}

int qcom_pcie_parf_update(qcom_pcie*pcie,unsigned reg,uint32_t clear,uint32_t set){
	uint32_t value;
	if(!pcie->parf||reg>pcie->parf_size||4U>pcie->parf_size-reg)return EFAULT;
	value=mmio_read32(pcie->parf+reg);
	mmio_write32(pcie->parf+reg,(value&~clear)|set);
	return 0;
}

static void qcom_pcie_atu_select(qcom_pcie*pcie,unsigned region){
	if(!pcie->atu_unrolled)qcom_pcie_dbi_write32(pcie,PCIE_ATU_VIEWPORT,region);
}

static uint8_t*qcom_pcie_atu_address(qcom_pcie*pcie,unsigned region,unsigned reg){
	if(pcie->atu_res)return pcie->atu+(size_t)region*PCIE_ATU_UNROLL_STRIDE+reg;
	if(pcie->atu_unrolled)return pcie->dbi+PCIE_ATU_UNROLL_OFFSET+(size_t)region*PCIE_ATU_UNROLL_STRIDE+reg;
	return pcie->dbi+PCIE_ATU_VIEWPORT_BASE+reg;
}

static uint32_t qcom_pcie_atu_read(qcom_pcie*pcie,unsigned region,unsigned reg){
	qcom_pcie_atu_select(pcie,region);
	return mmio_read32(qcom_pcie_atu_address(pcie,region,reg));
}

static void qcom_pcie_atu_write(qcom_pcie*pcie,unsigned region,unsigned reg,uint32_t value){
	qcom_pcie_atu_select(pcie,region);
	mmio_write32(qcom_pcie_atu_address(pcie,region,reg),value);
}

static unsigned qcom_pcie_fls32(uint32_t value){
	return value?32U-(unsigned)__builtin_clz(value):0;
}

int qcom_pcie_detect_iatu(qcom_pcie*pcie){
	uint32_t viewport;
	uint32_t max_upper=0;
	uint32_t min_limit;
	uint32_t old;
	uint32_t probe;
	unsigned maximum;
	unsigned count=0;
	unsigned shift;
	if(pcie->atu_res){
		if(pcie->atu_size<PCIE_ATU_UNROLL_STRIDE)return EFAULT;
		pcie->atu_unrolled=true;
		maximum=(unsigned)MIN(pcie->atu_size/PCIE_ATU_UNROLL_STRIDE,(size_t)QCOM_PCIE_MAX_ATU_REGIONS);
	}else{
		if(pcie->dbi_size<PCIE_ATU_VIEWPORT_BASE+0x2cU)return EFAULT;
		viewport=qcom_pcie_dbi_read32(pcie,PCIE_ATU_VIEWPORT);
		pcie->atu_unrolled=viewport==UINT32_MAX;
		if(pcie->atu_unrolled){
			if(pcie->dbi_size<PCIE_ATU_UNROLL_OFFSET+PCIE_ATU_UNROLL_STRIDE)return EFAULT;
			maximum=(unsigned)MIN((pcie->dbi_size-PCIE_ATU_UNROLL_OFFSET)/PCIE_ATU_UNROLL_STRIDE,(size_t)QCOM_PCIE_MAX_ATU_REGIONS);
		}else{
			qcom_pcie_dbi_write32(pcie,PCIE_ATU_VIEWPORT,0xffU);
			probe=qcom_pcie_dbi_read32(pcie,PCIE_ATU_VIEWPORT);
			maximum=MIN((probe&0xffU)+1U,QCOM_PCIE_MAX_ATU_REGIONS);
		}
	}
	for(unsigned i=0;i<maximum;i++){
		old=qcom_pcie_atu_read(pcie,i,PCIE_ATU_LOWER_TARGET);
		qcom_pcie_atu_write(pcie,i,PCIE_ATU_LOWER_TARGET,0x11110000U);
		probe=qcom_pcie_atu_read(pcie,i,PCIE_ATU_LOWER_TARGET);
		qcom_pcie_atu_write(pcie,i,PCIE_ATU_LOWER_TARGET,old);
		if(probe!=0x11110000U)break;
		count++;
	}
	if(!count)return ENODEV;
	pcie->atu_region_count=count;
	pcie->atu_cleanup_needed = true;
	pcie->version=pcie->dbi_size>=PCIE_VERSION_NUMBER+4U?qcom_pcie_dbi_read32(pcie,PCIE_VERSION_NUMBER):0;
	pcie->atu_upper_limit=pcie->atu_unrolled||pcie->version>=DW_PCIE_VER_460A;
	qcom_pcie_atu_write(pcie,0,PCIE_ATU_LIMIT,0);
	min_limit=qcom_pcie_atu_read(pcie,0,PCIE_ATU_LIMIT);
	if(min_limit==UINT32_MAX)return ENODEV;
	shift=qcom_pcie_fls32(min_limit);
	pcie->atu_region_align=1ULL<<shift;
	if(pcie->atu_upper_limit){
		qcom_pcie_atu_write(pcie,0,PCIE_ATU_UPPER_LIMIT,UINT32_MAX);
		max_upper=qcom_pcie_atu_read(pcie,0,PCIE_ATU_UPPER_LIMIT);
	}
	pcie->atu_region_limit=((uint64_t)max_upper<<32)|UINT32_MAX;
	qcom_pcie_atu_write(pcie,0,PCIE_ATU_REGION_CTRL2,0);
	dev_info(
		pcie->dev,"iATU %s: %u outbound regions, align %llu bytes",
		pcie->atu_unrolled?"unrolled":"viewport",count,(unsigned long long)pcie->atu_region_align
	);
	return 0;
}

static int qcom_pcie_program_atu_mode(
	qcom_pcie*pcie,unsigned region,uint32_t type,uint64_t cpu,uint64_t target,uint64_t size,uint32_t mode
){
	uint64_t limit;
	uint32_t control=type;
	if(region>=pcie->atu_region_count||!size||cpu>UINT64_MAX-(size-1))return EINVAL;
	limit=cpu+size-1;
	if(
		(cpu&(pcie->atu_region_align-1))||(target&(pcie->atu_region_align-1))||
		((limit&~pcie->atu_region_limit)!=(cpu&~pcie->atu_region_limit))
	)return EINVAL;
	if(pcie->atu_upper_limit&&(limit>>32)!=(cpu>>32))control|=PCIE_ATU_INCREASE_REGION_SIZE;
	pcie->atu_cleanup_needed = true;
	qcom_pcie_atu_write(pcie,region,PCIE_ATU_REGION_CTRL2,0);
	qcom_pcie_atu_write(pcie,region,PCIE_ATU_LOWER_BASE,(uint32_t)cpu);
	qcom_pcie_atu_write(pcie,region,PCIE_ATU_UPPER_BASE,(uint32_t)(cpu>>32));
	qcom_pcie_atu_write(pcie,region,PCIE_ATU_LIMIT,(uint32_t)limit);
	if(pcie->atu_upper_limit)qcom_pcie_atu_write(pcie,region,PCIE_ATU_UPPER_LIMIT,(uint32_t)(limit>>32));
	qcom_pcie_atu_write(pcie,region,PCIE_ATU_LOWER_TARGET,(uint32_t)target);
	qcom_pcie_atu_write(pcie,region,PCIE_ATU_UPPER_TARGET,(uint32_t)(target>>32));
	qcom_pcie_atu_write(pcie,region,PCIE_ATU_REGION_CTRL1,control);
	qcom_pcie_atu_write(pcie,region,PCIE_ATU_REGION_CTRL2,PCIE_ATU_ENABLE|mode);
	for(unsigned i=0;i<5;i++){
		if(qcom_pcie_atu_read(pcie,region,PCIE_ATU_REGION_CTRL2)&PCIE_ATU_ENABLE)return 0;
		usleep(9);
	}
	return ETIMEDOUT;
}

int qcom_pcie_program_atu(qcom_pcie*pcie,unsigned region,uint32_t type,uint64_t cpu,uint64_t target,uint64_t size){
	return qcom_pcie_program_atu_mode(pcie,region,type,cpu,target,size,0);
}

/*
 * Config shift mode takes bus, device and function from the ECAM offset. As in
 * the boot firmware, region 0 sends Type 0 requests to the bus below the root
 * port and region 1 Type 1 requests to every bus behind that one.
 */
static int qcom_pcie_program_ecam(qcom_pcie*pcie){
	uint64_t buses=(uint64_t)pcie->host.bus_end-pcie->host.bus_start+1U;
	uint64_t ecam=pcie->host.ecam;
	int r;
	if(buses<2)return 0;
	r=qcom_pcie_program_atu_mode(pcie,0,PCIE_ATU_TYPE_CFG0,ecam+ECAM_BUS_SIZE,0,ECAM_BUS_SIZE,PCIE_ATU_CFG_SHIFT_MODE);
	if(r||buses<3)return r;
	return qcom_pcie_program_atu_mode(
		pcie,1,PCIE_ATU_TYPE_CFG1,ecam+2U*ECAM_BUS_SIZE,0,(buses-2U)*ECAM_BUS_SIZE,PCIE_ATU_CFG_SHIFT_MODE
	);
}

static int qcom_pcie_parf_write64(qcom_pcie*pcie,unsigned reg,uint64_t value){
	int r=qcom_pcie_parf_write(pcie,reg,(uint32_t)value);
	return r?r:qcom_pcie_parf_write(pcie,reg+4U,(uint32_t)(value>>32));
}

/*
 * Only the root port answers on the root bus, and only device 0 below it; an
 * ECAM read anywhere else would reach the link as a request no device decodes.
 * The blockers answer those reads with all ones instead. Without a link the
 * whole ECAM past the root port is blocked, as the boot firmware does.
 */
int qcom_pcie_block_ecam(qcom_pcie*pcie,bool link_up){
	uint64_t ecam=pcie->host.ecam;
	uint64_t first=ecam+ECAM_FUNCTION_SIZE;
	uint64_t last=link_up?ecam+ECAM_BUS_SIZE-1U:ecam+pcie->config_size-1U;
	uint64_t below=ecam+ECAM_BUS_SIZE+ECAM_DEVICE_SIZE;
	uint64_t below_last=ecam+2U*ECAM_BUS_SIZE-1U;
	int r;
	if(!pcie->ecam_layout)return 0;
	if((r=qcom_pcie_parf_write64(pcie,PARF_ECAM_BASE,ecam))!=0)return r;
	if((r=qcom_pcie_parf_write64(pcie,PARF_BLOCK_SLV_AXI_WR_BASE,first))!=0)return r;
	if((r=qcom_pcie_parf_write64(pcie,PARF_BLOCK_SLV_AXI_RD_BASE,first))!=0)return r;
	if((r=qcom_pcie_parf_write64(pcie,PARF_BLOCK_SLV_AXI_WR_LIMIT,last))!=0)return r;
	if((r=qcom_pcie_parf_write64(pcie,PARF_BLOCK_SLV_AXI_RD_LIMIT,last))!=0)return r;
	if((r=qcom_pcie_parf_write64(pcie,PARF_BLOCK_SLV_AXI_WR_BASE_2,below))!=0)return r;
	if((r=qcom_pcie_parf_write64(pcie,PARF_BLOCK_SLV_AXI_RD_BASE_2,below))!=0)return r;
	if((r=qcom_pcie_parf_write64(pcie,PARF_BLOCK_SLV_AXI_WR_LIMIT_2,below_last))!=0)return r;
	if((r=qcom_pcie_parf_write64(pcie,PARF_BLOCK_SLV_AXI_RD_LIMIT_2,below_last))!=0)return r;
	return qcom_pcie_parf_update(pcie,PARF_SYS_CTRL,0,ECAM_BLOCKER_EN|(link_up?ECAM_BLOCKER_EN_RANGE2:0));
}

int qcom_pcie_program_window(qcom_pcie*pcie,unsigned region,const struct pci_window*window){
	uint32_t type=(window->flags&PCI_RESOURCE_IO)?PCIE_ATU_TYPE_IO:PCIE_ATU_TYPE_MEM;
	return qcom_pcie_program_atu(pcie,region,type,window->cpu_start,window->bus_start,window->size);
}

int qcom_pcie_program_windows(qcom_pcie*pcie){
	unsigned region=pcie->native_ecam?2U:1U;
	int r;
	if(pcie->native_ecam&&!pcie->cfg->firmware_managed&&(r=qcom_pcie_program_ecam(pcie))!=0)return r;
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
				uint64_t boundary=pcie->atu_region_limit-(cpu&pcie->atu_region_limit)+1U;
				if(size>boundary)size=boundary;
			}
			if((r=qcom_pcie_program_atu(pcie,region++,PCIE_ATU_TYPE_MEM,cpu,target,size))!=0)return r;
			cpu+=size;
			target+=size;
			remaining-=size;
		}
	}
	for(unsigned i=0;i<pcie->host.window_count;i++){
		const struct pci_window*window=&pcie->host.windows[i];
		if(!(window->flags&PCI_RESOURCE_IO))continue;
		if(region<pcie->atu_region_count){
			if((r=qcom_pcie_program_window(pcie,region++,window))!=0)return r;
			continue;
		}
		if(pcie->native_ecam||pcie->shared_io)return ENOSPC;
		pcie->shared_io=window;
	}
	if(pcie->shared_io&&(r=qcom_pcie_program_window(pcie,0,pcie->shared_io))!=0)return r;
	return 0;
}

void qcom_pcie_disable_iatu(qcom_pcie*pcie){
	for(unsigned i=0;i<pcie->atu_region_count;i++)qcom_pcie_atu_write(pcie,i,PCIE_ATU_REGION_CTRL2,0);
	pcie->atu_cleanup_needed = false;
}
