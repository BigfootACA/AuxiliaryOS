/* SPDX-License-Identifier: GPL-2.0 */
/* Rockchip DesignWare PCIe root-port setup and configuration-space access. */

#include "rockchip-dw-pcie.h"

static void rk_pcie_dbi_ro_write(rockchip_dw_pcie*pcie,bool enable){
	uint32_t value=rk_pcie_dbi_read32(pcie,PCIE_MISC_CONTROL_1);
	if(enable)value|=PCIE_DBI_RO_WR_EN;
	else value&=~PCIE_DBI_RO_WR_EN;
	rk_pcie_dbi_write32(pcie,PCIE_MISC_CONTROL_1,value);
}

static unsigned rk_pcie_find_capability(rockchip_dw_pcie*pcie,uint8_t id){
	uint64_t seen=0;
	uint8_t position;
	if(!(mmio_read16(pcie->dbi+PCI_STATUS)&PCI_STATUS_CAP_LIST))return 0;
	position=mmio_read8(pcie->dbi+PCI_CAPABILITY_LIST);
	for(unsigned ttl=0;ttl<48&&position;ttl++){
		uint16_t header;
		position&=~3U;
		if(position<0x40||position>0xfc||(seen&BIT(position>>2)))return 0;
		seen|=BIT(position>>2);
		header=mmio_read16(pcie->dbi+position);
		if((header&0xffU)==id)return position;
		position=(uint8_t)(header>>8);
	}
	return 0;
}

static unsigned rk_pcie_find_ext_capability(rockchip_dw_pcie*pcie,uint16_t id){
	unsigned position=0x100;
	for(unsigned ttl=0;ttl<256&&position+4<=MIN(pcie->dbi_size,(size_t)4096);ttl++){
		uint32_t header=rk_pcie_dbi_read32(pcie,position);
		if((header&0xffffU)==0||(header&0xffffU)==0xffffU)return 0;
		if((header&0xffffU)==id)return position;
		position=(header>>20)&0xffcU;
		if(position<0x100||position>0xffc)return 0;
	}
	return 0;
}

static void rk_pcie_remove_capability(rockchip_dw_pcie*pcie,uint8_t id){
	uint8_t position=mmio_read8(pcie->dbi+PCI_CAPABILITY_LIST);
	uint8_t previous=0;
	uint64_t seen=0;
	for(unsigned ttl=0;ttl<48&&position;ttl++){
		uint16_t header;
		position&=~3U;
		if(position<0x40||position>0xfc||(seen&BIT(position>>2)))return;
		seen|=BIT(position>>2);
		header=mmio_read16(pcie->dbi+position);
		if((header&0xffU)==id){
			uint8_t next=(uint8_t)(header>>8);
			mmio_write8(pcie->dbi+(previous?previous+1:PCI_CAPABILITY_LIST),next);
			return;
		}
		previous=position;
		position=(uint8_t)(header>>8);
	}
}

