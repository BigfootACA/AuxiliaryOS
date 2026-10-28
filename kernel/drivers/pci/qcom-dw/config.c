/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm DesignWare PCIe root-port and configuration-space operations. */

#include "qcom-dw-pcie.h"

unsigned qcom_pcie_find_capability(qcom_pcie*pcie,uint8_t id){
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

static void qcom_pcie_remove_capability(qcom_pcie*pcie,uint8_t id){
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
			mmio_write8(pcie->dbi+(previous?previous+1U:PCI_CAPABILITY_LIST),next);
			return;
		}
		previous=position;
		position=(uint8_t)(header>>8);
	}
}

int qcom_pcie_setup_root(qcom_pcie*pcie){
	unsigned capability;
	uint32_t value;
	if(pcie->dbi_size<PCIE_MISC_CONTROL_1+4U)return EFAULT;
	qcom_pcie_dbi_ro_write(pcie,true);
	capability=qcom_pcie_find_capability(pcie,PCI_CAP_ID_EXP);
	if(!capability){
		qcom_pcie_dbi_ro_write(pcie,false);
		return ENODEV;
	}
	value=qcom_pcie_dbi_read32(pcie,capability+PCI_EXP_LNKCAP);
	if(!pcie->num_lanes)pcie->num_lanes=(value&PCI_EXP_LNKCAP_MLW)>>4;
	if(!pcie->max_link_speed)pcie->max_link_speed=value&PCI_EXP_LNKCAP_SLS;
	if(!pcie->num_lanes||pcie->num_lanes>16||(pcie->num_lanes&(pcie->num_lanes-1))||
		!pcie->max_link_speed||pcie->max_link_speed>6){
		qcom_pcie_dbi_ro_write(pcie,false);
		return EINVAL;
	}
	value=(value&~PCI_EXP_LNKCAP_MLW)|(pcie->num_lanes<<4);
	if(pcie->max_link_speed)value=(value&~PCI_EXP_LNKCAP_SLS)|pcie->max_link_speed;
	if(pcie->cfg->no_l0s)value&=~PCI_EXP_LNKCAP_ASPM_L0S;
	qcom_pcie_dbi_write32(pcie,capability+PCI_EXP_LNKCAP,value);
	if(pcie->max_link_speed){
		value=qcom_pcie_dbi_read32(pcie,capability+PCI_EXP_LNKCTL2);
		value=(value&~PCI_EXP_LNKCAP_SLS)|pcie->max_link_speed;
		qcom_pcie_dbi_write32(pcie,capability+PCI_EXP_LNKCTL2,value);
	}
	value=qcom_pcie_dbi_read32(pcie,capability+PCI_EXP_SLTCAP);
	qcom_pcie_dbi_write32(pcie,capability+PCI_EXP_SLTCAP,value|PCI_EXP_SLTCAP_NCCS);
	value=qcom_pcie_dbi_read32(pcie,PCIE_PORT_AFR);
	qcom_pcie_dbi_write32(pcie,PCIE_PORT_AFR,(value&~0x00ffff00U)|0x00ffff00U);
	value=qcom_pcie_dbi_read32(pcie,PCIE_PORT_LINK_CONTROL);
	value&=~(PCIE_PORT_FAST_LINK_MODE|PCIE_PORT_LINK_MODE_MASK);
	value|=PCIE_PORT_DLL_LINK_EN|((pcie->num_lanes*2U-1U)<<16);
	qcom_pcie_dbi_write32(pcie,PCIE_PORT_LINK_CONTROL,value);
	value=qcom_pcie_dbi_read32(pcie,PCIE_LINK_WIDTH_SPEED_CONTROL);
	value&=~(PCIE_LINK_WIDTH_MASK|0xffU);
	value|=(pcie->num_lanes<<8)|0xffU|PCIE_SPEED_CHANGE;
	qcom_pcie_dbi_write32(pcie,PCIE_LINK_WIDTH_SPEED_CONTROL,value);
	value=qcom_pcie_dbi_read32(pcie,PCI_PRIMARY_BUS);
	value=(value&0xff000000U)|pcie->host.bus_start|
		((uint32_t)MIN((unsigned)pcie->host.bus_start+1U,UINT8_MAX)<<8)|
		((uint32_t)pcie->host.bus_end<<16);
	qcom_pcie_dbi_write32(pcie,PCI_PRIMARY_BUS,value);
	value=qcom_pcie_dbi_read32(pcie,PCI_COMMAND);
	value=(value&0xffff0000U)|PCI_COMMAND_IO|PCI_COMMAND_MEMORY|PCI_COMMAND_MASTER|PCI_COMMAND_SERR;
	qcom_pcie_dbi_write32(pcie,PCI_COMMAND,value);
	mmio_write16(pcie->dbi+0x0aU,PCI_CLASS_BRIDGE_PCI);
	value=qcom_pcie_dbi_read32(pcie,PCI_INTERRUPT_LINE);
	qcom_pcie_dbi_write32(pcie,PCI_INTERRUPT_LINE,(value&0xffff00ffU)|0x00000100U);
	qcom_pcie_remove_capability(pcie,PCI_CAP_ID_MSIX);
	qcom_pcie_dbi_ro_write(pcie,false);
	return 0;
}

