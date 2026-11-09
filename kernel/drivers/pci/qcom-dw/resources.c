/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm DesignWare PCIe resources and IP-revision initialization. */

#include "qcom-dw-pcie.h"
#include <kernel/mm/memory.h>

int qcom_pcie_resource_error(qcom_pcie*pcie,const char*kind,const char*name,int error){
	if(error==EPROBE_DEFER)dev_debug(pcie->dev,"PCIe %s %s: probe deferred",kind,name);
	else dev_err(pcie->dev,"PCIe %s %s: %s (%d)",kind,name,strerror(error),error);
	return error;
}

int qcom_pcie_reset_error(qcom_pcie*pcie,const char*kind,unsigned index,int error){
	char*name=of_read_string_index(&pcie->dev->of,"reset-names",(int)index,NULL);
	int r=qcom_pcie_resource_error(pcie,kind,name?:"reset-names",error);
	free(name);
	return r;
}

/*
 * Qualcomm's boot firmware moves DBI to the start of the 64-bit window, where
 * it is the root bus's ECAM, and the iATU 256 MiB after it. An OS booted from
 * that firmware finds only this standard ECAM, never the device tree's 1 MiB
 * translated config window, so the same layout is built here.
 */
static int qcom_pcie_place_ecam(qcom_pcie*pcie,uint64_t ecam_size){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	struct pci_window*window=NULL;
	size_t elbi=0;
	if(!pcie->atu_res||ecam_size>ECAM_WINDOW_ALIGN)return ENODEV;
	if(pcie->elbi_res){
		elbi=(size_t)(pcie->elbi_res->real-pcie->dbi_res->real);
		if(pcie->elbi_res->real<pcie->dbi_res->real||elbi>ECAM_FUNCTION_SIZE||pcie->elbi_size>ECAM_FUNCTION_SIZE-elbi)return ENODEV;
	}
	for(unsigned i=0;i<pcie->host.window_count;i++){
		struct pci_window*candidate=&pcie->host.windows[i];
		if(!(candidate->flags&PCI_RESOURCE_MEM)||candidate->cpu_start!=candidate->bus_start)continue;
		if(candidate->cpu_start%ECAM_WINDOW_ALIGN||candidate->size<=ECAM_WINDOW_RESERVED)continue;
		window=candidate;
		break;
	}
	if(!window||window->cpu_start>UINTN_MAX-ECAM_WINDOW_RESERVED)return ENODEV;
	uint64_t ecam=window->cpu_start;
	pcie->ecam_mapping=mm_map_kernel_phy_mem((uintn_t)ecam,(size_t)ecam_size,MEM_MMIO,flags);
	if(!pcie->ecam_mapping)return errno?:ENOMEM;
	pcie->config=(uint8_t*)pcie->ecam_mapping;
	pcie->config_size=(size_t)ecam_size;
	pcie->atu_mapping=mm_map_kernel_phy_mem((uintn_t)(ecam+ECAM_WINDOW_ALIGN),pcie->atu_size,MEM_MMIO,flags);
	if(!pcie->atu_mapping)return errno?:ENOMEM;
	pcie->atu=(uint8_t*)pcie->atu_mapping;
	pcie->dbi=pcie->config;
	pcie->dbi_size=ECAM_FUNCTION_SIZE;
	if(pcie->elbi_res)pcie->elbi=pcie->dbi+elbi;
	pcie->dbi_phys=ecam;
	pcie->atu_phys=ecam+ECAM_WINDOW_ALIGN;
	window->cpu_start+=ECAM_WINDOW_RESERVED;
	window->bus_start+=ECAM_WINDOW_RESERVED;
	window->size-=ECAM_WINDOW_RESERVED;
	pcie->ecam_layout=true;
	pcie->native_ecam=true;
	pcie->host.ecam=ecam;
	return 0;
}

/* Downstream names describe the same regions; only the parser maps them. */
const char*qcom_pcie_resource_name(const qcom_pcie_cfg*cfg,qcom_pcie_resource_id id){
	bool downstream=cfg&&cfg->downstream_binding;
	switch(id){
		case QCOM_PCIE_RES_PARF:return "parf";
		case QCOM_PCIE_RES_PHY:return "phy";
		case QCOM_PCIE_RES_DBI:return downstream?"dm_core":"dbi";
		case QCOM_PCIE_RES_ELBI:return "elbi";
		case QCOM_PCIE_RES_ATU:return downstream?"iatu":"atu";
		case QCOM_PCIE_RES_CONFIG:return downstream?"conf":"config";
		case QCOM_PCIE_RES_MHI:return "mhi";
	}
	return NULL;
}