int rk_pcie_setup_root(rockchip_dw_pcie*pcie,bool internal_msi){
	unsigned capability;
	unsigned l1ss;
	uint32_t value;
	if(pcie->dbi_size<PCIE_DBI2_OFFSET+PCI_BASE_ADDRESS_0+8||pcie->dbi_size<PCIE_MISC_CONTROL_1+4)return EFAULT;
	rk_pcie_dbi_ro_write(pcie,true);
	capability=rk_pcie_find_capability(pcie,PCI_CAP_ID_EXP);
	if(!capability){
		rk_pcie_dbi_ro_write(pcie,false);
		return ENODEV;
	}
	value=rk_pcie_dbi_read32(pcie,capability+PCI_EXP_LNKCAP);
	value|=PCI_EXP_LNKCAP_ASPM_L0S;
	value=(value&~PCI_EXP_LNKCAP_MLW)|(pcie->num_lanes<<4);
	if(pcie->max_link_speed)value=(value&~PCI_EXP_LNKCAP_SLS)|pcie->max_link_speed;
	rk_pcie_dbi_write32(pcie,capability+PCI_EXP_LNKCAP,value);
	if(pcie->max_link_speed){
		value=rk_pcie_dbi_read32(pcie,capability+PCI_EXP_LNKCTL2);
		value=(value&~PCI_EXP_LNKCAP_SLS)|pcie->max_link_speed;
		rk_pcie_dbi_write32(pcie,capability+PCI_EXP_LNKCTL2,value);
	}
	value=rk_pcie_dbi_read32(pcie,PCIE_PORT_AFR);
	value=(value&~0x00ffff00U)|0x00ffff00U;
	rk_pcie_dbi_write32(pcie,PCIE_PORT_AFR,value);
	value=rk_pcie_dbi_read32(pcie,PCIE_PORT_LINK_CONTROL);
	value&=~(PCIE_PORT_FAST_LINK_MODE|PCIE_PORT_LINK_MODE_MASK);
	value|=PCIE_PORT_DLL_LINK_EN|((pcie->num_lanes*2U-1U)<<16);
	rk_pcie_dbi_write32(pcie,PCIE_PORT_LINK_CONTROL,value);
	value=rk_pcie_dbi_read32(pcie,PCIE_LINK_WIDTH_SPEED_CONTROL);
	value&=~(PCIE_LINK_WIDTH_MASK|0xffU);
	value|=(pcie->num_lanes<<8)|0xffU|PCIE_SPEED_CHANGE;
	rk_pcie_dbi_write32(pcie,PCIE_LINK_WIDTH_SPEED_CONTROL,value);
	value=rk_pcie_dbi_read32(pcie,PCI_PRIMARY_BUS);
	value=(value&0xff000000U)|pcie->host.bus_start|((uint32_t)(pcie->host.bus_start+1U)<<8)|((uint32_t)pcie->host.bus_end<<16);
	rk_pcie_dbi_write32(pcie,PCI_PRIMARY_BUS,value);
	value=rk_pcie_dbi_read32(pcie,PCI_COMMAND);
	value=(value&0xffff0000U)|PCI_COMMAND_IO|PCI_COMMAND_MEMORY|PCI_COMMAND_MASTER|PCI_COMMAND_SERR;
	rk_pcie_dbi_write32(pcie,PCI_COMMAND,value);
	mmio_write16(pcie->dbi+0x0a,PCI_CLASS_BRIDGE_PCI);
	value=rk_pcie_dbi_read32(pcie,PCI_INTERRUPT_LINE);
	value=(value&0xffff00ffU)|0x00000100U;
	rk_pcie_dbi_write32(pcie,PCI_INTERRUPT_LINE,value);
	rk_pcie_dbi_write32(pcie,PCI_BASE_ADDRESS_0,4);
	rk_pcie_dbi_write32(pcie,PCI_BASE_ADDRESS_0+4,0);
	mmio_write32(pcie->dbi+PCIE_DBI2_OFFSET+PCI_BASE_ADDRESS_0,0);
	mmio_write32(pcie->dbi+PCIE_DBI2_OFFSET+PCI_BASE_ADDRESS_0+4,0);
	rk_pcie_dbi_write32(pcie,PCI_BASE_ADDRESS_0,0);
	if(!pcie->supports_clkreq&&(l1ss=rk_pcie_find_ext_capability(pcie,PCI_EXT_CAP_ID_L1SS))!=0){
		value=rk_pcie_dbi_read32(pcie,l1ss+PCI_L1SS_CAP);
		value&=~PCI_L1SS_CAP_SUPPORT_MASK;
		rk_pcie_dbi_write32(pcie,l1ss+PCI_L1SS_CAP,value);
	}
	if(internal_msi){
		rk_pcie_remove_capability(pcie,PCI_CAP_ID_MSI);
		rk_pcie_remove_capability(pcie,PCI_CAP_ID_MSIX);
	}
	rk_pcie_dbi_ro_write(pcie,false);
	return 0;
}

void rk_pcie_configure_apb(rockchip_dw_pcie*pcie){
	rk_pcie_apb_write(pcie,PCIE_CLIENT_HOT_RESET_CTRL,rk_pcie_wm16(PCIE_CLIENT_LTSSM_ENHANCE,PCIE_CLIENT_LTSSM_ENHANCE));
	rk_pcie_apb_write(pcie,PCIE_CLIENT_GENERAL_CON,rk_pcie_wm16(PCIE_CLIENT_MODE_MASK,PCIE_CLIENT_MODE_RC));
	if(pcie->supports_clkreq)
		rk_pcie_apb_write(pcie,PCIE_CLIENT_POWER_CON,rk_pcie_wm16(PCIE_CLIENT_CLKREQ_READY,PCIE_CLIENT_CLKREQ_READY));
	else rk_pcie_apb_write(
		pcie,PCIE_CLIENT_POWER_CON,
		rk_pcie_wm16(PCIE_CLIENT_CLKREQ_READY|PCIE_CLIENT_CLKREQ_PULL_MASK,PCIE_CLIENT_CLKREQ_PULL_DOWN)
	);
}

