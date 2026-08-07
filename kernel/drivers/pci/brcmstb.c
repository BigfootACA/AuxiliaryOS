/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Broadcom BCM2711 STB PCIe root complex
 */

#define TAG "pcie-brcmstb"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/kernel.h>
#include<kernel/spinlock.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/pci.h>

#define PCIE_RC_CFG_VENDOR_SPECIFIC_REG1       0x0188
#define PCIE_RC_CFG_PRIV1_ID_VAL3               0x043c
#define PCIE_RC_DL_MDIO_ADDR                    0x1100
#define PCIE_RC_DL_MDIO_WR_DATA                 0x1104
#define PCIE_RC_DL_MDIO_RD_DATA                 0x1108

#define PCIE_MISC_MISC_CTRL                     0x4008
#define PCIE_MISC_CPU_2_PCIE_MEM_WIN0_LO        0x400c
#define PCIE_MISC_RC_BAR1_CONFIG_LO             0x402c
#define PCIE_MISC_PCIE_STATUS                   0x4068
#define PCIE_MISC_REVISION                      0x406c
#define PCIE_MISC_CPU_2_PCIE_WIN0_BASE_LIMIT    0x4070
#define PCIE_MISC_CPU_2_PCIE_WIN0_BASE_HI       0x4080
#define PCIE_MISC_CPU_2_PCIE_WIN0_LIMIT_HI      0x4084
#define PCIE_MISC_HARD_DEBUG                    0x4204
#define PCIE_EXT_CFG_DATA                       0x8000
#define PCIE_EXT_CFG_INDEX                      0x9000
#define PCIE_RGR1_SW_INIT_1                     0x9210

#define PCIE_MISC_CTRL_RCB_64B_MODE             BIT(7)
#define PCIE_MISC_CTRL_RCB_MPS_MODE             BIT(10)
#define PCIE_MISC_CTRL_SCB_ACCESS_EN            BIT(12)
#define PCIE_MISC_CTRL_CFG_READ_UR_MODE          BIT(13)
#define PCIE_MISC_CTRL_MAX_BURST_SIZE            (BIT(20)|BIT(21))
#define PCIE_MISC_CTRL_SCB0_SIZE                 (0x1fU<<27)

#define PCIE_STATUS_PHYLINKUP                    BIT(4)
#define PCIE_STATUS_DL_ACTIVE                    BIT(5)
#define PCIE_STATUS_PCIE_PORT                    BIT(7)
#define PCIE_HARD_DEBUG_SERDES_IDDQ              BIT(27)
#define PCIE_SW_INIT_PERST                       BIT(0)
#define PCIE_SW_INIT_GENERIC                     BIT(1)

#define PCIE_OUT_WIN_COUNT                       4
#define PCIE_OUT_WIN_GRANULARITY                 (1ULL<<20)
#define PCIE_RC_BAR_SIZE_MASK                    0x1fU
#define PCIE_CLASS_BRIDGE                        0x060400U

#define MDIO_PORT_MASK                           0x000f0000U
#define MDIO_PORT_EXT_MASK                       0x00200000U
#define MDIO_REGAD_MASK                          0x0000ffffU
#define MDIO_CMD_READ                            0x00100000U
#define MDIO_DATA_DONE                           0x80000000U
#define MDIO_DATA_MASK                           0x7fffffffU
#define SSC_REGS_ADDR                            0x1100U
#define SSC_SET_ADDR                             0x1fU
#define SSC_CONTROL                              0x02U
#define SSC_STATUS                               0x01U
#define SSC_CONTROL_OVERRIDE_EN                  BIT(15)
#define SSC_CONTROL_OVERRIDE_VAL                 BIT(14)
#define SSC_STATUS_ENABLE                        BIT(10)
#define SSC_STATUS_PLL_LOCK                      BIT(11)

struct brcmstb_pcie{
	pci_host_bridge host;
	uint8_t*base;
	uint64_t mmio_size;
	uint64_t dma_bus_start;
	uint64_t dma_cpu_start;
	uint64_t dma_size;
	spinlock config_lock;
	bool enable_ssc;
};

static bool apply_cells(const fdt32_t*c,unsigned count,uint64_t*value){
	uint64_t v=0;
	if(count>2)return false;
	for(unsigned i=0;i<count;i++)v=(v<<32)|fdt32_to_cpu(c[i]);
	*value=v;
	return true;
}