int qcom_pcie_map_resources(qcom_pcie*pcie){
	uint64_t bus_count;
	uint64_t required;
	if(pcie->cfg->firmware_managed){
		pcie->config_res=qcom_pcie_nth_resource(pcie->dev,0);
		if(!pcie->config_res||!pcie->config_res->base||pcie->config_res->length>SIZE_MAX)return ENODEV;
		pcie->config=(uint8_t*)(uintptr_t)pcie->config_res->base;
		pcie->config_size=(size_t)pcie->config_res->length;
		pcie->dbi=pcie->config;
		pcie->dbi_size=pcie->config_size;
	}else{
		#define RES(_id) qcom_pcie_named_resource(pcie->dev,qcom_pcie_resource_name(pcie->cfg,_id))
		pcie->parf_res=RES(QCOM_PCIE_RES_PARF);
		pcie->phy_res=RES(QCOM_PCIE_RES_PHY);
		pcie->dbi_res=RES(QCOM_PCIE_RES_DBI);
		pcie->elbi_res=RES(QCOM_PCIE_RES_ELBI);
		pcie->atu_res=RES(QCOM_PCIE_RES_ATU);
		pcie->config_res=RES(QCOM_PCIE_RES_CONFIG);
		pcie->mhi_res=RES(QCOM_PCIE_RES_MHI);
		#undef RES
		if(!pcie->parf_res||!pcie->dbi_res||!pcie->config_res)return ENODEV;
		if(!pcie->parf_res->base||!pcie->dbi_res->base||!pcie->config_res->base)return ENODEV;
		if(pcie->parf_res->length>SIZE_MAX||pcie->dbi_res->length>SIZE_MAX||pcie->config_res->length>SIZE_MAX)return ENODEV;
		pcie->parf=(uint8_t*)(uintptr_t)pcie->parf_res->base;
		pcie->dbi=(uint8_t*)(uintptr_t)pcie->dbi_res->base;
		pcie->config=(uint8_t*)(uintptr_t)pcie->config_res->base;
		pcie->parf_size=(size_t)pcie->parf_res->length;
		pcie->dbi_size=(size_t)pcie->dbi_res->length;
		pcie->config_size=(size_t)pcie->config_res->length;
		if(pcie->cfg->downstream_binding){
			if(!pcie->phy_res||!pcie->phy_res->base||pcie->phy_res->length>SIZE_MAX)return ENODEV;
			pcie->phy=(uint8_t*)(uintptr_t)pcie->phy_res->base;
			pcie->phy_size=(size_t)pcie->phy_res->length;
		}
		if(pcie->elbi_res){
			if(!pcie->elbi_res->base||pcie->elbi_res->length>SIZE_MAX)return EFAULT;
			pcie->elbi=(uint8_t*)(uintptr_t)pcie->elbi_res->base;
			pcie->elbi_size=(size_t)pcie->elbi_res->length;
		}
		if(pcie->atu_res){
			if(!pcie->atu_res->base||pcie->atu_res->length>SIZE_MAX)return EFAULT;
			pcie->atu=(uint8_t*)(uintptr_t)pcie->atu_res->base;
			pcie->atu_size=(size_t)pcie->atu_res->length;
		}
		if(pcie->mhi_res){
			if(!pcie->mhi_res->base||pcie->mhi_res->length>SIZE_MAX)return EFAULT;
			pcie->mhi=(uint8_t*)(uintptr_t)pcie->mhi_res->base;
			pcie->mhi_size=(size_t)pcie->mhi_res->length;
		}
	}
	if(pcie->config_size<4096U||pcie->dbi_size<PCI_CFG_SPACE_SIZE)return EFAULT;
	bus_count=(uint64_t)pcie->host.bus_end-pcie->host.bus_start+1U;
	required=bus_count<<20;
	pcie->dbi_phys=pcie->dbi_res?pcie->dbi_res->real:0;
	pcie->atu_phys=pcie->atu_res?pcie->atu_res->real:0;
	if(pcie->cfg->ecam_window&&pcie->config_size<required)return qcom_pcie_place_ecam(pcie,required);
	/* DWC config shift uses all eight bus bits; firmware owns its own layout. */
	pcie->native_ecam=pcie->config_size>=required&&
		(pcie->cfg->firmware_managed||!(pcie->config_res->real&(ECAM_WINDOW_ALIGN-1U)));
	if(pcie->cfg->firmware_managed&&!pcie->native_ecam)return EINVAL;
	pcie->host.ecam=pcie->native_ecam?pcie->config_res->real:0;
	return 0;
}

