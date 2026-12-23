/* SPDX-License-Identifier: GPL-2.0 */
/* Rockchip RK3399 AXI PCIe configuration-space and address-window handling. */

#include "rockchip-axi-pcie.h"
#include<kernel/core/of.h>

static bool rk_axi_property_present(rockchip_axi_pcie*pcie,const char*name){
	fdt tree=pcie&&pcie->dev?of_node_get_fdt(&pcie->dev->of):NULL;
	return tree&&name&&fdt_getprop(tree,pcie->dev->of.node,name,NULL)!=NULL;
}

static bool rk_axi_apply_cells(const fdt32_t*c,unsigned count,uint64_t*value){
	uint64_t v=0;
	if(!c||!value||count>2)return false;
	for(unsigned i=0;i<count;i++)v=(v<<32)|fdt32_to_cpu(c[i]);
	*value=v;
	return true;
}

int rk_axi_parse_host(rockchip_axi_pcie*pcie,fdt tree,int node){
	const fdt32_t*p;
	uint32_t domain=0;
	uint32_t start=0;
	uint32_t end=UINT8_MAX;
	uint32_t lanes=1;
	uint32_t speed=2;
	int len;
	p=fdt_getprop(tree,node,"bus-range",&len);
	if(p){
		if(len!=8)return EINVAL;
		start=fdt32_to_cpu(p[0]);
		end=fdt32_to_cpu(p[1]);
	}
	if(start>UINT8_MAX||end>UINT8_MAX||start>=end)return ERANGE;
	p=fdt_getprop(tree,node,"linux,pci-domain",&len);
	if(p){
		if(len!=4)return EINVAL;
		domain=fdt32_to_cpu(*p);
	}
	if(domain>UINT16_MAX)return ERANGE;
	p=fdt_getprop(tree,node,"num-lanes",&len);
	if(p){
		if(len!=4)return EINVAL;
		lanes=fdt32_to_cpu(*p);
	}
	if(lanes!=1&&lanes!=2&&lanes!=4)return EINVAL;
	p=fdt_getprop(tree,node,"max-link-speed",&len);
	if(p){
		if(len!=4)return EINVAL;
		speed=fdt32_to_cpu(*p);
	}
	if(speed<1||speed>2)return ERANGE;
	pcie->host.bus_start=(uint8_t)start;
	pcie->host.bus_end=(uint8_t)end;
	pcie->host.domain.number=(uint16_t)domain;
	pcie->lanes=lanes;
	pcie->link_gen=speed;
	pcie->aspm_no_l0s=rk_axi_property_present(pcie,"aspm-no-l0s");
	return 0;
}