static bool property_present(fdt tree,int node,const char*name){
	int len;
	return fdt_getprop(tree,node,name,&len)!=NULL;
}

static uint64_t roundup_power_of_two(uint64_t value){
	uint64_t result=1;
	if(!value)return 0;
	while(result<value){
		if(result>=BIT(63))return 0;
		result<<=1;
	}
	return result;
}

static unsigned log2_power_of_two(uint64_t value){
	unsigned result=0;
	while(value>1)value>>=1,result++;
	return result;
}

static unsigned encode_inbound_size(uint64_t size){
	unsigned shift;
	if(!size||(size&(size-1)))return 0;
	shift=log2_power_of_two(size);
	if(shift>=12&&shift<=15)return shift-12+0x1c;
	if(shift>=16&&shift<=36)return shift-15;
	return 0;
}

static int parse_bus_and_domain(struct brcmstb_pcie*pcie,fdt tree,int node){
	const fdt32_t*p;
	uint32_t domain=0,bus_start=0,bus_end=0xff;
	int len;
	p=fdt_getprop(tree,node,"bus-range",&len);
	if(p){
		if(len!=8)RET(EINVAL);
		bus_start=fdt32_to_cpu(p[0]);
		bus_end=fdt32_to_cpu(p[1]);
	}
	if(bus_start>UINT8_MAX||bus_end>UINT8_MAX)RET(ERANGE);
	pcie->host.bus_start=bus_start,pcie->host.bus_end=bus_end;
	if(pcie->host.bus_start>pcie->host.bus_end)RET(EINVAL);
	p=fdt_getprop(tree,node,"linux,pci-domain",&len);
	if(p){
		if(len!=4)RET(EINVAL);
		domain=fdt32_to_cpu(*p);
	}
	if(domain>UINT16_MAX)RET(ERANGE);
	pcie->host.domain.number=domain;
	return 0;
}