static void qcom_pcie_select_supply_names(qcom_pcie*pcie){
	if(pcie->cfg->downstream_binding){
		pcie->supply_names[pcie->supply_count++]="vreg-1.8";
		pcie->supply_names[pcie->supply_count++]="vreg-0.9";
		pcie->supply_names[pcie->supply_count++]="vreg-cx";
		pcie->supply_names[pcie->supply_count++]="gdsc-vdd";
		pcie->supply_names[pcie->supply_count++]="gdsc-phy-vdd";
		return;
	}
	switch(pcie->cfg->ip){
		case QCOM_PCIE_2_1_0:
			pcie->supply_names[pcie->supply_count++]="vdda";
			pcie->supply_names[pcie->supply_count++]="vdda_phy";
			pcie->supply_names[pcie->supply_count++]="vdda_refclk";
			break;
		case QCOM_PCIE_1_0_0:
			pcie->supply_names[pcie->supply_count++]="vdda";
			break;
		case QCOM_PCIE_2_3_2:
		case QCOM_PCIE_2_7_0:
		case QCOM_PCIE_1_9_0:
		case QCOM_PCIE_1_21_0:
		case QCOM_PCIE_1_34_0:
			pcie->supply_names[pcie->supply_count++]="vdda";
			pcie->supply_names[pcie->supply_count++]="vddpe-3v3";
			break;
		default:break;
	}
}

int qcom_pcie_get_resources(qcom_pcie*pcie){
	fdt tree=of_node_get_fdt(&pcie->dev->of);
	const fdt32_t*clock_rate_property=NULL;
	char property[64];
	unsigned clock_rate_count=0;
	unsigned wanted;
	int count;
	int length;
	if(pcie->cfg->firmware_managed)return 0;
	pcie->pipe_clock_index=UINT_MAX;
	if(pcie->cfg->downstream_binding){
		clock_rate_property=fdt_getprop(tree,pcie->dev->of.node,"max-clock-frequency-hz",&length);
		if(clock_rate_property){
			if(length<0||length%(int)sizeof(*clock_rate_property))return EINVAL;
			clock_rate_count=(unsigned)length/sizeof(*clock_rate_property);
		}else if(length!=-FDT_ERR_NOTFOUND)return EINVAL;
	}
	count=clk_get_count(pcie->dev);
	if(count<1){
		return qcom_pcie_resource_error(pcie,"clock list","clocks",count<0?-count:ENODEV);
	}
	if((unsigned)count>QCOM_PCIE_MAX_CLOCKS)return E2BIG;
	for(int i=0;i<count;i++){
		char*name=of_read_string_index(&pcie->dev->of,"clock-names",i,NULL);
		const char*clock_name;
		int r=0;
		pcie->clocks[i]=clk_get_index(pcie->dev,(unsigned)i);
		if(!pcie->clocks[i]){
			snprintf(property,sizeof(property),"clocks[%d]",i);
			r=qcom_pcie_resource_error(pcie,"clock",name?:property,errno?:EPROBE_DEFER);
			free(name);
			return r;
		}
		pcie->clock_count++;
		clock_name=name?:pcie->clocks[i]->hw->name;
		if(pcie->cfg->downstream_binding)
			r=qcom_pcie_parse_downstream_clock(pcie,clock_name,(unsigned)i,clock_rate_property,clock_rate_count);
		if(r)qcom_pcie_resource_error(pcie,"clock rate",clock_name,r);
		free(name);
		if(r)return r;
	}
	count=of_count_string(&pcie->dev->of,"reset-names");
	if(count<0)count=0;
	if((unsigned)count>QCOM_PCIE_MAX_RESETS)return E2BIG;
	for(int i=0;i<count;i++){
		char*name=of_read_string_index(&pcie->dev->of,"reset-names",i,NULL);
		int r;
		if(!name)return ENOMEM;
		pcie->resets[i]=reset_control_get_index(pcie->dev,(unsigned)i);
		if(!pcie->resets[i]){
			r=qcom_pcie_resource_error(pcie,"reset",name,errno?:EPROBE_DEFER);
			free(name);
			return r;
		}
		free(name);
		pcie->reset_count++;
	}
	qcom_pcie_select_supply_names(pcie);
	wanted=pcie->supply_count;
	pcie->supply_count=0;
	for(unsigned i=0;i<wanted;i++){
		const char*name=pcie->supply_names[i];
		if(snprintf(property,sizeof(property),"%s-supply",name)>=(int)sizeof(property))return ENAMETOOLONG;
		if(!fdt_getprop(tree,pcie->dev->of.node,property,NULL))continue;
		pcie->supplies[pcie->supply_count]=regulator_get(pcie->dev,name);
		if(!pcie->supplies[pcie->supply_count])
			return qcom_pcie_resource_error(pcie,"supply",name,errno?:EPROBE_DEFER);
		pcie->supply_names[pcie->supply_count]=name;
		pcie->supply_count++;
	}
	if(pcie->cfg->downstream_binding){
		int r=qcom_pcie_parse_downstream_resources(pcie);
		if(r)return r;
	}
	return qcom_pcie_parse_ports(pcie);
}