bool rk_pcie_link_up(rockchip_dw_pcie*pcie){
	return (mmio_read32(pcie->apb+PCIE_CLIENT_LTSSM_STATUS)&PCIE_CLIENT_LINKUP_MASK)==PCIE_CLIENT_LINKUP;
}

static int rk_pcie_config_validate(rockchip_dw_pcie*pcie,uint8_t bus,uint8_t devfn,unsigned where,unsigned size){
	if(bus<pcie->host.bus_start||bus>pcie->host.bus_end||where>=4096||size>4096-where||(size!=1&&size!=2&&size!=4)||(where&(size-1)))return EINVAL;
	if(bus==pcie->host.bus_start)return devfn?ENODEV:0;
	if(!rk_pcie_link_up(pcie))return ENODEV;
	return 0;
}

static int rk_pcie_config_child(
	rockchip_dw_pcie*pcie,uint8_t bus,uint8_t devfn,unsigned where,
	unsigned size,bool write,uint32_t*value
){
	uint64_t target=((uint64_t)bus<<24)|((uint64_t)PCI_SLOT(devfn)<<19)|((uint64_t)PCI_FUNC(devfn)<<16);
	uint32_t type=bus==(uint8_t)(pcie->host.bus_start+1U)?PCIE_ATU_TYPE_CFG0:PCIE_ATU_TYPE_CFG1;
	uintn_t flags=spinlock_lock_irqsave(&pcie->config_lock);
	int r;
	r=rk_pcie_program_atu(pcie,0,type,pcie->cfg_res->real,target,pcie->cfg_res->length);
	if(!r){
		void*address=pcie->cfg+where;
		if(write)switch(size){
			case 1:mmio_write8(address,(uint8_t)*value);break;
			case 2:mmio_write16(address,(uint16_t)*value);break;
			case 4:mmio_write32(address,*value);break;
		}else switch(size){
			case 1:*value=mmio_read8(address);break;
			case 2:*value=mmio_read16(address);break;
			case 4:*value=mmio_read32(address);break;
		}
	}
	if(pcie->shared_io){
		int restore=rk_pcie_program_window(pcie,0,pcie->shared_io);
		if(!r)r=restore;
	}
	spinlock_unlock_irqrestore(&pcie->config_lock,flags);
	return r;
}

int rk_pcie_config_read(
	pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t*value
){
	rockchip_dw_pcie*pcie=host?host->sysdata:NULL;
	int r;
	if(!pcie||!value)return EINVAL;
	*value=UINT32_MAX;
	if((r=rk_pcie_config_validate(pcie,bus,devfn,where,size))!=0)return r;
	if(bus!=host->bus_start)return rk_pcie_config_child(pcie,bus,devfn,where,size,false,value);
	if(where>pcie->dbi_size||size>pcie->dbi_size-where)return EFAULT;
	switch(size){
		case 1:*value=mmio_read8(pcie->dbi+where);break;
		case 2:*value=mmio_read16(pcie->dbi+where);break;
		case 4:*value=mmio_read32(pcie->dbi+where);break;
	}
	return 0;
}

int rk_pcie_config_write(
	pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t value
){
	rockchip_dw_pcie*pcie=host?host->sysdata:NULL;
	int r;
	if(!pcie)return EINVAL;
	if((r=rk_pcie_config_validate(pcie,bus,devfn,where,size))!=0)return r;
	if(bus!=host->bus_start)return rk_pcie_config_child(pcie,bus,devfn,where,size,true,&value);
	if(where>pcie->dbi_size||size>pcie->dbi_size-where)return EFAULT;
	switch(size){
		case 1:mmio_write8(pcie->dbi+where,(uint8_t)value);break;
		case 2:mmio_write16(pcie->dbi+where,(uint16_t)value);break;
		case 4:mmio_write32(pcie->dbi+where,value);break;
	}
	return 0;
}