bool qcom_pcie_link_up(qcom_pcie*pcie){
	unsigned capability;
	if(!pcie||!pcie->dbi)return false;
	if(pcie->cfg&&pcie->cfg->downstream_binding&&pcie->elbi&&pcie->elbi_size>=ELBI_SYS_STTS+4)
		if(!(mmio_read32(pcie->elbi+ELBI_SYS_STTS)&BIT(10)))return false;
	capability=qcom_pcie_find_capability(pcie,PCI_CAP_ID_EXP);
	if(!capability)return false;
	return !!(mmio_read16(pcie->dbi+capability+PCI_EXP_LNKSTA)&PCI_EXP_LNKSTA_DLLLA);
}

static uint32_t qcom_pcie_link_speed_bw(unsigned speed){
	uint32_t encoded_mbps;
	switch(speed){
		case 1:encoded_mbps=2500U*8U/10U;break;
		case 2:encoded_mbps=5000U*8U/10U;break;
		case 3:encoded_mbps=8000U*128U/130U;break;
		case 4:encoded_mbps=16000U*128U/130U;break;
		case 5:encoded_mbps=32000U*128U/130U;break;
		case 6:encoded_mbps=64000U;break;
		default:return 0;
	}
	return encoded_mbps*1000U/8U;
}

void qcom_pcie_interconnect_release(qcom_pcie*pcie){
	if(!pcie)return;
	icc_put(pcie->icc_cpu);
	pcie->icc_cpu=NULL;
	icc_put(pcie->icc_mem);
	pcie->icc_mem=NULL;
}

int qcom_pcie_interconnect_init(qcom_pcie*pcie){
	const char*name;
	int r;
	if(unlikely(!pcie||!pcie->dev))return EINVAL;
	if(!qcom_pcie_property_present(pcie,"interconnects"))return 0;
	name=pcie->cfg->downstream_binding?"icc_path":"pcie-mem";
	pcie->icc_mem=icc_get(pcie->dev,name);
	if(!pcie->icc_mem)return qcom_pcie_resource_error(pcie,"interconnect",name,errno?:ENODEV);
	if(pcie->cfg->downstream_binding){
		r=icc_set_bw(pcie->icc_mem,500,800);
		if(r){
			qcom_pcie_resource_error(pcie,"interconnect vote",name,r);
			goto fail;
		}
		return 0;
	}
	pcie->icc_cpu=icc_get(pcie->dev,"cpu-pcie");
	if(!pcie->icc_cpu){
		r=qcom_pcie_resource_error(pcie,"interconnect","cpu-pcie",errno?:ENODEV);
		goto fail;
	}
	if((r=icc_set_bw(pcie->icc_mem,0,qcom_pcie_link_speed_bw(1)))!=0){
		qcom_pcie_resource_error(pcie,"interconnect vote","pcie-mem",r);
		goto fail;
	}
	if((r=icc_set_bw(pcie->icc_cpu,0,1))!=0){
		qcom_pcie_resource_error(pcie,"interconnect vote","cpu-pcie",r);
		goto fail;
	}
	return 0;
fail:
	qcom_pcie_interconnect_release(pcie);
	return r;
}

int qcom_pcie_interconnect_update(qcom_pcie*pcie){
	uint64_t bandwidth;
	uint16_t status;
	uint32_t per_lane;
	unsigned capability;
	unsigned speed;
	unsigned width;
	if(!pcie||!pcie->icc_mem)return 0;
	if(pcie->cfg->downstream_binding)return 0;
	if(!qcom_pcie_link_up(pcie))return 0;
	capability=qcom_pcie_find_capability(pcie,PCI_CAP_ID_EXP);
	if(!capability)return 0;
	status=mmio_read16(pcie->dbi+capability+PCI_EXP_LNKSTA);
	speed=status&PCI_EXP_LNKSTA_CLS;
	width=(status&PCI_EXP_LNKSTA_NLW)>>PCI_EXP_LNKSTA_NLW_SHIFT;
	per_lane=qcom_pcie_link_speed_bw(speed);
	if(!width||!per_lane)return EPROTO;
	bandwidth=(uint64_t)per_lane*width;
	return icc_set_bw(pcie->icc_mem,0,(uint32_t)MIN(bandwidth,(uint64_t)UINT32_MAX));
}