int rk_axi_parse_ranges(rockchip_axi_pcie*pcie,fdt tree,int node){
	const fdt32_t*p;
	int parent;
	int len;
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
	p=fdt_getprop(tree,node,"ranges",&len);
	if(!p||len<=0)return EINVAL;
	cells=(unsigned)(address_cells+parent_address_cells+size_cells);
	if(len%(int)(cells*4U))return EINVAL;
	while(len>0){
		struct pci_window*window;
		uint32_t type=fdt32_to_cpu(p[0])&0x03000000U;
		uint64_t bus;
		uint64_t cpu;
		uint64_t size;
		if(pcie->host.window_count>=PCI_MAX_WINDOWS)return E2BIG;
		if(
			!rk_axi_apply_cells(p+1,2,&bus)||
			!rk_axi_apply_cells(p+address_cells,(unsigned)parent_address_cells,&cpu)||
			!rk_axi_apply_cells(p+address_cells+parent_address_cells,(unsigned)size_cells,&size)||!size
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
		p+=cells;
		len-=(int)(cells*4U);
	}
	return 0;
}

uint32_t rk_axi_read(rockchip_axi_pcie*pcie,unsigned reg){
	return mmio_read32(pcie->apb+reg);
}

void rk_axi_write(rockchip_axi_pcie*pcie,unsigned reg,uint32_t value){
	mmio_write32(pcie->apb+reg,value);
}

uint32_t rk_axi_wm16(uint32_t mask,uint32_t value){
	return (mask<<16)|(value&mask);
}

bool rk_axi_link_up(rockchip_axi_pcie*pcie){
	return (rk_axi_read(pcie,PCIE_CLIENT_BASIC_STATUS1)&PCIE_CLIENT_LINK_STATUS_MASK)==PCIE_CLIENT_LINK_STATUS_UP;
}

static int rk_axi_config_validate(rockchip_axi_pcie*pcie,uint8_t bus,uint8_t devfn,unsigned where,unsigned size){
	if(bus<pcie->host.bus_start||bus>pcie->host.bus_end||where>=4096||size>4096-where||(size!=1&&size!=2&&size!=4)||(where&(size-1)))return EINVAL;
	if(bus==pcie->host.bus_start)return devfn?ENODEV:0;
	if(bus==(uint8_t)(pcie->host.bus_start+1U)&&PCI_SLOT(devfn)!=0)return ENODEV;
	return rk_axi_link_up(pcie)?0:ENODEV;
}

static void rk_axi_set_cfg_type(rockchip_axi_pcie*pcie,uint32_t type){
	uint32_t descriptor;
	rk_axi_write(pcie,PCIE_RC_BAR_CONF,0);
	rk_axi_write(pcie,PCIE_CORE_OB_REGION_ADDR0,RC_REGION_0_PASS_BITS);
	rk_axi_write(pcie,PCIE_CORE_OB_REGION_ADDR1,0);
	descriptor=rk_axi_read(pcie,PCIE_CORE_OB_REGION_DESC0);
	descriptor=(descriptor&~0x0fU)|type|BIT(23);
	rk_axi_write(pcie,PCIE_CORE_OB_REGION_DESC0,descriptor);
	rk_axi_write(pcie,PCIE_CORE_OB_REGION_DESC1,0);
}

static int rk_axi_config_other(
	rockchip_axi_pcie*pcie,uint8_t bus,uint8_t devfn,unsigned where,
	unsigned size,bool write,uint32_t*value
){
	uint64_t offset=((uint64_t)bus<<20)|((uint64_t)devfn<<12)|where;
	uint32_t type=bus==(uint8_t)(pcie->host.bus_start+1U)?AXI_WRAPPER_TYPE0_CFG:AXI_WRAPPER_TYPE1_CFG;
	uintn_t flags;
	void*address;
	if(offset>pcie->axi_size||size>pcie->axi_size-offset)return EFAULT;
	flags=spinlock_lock_irqsave(&pcie->config_lock);
	rk_axi_set_cfg_type(pcie,type);
	address=pcie->axi+(size_t)offset;
	if(write)switch(size){
		case 1:mmio_write8(address,(uint8_t)*value);break;
		case 2:mmio_write16(address,(uint16_t)*value);break;
		case 4:mmio_write32(address,*value);break;
	}else switch(size){
		case 1:*value=mmio_read8(address);break;
		case 2:*value=mmio_read16(address);break;
		case 4:*value=mmio_read32(address);break;
	}
	spinlock_unlock_irqrestore(&pcie->config_lock,flags);
	return 0;
}

int rk_axi_config_read(
	pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t*value
){
	rockchip_axi_pcie*pcie=host?host->sysdata:NULL;
	uint8_t*address;
	int r;
	if(!pcie||!value)return EINVAL;
	*value=UINT32_MAX;
	if((r=rk_axi_config_validate(pcie,bus,devfn,where,size))!=0)return r;
	if(bus!=host->bus_start)return rk_axi_config_other(pcie,bus,devfn,where,size,false,value);
	if(PCIE_RC_CONFIG_NORMAL_BASE+where>pcie->apb_size||size>pcie->apb_size-PCIE_RC_CONFIG_NORMAL_BASE-where)return EFAULT;
	address=pcie->apb+PCIE_RC_CONFIG_NORMAL_BASE+where;
	switch(size){
		case 1:*value=mmio_read8(address);break;
		case 2:*value=mmio_read16(address);break;
		case 4:*value=mmio_read32(address);break;
	}
	return 0;
}

int rk_axi_config_write(
	pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t value
){
	rockchip_axi_pcie*pcie=host?host->sysdata:NULL;
	uint8_t*address;
	uint32_t old;
	uint32_t mask;
	uint32_t shift;
	int r;
	if(!pcie)return EINVAL;
	if((r=rk_axi_config_validate(pcie,bus,devfn,where,size))!=0)return r;
	if(bus!=host->bus_start)return rk_axi_config_other(pcie,bus,devfn,where,size,true,&value);
	if(PCIE_RC_CONFIG_NORMAL_BASE+(where&~3U)>pcie->apb_size||4>pcie->apb_size-PCIE_RC_CONFIG_NORMAL_BASE-(where&~3U))return EFAULT;
	address=pcie->apb+PCIE_RC_CONFIG_NORMAL_BASE+(where&~3U);
	if(size==4){
		mmio_write32(address,value);
		return 0;
	}
	shift=(where&3U)*8U;
	mask=((1U<<(size*8U))-1U)<<shift;
	old=mmio_read32(address);
	mmio_write32(address,(old&~mask)|((value<<shift)&mask));
	return 0;
}

static int rk_axi_program_outbound(rockchip_axi_pcie*pcie,unsigned region,unsigned type,unsigned pass_bits,uint64_t target){
	unsigned offset;
	uint32_t address;
	if(region==0||region>=MAX_AXI_WRAPPER_REGION_NUM||pass_bits<7||pass_bits>19)return EINVAL;
	offset=region<<OB_REG_SIZE_SHIFT;
	address=(uint32_t)pass_bits|((uint32_t)target&0xffffff00U);
	rk_axi_write(pcie,PCIE_CORE_OB_REGION_ADDR0+offset,address);
	rk_axi_write(pcie,PCIE_CORE_OB_REGION_ADDR1+offset,(uint32_t)(target>>32));
	rk_axi_write(pcie,PCIE_CORE_OB_REGION_DESC0+offset,BIT(23)|type);
	rk_axi_write(pcie,PCIE_CORE_OB_REGION_DESC1+offset,0);
	return 0;
}

static int rk_axi_program_inbound(rockchip_axi_pcie*pcie,unsigned region,unsigned pass_bits,uint64_t target){
	unsigned offset;
	uint32_t address;
	if(region>MAX_AXI_IB_ROOTPORT_REGION_NUM||pass_bits<7||pass_bits>63)return EINVAL;
	offset=region<<IB_ROOT_PORT_REG_SIZE_SHIFT;
	address=(uint32_t)pass_bits|((uint32_t)(target<<8)&0xffffff00U);
	rk_axi_write(pcie,PCIE_RP_IB_ADDR0+offset,address);
	rk_axi_write(pcie,PCIE_RP_IB_ADDR1+offset,(uint32_t)(target>>32));
	return 0;
}

int rk_axi_program_windows(rockchip_axi_pcie*pcie){
	uint64_t outbound_base;
	if(pcie->axi_res->real>UINT64_MAX-AXI_REGION_0_SIZE)return EOVERFLOW;
	outbound_base=pcie->axi_res->real+AXI_REGION_0_SIZE;
	for(unsigned i=0;i<pcie->host.window_count;i++){
		const struct pci_window*window=&pcie->host.windows[i];
		uint64_t first;
		uint64_t count;
		unsigned type=(window->flags&PCI_RESOURCE_IO)?AXI_WRAPPER_IO_WRITE:AXI_WRAPPER_MEM_WRITE;
		if(
			window->cpu_start<outbound_base||((window->cpu_start-outbound_base)&(AXI_REGION_SIZE-1))||
			(window->bus_start&(AXI_REGION_SIZE-1))||(window->size&(AXI_REGION_SIZE-1))
		)return EINVAL;
		first=1+(window->cpu_start-outbound_base)/AXI_REGION_SIZE;
		count=window->size/AXI_REGION_SIZE;
		if(first>=MAX_AXI_WRAPPER_REGION_NUM||count>MAX_AXI_WRAPPER_REGION_NUM-first)return ERANGE;
		for(uint64_t n=0;n<count;n++){
			unsigned region=(unsigned)(first+n);
			int r;
			if(pcie->outbound_regions&BIT(region))return EEXIST;
			r=rk_axi_program_outbound(
				pcie,region,type,19,
				window->bus_start+n*AXI_REGION_SIZE
			);
			if(r)return r;
			pcie->outbound_regions|=BIT(region);
		}
	}
	rk_axi_set_cfg_type(pcie,AXI_WRAPPER_TYPE0_CFG);
	return rk_axi_program_inbound(pcie,2,31,0);
}