static int qcom_pcie_assert_resets(qcom_pcie*pcie){
	int r;
	for(unsigned i=0;i<pcie->reset_count;i++){
		if((r=reset_control_assert(pcie->resets[i]))!=0)
			return qcom_pcie_reset_error(pcie,"reset assert",i,r);
		pcie->reset_asserted[i]=true;
		pcie->reset_touched[i]=true;
	}
	return 0;
}

static int qcom_pcie_deassert_resets(qcom_pcie*pcie){
	int r;
	for(unsigned i=0;i<pcie->reset_count;i++){
		if((r=reset_control_deassert(pcie->resets[i]))!=0)
			return qcom_pcie_reset_error(pcie,"reset deassert",i,r);
		pcie->reset_asserted[i]=false;
		pcie->reset_touched[i]=true;
	}
	return 0;
}

static int qcom_pcie_enable_clock(qcom_pcie*pcie,unsigned index){
	int r;
	if(pcie->clock_enabled[index])return 0;
	if(pcie->clock_rates[index])
		if((r=clk_set_rate(pcie->clocks[index],pcie->clock_rates[index]))!=0)
			return qcom_pcie_resource_error(pcie,"clock rate",pcie->clocks[index]->hw->name,r);
	if((r=clk_prepare_enable(pcie->clocks[index]))!=0)
		return qcom_pcie_resource_error(pcie,"clock enable",pcie->clocks[index]->hw->name,r);
	pcie->clock_enabled[index]=true;
	return 0;
}

static int qcom_pcie_enable_clocks(qcom_pcie*pcie){
	int r;
	for(unsigned i=0;i<pcie->clock_count;i++){
		if((r=qcom_pcie_enable_clock(pcie,i))!=0)return r;
	}
	return 0;
}

static int qcom_pcie_enable_supplies(qcom_pcie*pcie){
	int r;
	for(unsigned i=0;i<pcie->supply_count;i++){
		if(pcie->supply_enabled[i])continue;
		if((r=regulator_enable(pcie->supplies[i]))!=0)
			return qcom_pcie_resource_error(pcie,"supply enable",pcie->supply_names[i],r);
		pcie->supply_enabled[i]=true;
	}
	return 0;
}

static int qcom_pcie_configure_dbi_base(qcom_pcie*pcie,bool version2){
	uint64_t dbi=pcie->dbi_phys;
	int r;
	if(!version2){
		if((r=qcom_pcie_parf_write(pcie,PARF_DBI_BASE_ADDR,(uint32_t)dbi))!=0)return r;
		return qcom_pcie_parf_write(pcie,PARF_SLV_ADDR_SPACE_SIZE,SLV_ADDR_SPACE_SZ);
	}
	if((r=qcom_pcie_parf_write(pcie,PARF_DBI_BASE_ADDR_V2,(uint32_t)dbi))!=0)return r;
	if((r=qcom_pcie_parf_write(pcie,PARF_DBI_BASE_ADDR_V2_HI,(uint32_t)(dbi>>32)))!=0)return r;
	if(pcie->atu_res){
		if((r=qcom_pcie_parf_write(pcie,PARF_ATU_BASE_ADDR,(uint32_t)pcie->atu_phys))!=0)return r;
		if((r=qcom_pcie_parf_write(pcie,PARF_ATU_BASE_ADDR_HI,(uint32_t)(pcie->atu_phys>>32)))!=0)return r;
	}
	if(pcie->ecam_layout){
		if((r=qcom_pcie_parf_write(pcie,PARF_DMA_BASE_ADDR,ECAM_DMA_BASE_NONE))!=0)return r;
		if((r=qcom_pcie_parf_write(pcie,PARF_DMA_BASE_ADDR_HI,ECAM_DMA_BASE_NONE))!=0)return r;
	}
	if((r=qcom_pcie_parf_write(pcie,PARF_SLV_ADDR_SPACE_SIZE_V2,0))!=0)return r;
	return qcom_pcie_parf_write(
		pcie,PARF_SLV_ADDR_SPACE_SIZE_V2_HI,pcie->ecam_layout?ECAM_SLV_ADDR_SPACE_SZ_HI:SLV_ADDR_SPACE_SZ
	);
}