static int qcom_pcie_config_validate(qcom_pcie*pcie,uint8_t bus,uint8_t devfn,unsigned where,unsigned size){
	if(bus<pcie->host.bus_start||bus>pcie->host.bus_end||where>=4096U||size>4096U-where)return EINVAL;
	if((size!=1&&size!=2&&size!=4)||(where&(size-1U)))return EINVAL;
	if(!pcie->cfg->firmware_managed&&bus==pcie->host.bus_start)return devfn?ENODEV:0;
	if((!pcie->native_ecam||pcie->ecam_layout)&&!qcom_pcie_link_up(pcie))return ENODEV;
	/* The link below the root port carries one device; the rest is blocked. */
	if(!pcie->cfg->firmware_managed&&bus==pcie->host.bus_start+1U&&PCI_SLOT(devfn))return ENODEV;
	return 0;
}

static int qcom_pcie_config_ecam_address(qcom_pcie*pcie,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,uint8_t**address){
	uint64_t offset;
	if(!address)return EINVAL;
	offset=((uint64_t)(bus-pcie->host.bus_start)<<20)|((uint64_t)devfn<<12)|where;
	if(offset>pcie->config_size||size>pcie->config_size-offset)return EFAULT;
	*address=pcie->config+(size_t)offset;
	return 0;
}

static int qcom_pcie_config_child(
	qcom_pcie*pcie,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,bool write,uint32_t*value
){
	uint64_t target=((uint64_t)bus<<24)|((uint64_t)PCI_SLOT(devfn)<<19)|((uint64_t)PCI_FUNC(devfn)<<16);
	uint32_t type=bus==(uint8_t)(pcie->host.bus_start+1U)?PCIE_ATU_TYPE_CFG0:PCIE_ATU_TYPE_CFG1;
	uintn_t flags=spinlock_lock_irqsave(&pcie->config_lock);
	int r=qcom_pcie_program_atu(pcie,0,type,pcie->config_res->real,target,pcie->config_res->length);
	if(!r){
		void*address=pcie->config+where;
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
		int restore=qcom_pcie_program_window(pcie,0,pcie->shared_io);
		if(!r)r=restore;
	}
	spinlock_unlock_irqrestore(&pcie->config_lock,flags);
	return r;
}

int qcom_pcie_config_read(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,uint32_t*value){
	qcom_pcie*pcie=host?host->sysdata:NULL;
	uint8_t*address;
	int r;
	if(!pcie||!value)return EINVAL;
	*value=UINT32_MAX;
	if(__atomic_load_n(&pcie->link_down,__ATOMIC_ACQUIRE)){
		/* A vanished endpoint answers with all ones for the access size. */
		if(size==1)*value=UINT8_MAX;
		else if(size==2)*value=UINT16_MAX;
		return 0;
	}
	if((r=qcom_pcie_config_validate(pcie,bus,devfn,where,size))!=0)return r;
	if(!pcie->cfg->firmware_managed&&bus==host->bus_start){
		if(where>pcie->dbi_size||size>pcie->dbi_size-where)return EFAULT;
		address=pcie->dbi+where;
	}else if(pcie->native_ecam){
		if((r=qcom_pcie_config_ecam_address(pcie,bus,devfn,where,size,&address))!=0)return r;
	}else return qcom_pcie_config_child(pcie,bus,devfn,where,size,false,value);
	switch(size){
		case 1:*value=mmio_read8(address);break;
		case 2:*value=mmio_read16(address);break;
		case 4:*value=mmio_read32(address);break;
	}
	return 0;
}

int qcom_pcie_config_write(pci_host_bridge*host,uint8_t bus,uint8_t devfn,unsigned where,unsigned size,uint32_t value){
	qcom_pcie*pcie=host?host->sysdata:NULL;
	uint8_t*address;
	int r;
	if(!pcie)return EINVAL;
	if(__atomic_load_n(&pcie->link_down,__ATOMIC_ACQUIRE))return 0;
	if((r=qcom_pcie_config_validate(pcie,bus,devfn,where,size))!=0)return r;
	if(!pcie->cfg->firmware_managed&&bus==host->bus_start){
		if(where>pcie->dbi_size||size>pcie->dbi_size-where)return EFAULT;
		address=pcie->dbi+where;
	}else if(pcie->native_ecam){
		if((r=qcom_pcie_config_ecam_address(pcie,bus,devfn,where,size,&address))!=0)return r;
	}else return qcom_pcie_config_child(pcie,bus,devfn,where,size,true,&value);
	switch(size){
		case 1:mmio_write8(address,(uint8_t)value);break;
		case 2:mmio_write16(address,(uint16_t)value);break;
		case 4:mmio_write32(address,value);break;
	}
	return 0;
}