static int parse_ranges(struct brcmstb_pcie*pcie,fdt tree,int node){
	const fdt32_t*p;
	int parent,len,pac,sc,ac;
	unsigned cells;
	parent=fdt_parent_offset(tree,node);
	if(parent<0)RET(EINVAL);
	ac=fdt_get_address_cells(tree,node);
	pac=fdt_get_address_cells(tree,parent);
	sc=fdt_get_size_cells(tree,node);
	if(ac!=3||pac<1||pac>2||sc<1||sc>2)RET(ENOTSUP);
	p=fdt_getprop(tree,node,"ranges",&len);
	if(!p||len<=0)RET(EINVAL);
	cells=ac+pac+sc;
	if(len%(cells*4))RET(EINVAL);
	while(len>0){
		struct pci_window*w;
		uint32_t type=fdt32_to_cpu(p[0])&0x03000000;
		uint64_t bus,cpu,size;
		if(pcie->host.window_count>=PCI_MAX_WINDOWS)RET(E2BIG);
		if(!apply_cells(p+1,2,&bus)||!apply_cells(p+ac,pac,&cpu)||
		   !apply_cells(p+ac+pac,sc,&size)||!size)RET(EINVAL);
		w=&pcie->host.windows[pcie->host.window_count++];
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

static int parse_dma_ranges(struct brcmstb_pcie*pcie,fdt tree,int node){
	const fdt32_t*p;
	uint64_t lowest=UINT64_MAX,total=0,first_cpu=0;
	int parent,len,pac,sc,ac;
	unsigned cells,count=0;
	parent=fdt_parent_offset(tree,node);
	if(parent<0)RET(EINVAL);
	ac=fdt_get_address_cells(tree,node);
	pac=fdt_get_address_cells(tree,parent);
	sc=fdt_get_size_cells(tree,node);
	if(ac!=3||pac<1||pac>2||sc<1||sc>2)RET(ENOTSUP);
	p=fdt_getprop(tree,node,"dma-ranges",&len);
	if(!p||len<=0)RET(EINVAL);
	cells=ac+pac+sc;
	if(len%(cells*4))RET(EINVAL);
	while(len>0){
		uint64_t bus,cpu,size;
		if(!apply_cells(p+1,2,&bus)||!apply_cells(p+ac,pac,&cpu)||
		   !apply_cells(p+ac+pac,sc,&size)||!size)RET(EINVAL);
		if(total>UINT64_MAX-size)RET(EOVERFLOW);
		if(!count||bus<lowest)lowest=bus,first_cpu=cpu;
		total+=size,count++;
		p+=cells,len-=cells*4;
	}
	pcie->dma_bus_start=lowest;
	pcie->dma_cpu_start=first_cpu;
	pcie->dma_size=total;
	return 0;
}

static bool brcmstb_link_up(struct brcmstb_pcie*pcie){
	uint32_t value=mmio_read32(pcie->base+PCIE_MISC_PCIE_STATUS);
	return (value&(PCIE_STATUS_PHYLINKUP|PCIE_STATUS_DL_ACTIVE))==
		(PCIE_STATUS_PHYLINKUP|PCIE_STATUS_DL_ACTIVE);
}

static int config_address(
	struct brcmstb_pcie*pcie,uint8_t bus,uint8_t devfn,unsigned where,
	unsigned size,void**address
){
	uint64_t offset;
	if(bus<pcie->host.bus_start||bus>pcie->host.bus_end||where>=4096||
	   size>4096-where||(size!=1&&size!=2&&size!=4)||(where&(size-1)))
		return EINVAL;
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

static int brcmstb_config_read(
	pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t*value
){
	struct brcmstb_pcie*pcie=host->sysdata;
	uintn_t flags;
	void*address=NULL;
	int r;
	if(!pcie||!value)return EINVAL;
	*value=0xffffffff;
	flags=spinlock_lock_irqsave(&pcie->config_lock);
	r=config_address(pcie,bus,devfn,where,size,&address);
	if(!r)switch(size){
		case 1:*value=mmio_read8(address);break;
		case 2:*value=mmio_read16(address);break;
		case 4:*value=mmio_read32(address);break;
	}
	spinlock_unlock_irqrestore(&pcie->config_lock,flags);
	return r;
}

static int brcmstb_config_write(
	pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t value
){
	struct brcmstb_pcie*pcie=host->sysdata;
	uintn_t flags;
	void*address=NULL;
	int r;
	if(!pcie)return EINVAL;
	flags=spinlock_lock_irqsave(&pcie->config_lock);
	r=config_address(pcie,bus,devfn,where,size,&address);
	if(!r)switch(size){
		case 1:mmio_write8(address,value);break;
		case 2:mmio_write16(address,value);break;
		case 4:mmio_write32(address,value);break;
	}
	spinlock_unlock_irqrestore(&pcie->config_lock,flags);
	return r;
}

static void update_register(
	struct brcmstb_pcie*pcie,unsigned offset,uint32_t clear,uint32_t set
){
	uint32_t value=mmio_read32(pcie->base+offset);
	value=(value&~clear)|set;
	mmio_write32(pcie->base+offset,value);
}

static int program_outbound_window(
	struct brcmstb_pcie*pcie,unsigned index,const struct pci_window*window
){
	uint64_t cpu_mb,limit_mb;
	uint32_t value;
	if(index>=PCIE_OUT_WIN_COUNT)RET(E2BIG);
	if((window->cpu_start&(PCIE_OUT_WIN_GRANULARITY-1))||
	   (window->size&(PCIE_OUT_WIN_GRANULARITY-1))||
	   window->cpu_start>UINT64_MAX-window->size)RET(EINVAL);
	cpu_mb=window->cpu_start>>20;
	limit_mb=(window->cpu_start+window->size-1)>>20;
	if(cpu_mb>0xfffff||limit_mb>0xfffff)RET(ERANGE);
	mmio_write32(pcie->base+PCIE_MISC_CPU_2_PCIE_MEM_WIN0_LO+index*8,
		(uint32_t)window->bus_start);
	mmio_write32(pcie->base+PCIE_MISC_CPU_2_PCIE_MEM_WIN0_LO+index*8+4,
		(uint32_t)(window->bus_start>>32));
	value=mmio_read32(
		pcie->base+PCIE_MISC_CPU_2_PCIE_WIN0_BASE_LIMIT+index*4
	);
	value&=~(0xfff0U|0xfff00000U);
	value|=(uint32_t)(cpu_mb&0xfff)<<4;
	value|=(uint32_t)(limit_mb&0xfff)<<20;
	mmio_write32(
		pcie->base+PCIE_MISC_CPU_2_PCIE_WIN0_BASE_LIMIT+index*4,value
	);
	value=mmio_read32(
		pcie->base+PCIE_MISC_CPU_2_PCIE_WIN0_BASE_HI+index*8
	);
	value=(value&~0xffU)|((cpu_mb>>12)&0xff);
	mmio_write32(
		pcie->base+PCIE_MISC_CPU_2_PCIE_WIN0_BASE_HI+index*8,value
	);
	value=mmio_read32(
		pcie->base+PCIE_MISC_CPU_2_PCIE_WIN0_LIMIT_HI+index*8
	);
	value=(value&~0xffU)|((limit_mb>>12)&0xff);
	mmio_write32(
		pcie->base+PCIE_MISC_CPU_2_PCIE_WIN0_LIMIT_HI+index*8,value
	);
	return 0;
}

static int program_inbound_window(struct brcmstb_pcie*pcie){
	uint64_t size=roundup_power_of_two(pcie->dma_size);
	unsigned encoding,scb_size;
	uint32_t value;
	if(!size||pcie->dma_cpu_start!=0||(pcie->dma_bus_start&(size-1))||
	   (pcie->dma_bus_start<(1ULL<<32)&&pcie->dma_bus_start>(1ULL<<31)))
		RET(EINVAL);
	encoding=encode_inbound_size(size);
	if(!encoding)RET(ERANGE);
	scb_size=log2_power_of_two(size);
	if(scb_size<15||scb_size-15>0x1f)RET(ERANGE);
	/* BAR1 is the deprecated internal-register aperture. */
	mmio_write32(pcie->base+PCIE_MISC_RC_BAR1_CONFIG_LO,0);
	mmio_write32(pcie->base+PCIE_MISC_RC_BAR1_CONFIG_LO+4,0);
	/* BCM2711 uses BAR2 as the single inbound view of system memory. */
	value=(uint32_t)pcie->dma_bus_start&~PCIE_RC_BAR_SIZE_MASK;
	value|=encoding;
	mmio_write32(pcie->base+PCIE_MISC_RC_BAR1_CONFIG_LO+8,value);
	mmio_write32(pcie->base+PCIE_MISC_RC_BAR1_CONFIG_LO+12,
		(uint32_t)(pcie->dma_bus_start>>32));
	/* BAR3 aliases BAR2 with selectable endian conversion; keep it off. */
	mmio_write32(pcie->base+PCIE_MISC_RC_BAR1_CONFIG_LO+16,0);
	mmio_write32(pcie->base+PCIE_MISC_RC_BAR1_CONFIG_LO+20,0);
	value=mmio_read32(pcie->base+PCIE_MISC_MISC_CTRL);
	value&=~PCIE_MISC_CTRL_SCB0_SIZE;
	value|=(uint32_t)(scb_size-15)<<27;
	mmio_write32(pcie->base+PCIE_MISC_MISC_CTRL,value);
	return 0;
}

static uint32_t mdio_packet(unsigned port,unsigned reg,bool read){
	return ((port<<16)&MDIO_PORT_MASK)|((port>>4)?MDIO_PORT_EXT_MASK:0)|
		(reg&MDIO_REGAD_MASK)|(read?MDIO_CMD_READ:0);
}

static int mdio_read(struct brcmstb_pcie*pcie,unsigned port,unsigned reg,uint32_t*out){
	uint32_t value=0;
	mmio_write32(pcie->base+PCIE_RC_DL_MDIO_ADDR,mdio_packet(port,reg,true));
	(void)mmio_read32(pcie->base+PCIE_RC_DL_MDIO_ADDR);
	for(unsigned i=0;i<10;i++){
		value=mmio_read32(pcie->base+PCIE_RC_DL_MDIO_RD_DATA);
		if(value&MDIO_DATA_DONE){*out=value&MDIO_DATA_MASK;return 0;}
		usleep(10);
	}
	RET(ETIMEDOUT);
}

static int mdio_write(
	struct brcmstb_pcie*pcie,unsigned port,unsigned reg,uint16_t data
){
	mmio_write32(pcie->base+PCIE_RC_DL_MDIO_ADDR,mdio_packet(port,reg,false));
	(void)mmio_read32(pcie->base+PCIE_RC_DL_MDIO_ADDR);
	mmio_write32(pcie->base+PCIE_RC_DL_MDIO_WR_DATA,MDIO_DATA_DONE|data);
	for(unsigned i=0;i<10;i++){
		if(!(mmio_read32(pcie->base+PCIE_RC_DL_MDIO_WR_DATA)&MDIO_DATA_DONE))
			return 0;
		usleep(10);
	}
	RET(ETIMEDOUT);
}

static int enable_ssc(struct brcmstb_pcie*pcie){
	uint32_t value;
	CHKRET(mdio_write(pcie,0,SSC_SET_ADDR,SSC_REGS_ADDR));
	CHKRET(mdio_read(pcie,0,SSC_CONTROL,&value));
	value|=SSC_CONTROL_OVERRIDE_EN|SSC_CONTROL_OVERRIDE_VAL;
	CHKRET(mdio_write(pcie,0,SSC_CONTROL,value));
	usleep(1000);
	CHKRET(mdio_read(pcie,0,SSC_STATUS,&value));
	return (value&(SSC_STATUS_ENABLE|SSC_STATUS_PLL_LOCK))==
		(SSC_STATUS_ENABLE|SSC_STATUS_PLL_LOCK)?0:EIO;
}

static int setup_controller(struct brcmstb_pcie*pcie){
	uint32_t value;
	unsigned outbound=0;
	/* Assert the bridge and endpoint resets even if firmware left them open. */
	update_register(pcie,PCIE_RGR1_SW_INIT_1,
		PCIE_SW_INIT_GENERIC|PCIE_SW_INIT_PERST,
		PCIE_SW_INIT_GENERIC|PCIE_SW_INIT_PERST);
	usleep(100);
	update_register(pcie,PCIE_RGR1_SW_INIT_1,PCIE_SW_INIT_GENERIC,0);
	update_register(pcie,PCIE_MISC_HARD_DEBUG,PCIE_HARD_DEBUG_SERDES_IDDQ,0);
	usleep(100);
	value=mmio_read32(pcie->base+PCIE_MISC_MISC_CTRL);
	value&=~PCIE_MISC_CTRL_MAX_BURST_SIZE;
	value|=PCIE_MISC_CTRL_RCB_64B_MODE|PCIE_MISC_CTRL_RCB_MPS_MODE|
		PCIE_MISC_CTRL_SCB_ACCESS_EN|PCIE_MISC_CTRL_CFG_READ_UR_MODE;
	mmio_write32(pcie->base+PCIE_MISC_MISC_CTRL,value);
	CHKRET(program_inbound_window(pcie));
	if(!(mmio_read32(pcie->base+PCIE_MISC_PCIE_STATUS)&PCIE_STATUS_PCIE_PORT))
		RET(EINVAL);
	for(unsigned i=0;i<pcie->host.window_count;i++){
		const struct pci_window*w=&pcie->host.windows[i];
		if(!(w->flags&PCI_RESOURCE_MEM))continue;
		if(outbound>=PCIE_OUT_WIN_COUNT)RET(E2BIG);
		CHKRET(program_outbound_window(pcie,outbound++,w));
	}
	value=mmio_read32(pcie->base+PCIE_RC_CFG_VENDOR_SPECIFIC_REG1);
	value&=~0xcU;
	mmio_write32(pcie->base+PCIE_RC_CFG_VENDOR_SPECIFIC_REG1,value);
	value=mmio_read32(pcie->base+PCIE_RC_CFG_PRIV1_ID_VAL3);
	value=(value&~0x00ffffffU)|PCIE_CLASS_BRIDGE;
	mmio_write32(pcie->base+PCIE_RC_CFG_PRIV1_ID_VAL3,value);
	return 0;
}

static int start_link(struct brcmstb_pcie*pcie){
	update_register(pcie,PCIE_RGR1_SW_INIT_1,PCIE_SW_INIT_PERST,0);
	msleep(100);
	for(unsigned waited=0;waited<100;waited+=5){
		if(brcmstb_link_up(pcie))goto linked;
		msleep(5);
	}
	RET(ENODEV);
	linked:
	if(pcie->enable_ssc&&enable_ssc(pcie)!=0)
		dev_warn(pcie->host.dev,"failed to enable spread-spectrum clocking");
	return 0;
}

static int brcmstb_probe(device*dev){
	struct brcmstb_pcie*pcie;
	fdt tree;
	uint32_t revision,status;
	int r;
	if(unlikely(!dev||!dev->data||!dev->res))RET(EINVAL);
	pcie=dev->data,tree=of_node_get_fdt(&dev->of);
	if(unlikely(!tree))RET(ENODEV);
	pcie->base=(uint8_t*)(uintptr_t)dev->res->base;
	pcie->mmio_size=dev->res->length;
	if(!pcie->base||pcie->mmio_size<0x9310)RET(EINVAL);
	spinlock_init(&pcie->config_lock);
	pcie->enable_ssc=property_present(tree,dev->of.node,"brcm,enable-ssc");
	CHKRET(parse_bus_and_domain(pcie,tree,dev->of.node));
	CHKRET(parse_ranges(pcie,tree,dev->of.node));
	CHKRET(parse_dma_ranges(pcie,tree,dev->of.node));
	pcie->host.dev=dev,pcie->host.sysdata=pcie;
	pcie->host.ops.read=brcmstb_config_read;
	pcie->host.ops.write=brcmstb_config_write;
	pcie->host.of_fdt=tree,pcie->host.of_node=dev->of.node;
	CHKRET(setup_controller(pcie));
	if((r=start_link(pcie))!=0){
		dev_warn(dev,"PCIe link did not come up");
		return r;
	}
	revision=mmio_read32(pcie->base+PCIE_MISC_REVISION)&0xffff;
	status=mmio_read16(pcie->base+0x00ac+0x12);
	CHKRET(pci_register_host_bridge(&pcie->host));
	dev_info(dev,"BCM2711 PCIe rev %x link up, gen %u x%u, domain %u",
		revision,status&0xf,(status>>4)&0x3f,pcie->host.domain.number);
	return 0;
}

int brcmstb_pcie_selftest(void){
	struct brcmstb_pcie pcie={0};
	void*address=NULL;
	int failed=0;
	pcie.mmio_size=0x9310;
	pcie.host.bus_start=0,pcie.host.bus_end=1;
	if(!(pcie.base=zalloc(pcie.mmio_size)))RET(ENOMEM);
	if(encode_inbound_size(1ULL<<12)!=0x1c||
	   encode_inbound_size(1ULL<<15)!=0x1f||
	   encode_inbound_size(1ULL<<16)!=1||
	   encode_inbound_size(1ULL<<32)!=17||
	   encode_inbound_size(3ULL<<30)!=0)failed++;
	if(config_address(&pcie,0,0,4092,4,&address)!=0||
	   address!=pcie.base+4092||
	   config_address(&pcie,0,1,0,4,&address)!=ENODEV||
	   config_address(&pcie,0,0,3,2,&address)!=EINVAL||
	   config_address(&pcie,2,0,0,4,&address)!=EINVAL||
	   config_address(&pcie,1,0x10,4,4,&address)!=ENODEV)failed++;
	mmio_write32(pcie.base+PCIE_MISC_PCIE_STATUS,
		PCIE_STATUS_PHYLINKUP|PCIE_STATUS_DL_ACTIVE);
	if(config_address(&pcie,1,0x10,4,4,&address)!=0||
	   address!=pcie.base+PCIE_EXT_CFG_DATA+4||
	   mmio_read32(pcie.base+PCIE_EXT_CFG_INDEX)!=
		((1U<<20)|(0x10U<<12)))failed++;
	pcie.dma_size=3ULL<<30;
	if(program_inbound_window(&pcie)!=0||
	   (mmio_read32(pcie.base+PCIE_MISC_RC_BAR1_CONFIG_LO+8)&
		PCIE_RC_BAR_SIZE_MASK)!=17||
	   (mmio_read32(pcie.base+PCIE_MISC_MISC_CTRL)&
		PCIE_MISC_CTRL_SCB0_SIZE)!=(17U<<27))failed++;
	free(pcie.base);
	return failed?EIO:0;
}

static of_match brcmstb_pcie_of_match[]={
	{"brcm,bcm2711-pcie",NULL},
	{NULL,NULL},
};

static driver brcmstb_pcie_driver={
	.id="brcmstb-pcie",
	.name="Broadcom BCM2711 PCIe host bridge",
	.type=DRIVER_BUS,
	.data_size=sizeof(struct brcmstb_pcie),
	.probe=brcmstb_probe,
	.of=brcmstb_pcie_of_match,
	.features={.mmio=true,.translatable=true,.irq=true},
};

REGISTER_DRIVER(brcmstb_pcie_driver);