static int qcom_pcie_init_2_7_0(qcom_pcie*pcie){
	int r;
	if((r=qcom_pcie_parf_write(pcie,PARF_DEVICE_TYPE,DEVICE_TYPE_RC))!=0)return r;
	if((r=qcom_pcie_parf_update(pcie,PARF_PHY_CTRL,PHY_TEST_PWR_DOWN,0))!=0)return r;
	if((r=qcom_pcie_configure_dbi_base(pcie,true))!=0)return r;
	if((r=qcom_pcie_parf_update(pcie,PARF_SYS_CTRL,MAC_PHY_POWERDOWN_IN_P2_D_MUX_EN,0))!=0)return r;
	if((r=qcom_pcie_parf_update(pcie,PARF_MHI_CLOCK_RESET_CTRL,0,MHI_BYPASS))!=0)return r;
	if((r=qcom_pcie_parf_update(pcie,PARF_PM_CTRL,REQ_NOT_ENTR_L1,0))!=0)return r;
	return qcom_pcie_parf_update(pcie,PARF_AXI_MSTR_WR_ADDR_HALT_V2,0,AXI_MSTR_HALT_EN);
}

int qcom_pcie_enable_resources(qcom_pcie*pcie){
	int r;
	if(pcie->cfg->downstream_binding){
		if((r=qcom_pcie_enable_downstream_resources(pcie))!=0)return r;
		pcie->resources_enabled=true;
		return 0;
	}
	switch(pcie->cfg->ip){
		case QCOM_PCIE_1_0_0:
			if((r=qcom_pcie_deassert_resets(pcie))!=0)return r;
			if((r=qcom_pcie_enable_clocks(pcie))!=0)return r;
			if((r=qcom_pcie_enable_supplies(pcie))!=0)return r;
			break;
		case QCOM_PCIE_2_1_0:
			if((r=qcom_pcie_assert_resets(pcie))!=0)return r;
			if((r=qcom_pcie_enable_supplies(pcie))!=0)return r;
			if((r=qcom_pcie_deassert_resets(pcie))!=0)return r;
			break;
		case QCOM_PCIE_2_3_2:
			if((r=qcom_pcie_enable_supplies(pcie))!=0)return r;
			if((r=qcom_pcie_enable_clocks(pcie))!=0)return r;
			break;
		case QCOM_PCIE_2_4_0:
			if((r=qcom_pcie_assert_resets(pcie))!=0)return r;
			usleep(10000);
			if((r=qcom_pcie_deassert_resets(pcie))!=0)return r;
			usleep(10000);
			if((r=qcom_pcie_enable_clocks(pcie))!=0)return r;
			break;
		case QCOM_PCIE_2_3_3:
		case QCOM_PCIE_2_9_0:
			if((r=qcom_pcie_assert_resets(pcie))!=0)return r;
			usleep(2000);
			if((r=qcom_pcie_deassert_resets(pcie))!=0)return r;
			usleep(2000);
			if((r=qcom_pcie_enable_clocks(pcie))!=0)return r;
			break;
		case QCOM_PCIE_2_7_0:
		case QCOM_PCIE_1_9_0:
		case QCOM_PCIE_1_21_0:
		case QCOM_PCIE_1_34_0:
			if((r=qcom_pcie_enable_supplies(pcie))!=0)return r;
			if((r=qcom_pcie_enable_clocks(pcie))!=0)return r;
			if((r=qcom_pcie_assert_resets(pcie))!=0)return r;
			usleep(1000);
			if((r=qcom_pcie_deassert_resets(pcie))!=0)return r;
			usleep(1000);
			if((r=qcom_pcie_init_2_7_0(pcie))!=0)return r;
			break;
		default:return EINVAL;
	}
	pcie->resources_enabled=true;
	return 0;
}

int qcom_pcie_power_phys(qcom_pcie*pcie){
	int r;
	for(unsigned i=0;i<pcie->port_count;i++){
		qcom_pcie_port*port=&pcie->ports[i];
		if(port->powered)continue;
		if((r=phy_set_mode(port->lane,PHY_MODE_PCIE,PHY_MODE_PCIE_RC))!=0)
			return qcom_pcie_resource_error(pcie,"PHY mode","phys",r);
		if((r=phy_power_on(port->lane))!=0)
			return qcom_pcie_resource_error(pcie,"PHY power on","phys",r);
		port->powered=true;
	}
	return 0;
}

/*
 * What the boot firmware leaves for the OS it boots, beyond the ECAM layout:
 * inbound writes are never halted, and a device still answering CRS after a
 * reset gets a completion, not an AXI error the CPU takes as an abort.
 */
static int qcom_pcie_firmware_settings(qcom_pcie*pcie){
	unsigned capability=qcom_pcie_find_capability(pcie,PCI_CAP_ID_EXP);
	uint32_t value;
	int r;
	if(!capability)return ENODEV;
	if((r=qcom_pcie_parf_write(pcie,PARF_AXI_MSTR_WR_ADDR_HALT_V2,0))!=0)return r;
	if((r=qcom_pcie_parf_update(pcie,PARF_SLAVE_AXI_ERROR_REPORT,AXI_SLAVE_ERROR_CRS_BRESP_EN,0))!=0)return r;
	value=qcom_pcie_dbi_read32(pcie,PCIE_AMBA_ERROR_RESPONSE_DEFAULT);
	value=(value&~PCIE_AMBA_ERROR_RESPONSE_CRS_MASK)|PCIE_AMBA_ERROR_RESPONSE_CRS_FIRMWARE;
	qcom_pcie_dbi_write32(pcie,PCIE_AMBA_ERROR_RESPONSE_DEFAULT,value);
	qcom_pcie_dbi_ro_write(pcie,true);
	value=qcom_pcie_dbi_read32(pcie,capability+PCI_EXP_RTCTL);
	value|=PCI_EXP_RTCTL_RRS_SVE|((uint32_t)PCI_EXP_RTCAP_RRS_SV<<16);
	qcom_pcie_dbi_write32(pcie,capability+PCI_EXP_RTCTL,value);
	qcom_pcie_dbi_ro_write(pcie,false);
	return 0;
}

int qcom_pcie_post_init(qcom_pcie*pcie){
	unsigned capability;
	uint32_t value;
	int r;
	if(pcie->cfg->downstream_binding)return qcom_pcie_post_init_downstream(pcie);
	switch(pcie->cfg->ip){
		case QCOM_PCIE_2_1_0:
			if((r=qcom_pcie_parf_update(pcie,PARF_PHY_CTRL,PHY_TEST_PWR_DOWN,0))!=0)return r;
			if((r=qcom_pcie_enable_clocks(pcie))!=0)return r;
			if(of_is_compatible(&pcie->dev->of,"qcom,pcie-ipq8064")||of_is_compatible(&pcie->dev->of,"qcom,pcie-ipq8064-v2")){
				if((r=qcom_pcie_parf_write(pcie,PARF_PCS_DEEMPH,(24U<<16)|(24U<<8)|34U))!=0)return r;
				if((r=qcom_pcie_parf_write(pcie,PARF_PCS_SWING,(120U<<8)|120U))!=0)return r;
				if((r=qcom_pcie_parf_write(pcie,PARF_CONFIG_BITS,4U<<24))!=0)return r;
			}
			if(of_is_compatible(&pcie->dev->of,"qcom,pcie-ipq8064"))
				if((r=qcom_pcie_parf_update(pcie,PARF_PHY_CTRL,PHY_CTRL_TX0_TERM_MASK,7U<<16))!=0)return r;
			value=of_is_compatible(&pcie->dev->of,"qcom,pcie-apq8064")?0:PHY_REFCLK_USE_PAD;
			if((r=qcom_pcie_parf_update(pcie,PARF_PHY_REFCLK,value,PHY_REFCLK_SSP_EN))!=0)return r;
			usleep(1000);
			qcom_pcie_dbi_write32(pcie,AXI_MSTR_RESP_COMP_CTRL0,4U);
			qcom_pcie_dbi_write32(pcie,AXI_MSTR_RESP_COMP_CTRL1,1U);
			break;
		case QCOM_PCIE_1_0_0:
			if((r=qcom_pcie_configure_dbi_base(pcie,false))!=0)return r;
			if((r=qcom_pcie_parf_update(pcie,PARF_AXI_MSTR_WR_ADDR_HALT,0,AXI_MSTR_HALT_EN))!=0)return r;
			break;
		case QCOM_PCIE_2_3_2:
		case QCOM_PCIE_2_4_0:
			if((r=qcom_pcie_parf_update(pcie,PARF_PHY_CTRL,PHY_TEST_PWR_DOWN,0))!=0)return r;
			if((r=qcom_pcie_configure_dbi_base(pcie,false))!=0)return r;
			if((r=qcom_pcie_parf_update(pcie,PARF_SYS_CTRL,MAC_PHY_POWERDOWN_IN_P2_D_MUX_EN,0))!=0)return r;
			if((r=qcom_pcie_parf_update(pcie,PARF_MHI_CLOCK_RESET_CTRL,0,MHI_BYPASS))!=0)return r;
			if((r=qcom_pcie_parf_update(pcie,PARF_AXI_MSTR_WR_ADDR_HALT_V2,0,AXI_MSTR_HALT_EN))!=0)return r;
			break;
		case QCOM_PCIE_2_3_3:
			if((r=qcom_pcie_parf_update(pcie,PARF_PHY_CTRL,PHY_TEST_PWR_DOWN,0))!=0)return r;
			if((r=qcom_pcie_configure_dbi_base(pcie,true))!=0)return r;
			if((r=qcom_pcie_parf_write(pcie,PARF_SYS_CTRL,QCOM_SYS_CTRL_COMMON))!=0)return r;
			if((r=qcom_pcie_parf_write(pcie,PARF_Q2A_FLUSH,0))!=0)return r;
			qcom_pcie_dbi_write32(pcie,PCI_COMMAND,PCI_COMMAND_MASTER);
			break;
		case QCOM_PCIE_2_9_0:
			if((r=qcom_pcie_parf_update(pcie,PARF_PHY_CTRL,PHY_TEST_PWR_DOWN,0))!=0)return r;
			if((r=qcom_pcie_configure_dbi_base(pcie,true))!=0)return r;
			if((r=qcom_pcie_parf_write(pcie,PARF_DEVICE_TYPE,DEVICE_TYPE_RC))!=0)return r;
			if((r=qcom_pcie_parf_write(pcie,PARF_MHI_CLOCK_RESET_CTRL,MHI_BYPASS|MSTR_AXI_CLK_EN|AHB_CLK_EN))!=0)return r;
			if((r=qcom_pcie_parf_write(pcie,PARF_SYS_CTRL,QCOM_SYS_CTRL_COMMON))!=0)return r;
			if((r=qcom_pcie_parf_write(pcie,PARF_Q2A_FLUSH,0))!=0)return r;
			qcom_pcie_dbi_write32(pcie,GEN3_RELATED_OFF,GEN3_RXEQ_RGRDLESS_RXTS|GEN3_ZRXDC_NONCOMPL);
			for(unsigned i=0;i<256;i++)
				if((r=qcom_pcie_parf_write(pcie,PARF_BDF_TO_SID_TABLE_N+i*4U,0))!=0)return r;
			break;
		default:break;
	}
	if(pcie->ecam_layout&&(r=qcom_pcie_firmware_settings(pcie))!=0)return r;
	if(pcie->cfg->override_no_snoop)
		if((r=qcom_pcie_parf_write(pcie,PARF_NO_SNOOP_OVERRIDE,WR_NO_SNOOP_OVERRIDE_EN|RD_NO_SNOOP_OVERRIDE_EN))!=0)return r;
	capability=qcom_pcie_find_capability(pcie,PCI_CAP_ID_EXP);
	if(capability&&(pcie->cfg->ip==QCOM_PCIE_2_3_3||pcie->cfg->ip==QCOM_PCIE_2_9_0)){
		qcom_pcie_dbi_ro_write(pcie,true);
		value=qcom_pcie_dbi_read32(pcie,capability+PCI_EXP_LNKCAP);
		qcom_pcie_dbi_write32(pcie,capability+PCI_EXP_LNKCAP,value&~PCI_EXP_LNKCAP_ASPMS);
		mmio_write16(pcie->dbi+capability+PCI_EXP_DEVCTL2,PCI_EXP_DEVCTL2_COMP_TMOUT_DIS);
		qcom_pcie_dbi_ro_write(pcie,false);
	}
	return 0;
}

static uint8_t qcom_pcie_crc8_bdf(uint16_t bdf){
	uint8_t crc=0;
	uint8_t bytes[2]={(uint8_t)(bdf>>8),(uint8_t)bdf};
	for(unsigned i=0;i<ARRAY_SIZE(bytes);i++){
		crc^=bytes[i];
		for(unsigned bit=0;bit<8;bit++)crc=(uint8_t)((crc&0x80U)?(crc<<1)^0x07U:crc<<1);
	}
	return crc;
}

int qcom_pcie_config_sid(qcom_pcie*pcie){
	const fdt32_t*map,*base;
	uint32_t sid_base;
	uint32_t config;
	int length,base_length;
	int r;
	if(!pcie->cfg->config_sid)return 0;
	map=fdt_getprop(of_node_get_fdt(&pcie->dev->of),pcie->dev->of.node,"iommu-map",&length);
	if(!map)return length==-FDT_ERR_NOTFOUND?0:EINVAL;
	if(length<=0||length%16)return EINVAL;
	sid_base=fdt32_to_cpu(map[2]);
	base=fdt_getprop(of_node_get_fdt(&pcie->dev->of),pcie->dev->of.node,"qcom,smmu-sid-base",&base_length);
	if(base){
		if(base_length!=4)return EINVAL;
		sid_base=fdt32_to_cpu(*base);
	}else if(base_length!=-FDT_ERR_NOTFOUND)return EINVAL;
	if((r=qcom_pcie_parf_update(pcie,PARF_BDF_TO_SID_CFG,BDF_TO_SID_BYPASS,0))!=0)return r;
	for(unsigned i=0;i<256;i++)
		if((r=qcom_pcie_parf_write(pcie,PARF_BDF_TO_SID_TABLE_N+i*4U,0))!=0)return r;
	for(int offset=0;offset<length;offset+=16,map+=4){
		uint32_t bdf=fdt32_to_cpu(map[0]);
		uint32_t sid=fdt32_to_cpu(map[2]);
		unsigned char visited[256]={0};
		uint8_t hash;
		bool inserted=false;
		if(bdf>UINT16_MAX||sid<sid_base||sid-sid_base>UINT8_MAX)return ERANGE;
		hash=qcom_pcie_crc8_bdf((uint16_t)bdf);
		for(unsigned probe=0;probe<256;probe++){
			unsigned reg=PARF_BDF_TO_SID_TABLE_N+(unsigned)hash*4U;
			uint8_t next;
			uint8_t candidate=0;
			if(reg>pcie->parf_size||4U>pcie->parf_size-reg)return EFAULT;
			visited[hash]=1;
			config=mmio_read32(pcie->parf+reg);
			if(!config){
				config=(bdf<<16)|((sid-sid_base)<<8);
				mmio_write32(pcie->parf+reg,config);
				inserted=true;
				break;
			}
			next=(uint8_t)config;
			if(next){
				if(visited[next])return ENOSPC;
				hash=next;
				continue;
			}
			/* NEXT=0 is the hardware end marker, so slot zero can
			 * only be a chain head.  Find a free linkable slot
			 * before changing the tail, otherwise a failed map
			 * would leave a dangling or cyclic chain behind. */
			for(unsigned step=1;step<256;step++){
				unsigned treg;
				uint8_t try=(uint8_t)(hash+step);
				if(!try||visited[try])continue;
				treg=PARF_BDF_TO_SID_TABLE_N+(unsigned)try*4U;
				if(treg>pcie->parf_size||4U>pcie->parf_size-treg)return EFAULT;
				if(!mmio_read32(pcie->parf+treg)){
					candidate=try;
					break;
				}
			}
			if(!candidate)return ENOSPC;
			mmio_write32(pcie->parf+reg,config|candidate);
			reg=PARF_BDF_TO_SID_TABLE_N+(unsigned)candidate*4U;
			mmio_write32(pcie->parf+reg,(bdf<<16)|((sid-sid_base)<<8));
			inserted=true;
			break;
		}
		if(!inserted)return ENOSPC;
	}
	return 0;
}
