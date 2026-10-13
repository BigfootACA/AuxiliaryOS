/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm downstream pci-msm binding, embedded PHY, and power sequencing. */

#include "qcom-dw-pcie.h"

static bool qcom_pcie_name_ends_with(const char*name,const char*suffix){
	size_t name_length;
	size_t suffix_length;
	if(!name||!suffix)return false;
	name_length=strlen(name);
	suffix_length=strlen(suffix);
	return name_length>=suffix_length&&!strcmp(name+name_length-suffix_length,suffix);
}

static unsigned qcom_pcie_downstream_clock_rate_index(const char*name){
	if(qcom_pcie_name_ends_with(name,"_pipe_clk"))return 0;
	if(qcom_pcie_name_ends_with(name,"_ref_clk_src"))return 1;
	if(strncmp(name,"pcie_phy_",9)&&qcom_pcie_name_ends_with(name,"_aux_clk"))return 2;
	if(qcom_pcie_name_ends_with(name,"_cfg_ahb_clk"))return 3;
	if(qcom_pcie_name_ends_with(name,"_mstr_axi_clk"))return 4;
	if(qcom_pcie_name_ends_with(name,"_slv_q2a_axi_clk"))return 8;
	if(qcom_pcie_name_ends_with(name,"_slv_axi_clk"))return 5;
	if(qcom_pcie_name_ends_with(name,"_ldo"))return 6;
	if(qcom_pcie_name_ends_with(name,"_smmu_clk"))return 7;
	if(qcom_pcie_name_ends_with(name,"_sleep_clk"))return 9;
	if(!strcmp(name,"pcie_phy_refgen_clk"))return 10;
	if(!strcmp(name,"pcie_tbu_clk"))return 11;
	if(!strcmp(name,"pcie_phy_cfg_ahb_clk"))return 12;
	if(!strcmp(name,"pcie_phy_aux_clk"))return 13;
	return UINT_MAX;
}

int qcom_pcie_parse_downstream_clock(
	qcom_pcie*pcie,const char*name,unsigned clock_index,
	const fdt32_t*rate_property,unsigned rate_count
){
	unsigned rate_index;
	if(unlikely(!pcie||!name||clock_index>=QCOM_PCIE_MAX_CLOCKS))return EINVAL;
	rate_index=qcom_pcie_downstream_clock_rate_index(name);
	if(qcom_pcie_name_ends_with(name,"_pipe_clk")){
		if(pcie->pipe_clock_index!=UINT_MAX)return EINVAL;
		pcie->pipe_clock_index=clock_index;
	}
	if(rate_property&&rate_index<rate_count)
		pcie->clock_rates[clock_index]=fdt32_to_cpu(rate_property[rate_index]);
	else if(!rate_property&&rate_index==0)pcie->clock_rates[clock_index]=125000000U;
	else if(!rate_property&&rate_index==2)pcie->clock_rates[clock_index]=1010000U;
	return 0;
}

int qcom_pcie_parse_downstream_resources(qcom_pcie*pcie){
	fdt tree=of_node_get_fdt(&pcie->dev->of);
	const fdt32_t*property;
	uint32_t value;
	int length;
	property=fdt_getprop(tree,pcie->dev->of.node,"qcom,phy-sequence",&length);
	if(!property||length<=0||length%12)return EINVAL;
	pcie->phy_sequence=property;
	pcie->phy_sequence_count=(unsigned)length/12U;
	for(unsigned i=0;i<pcie->phy_sequence_count;i++){
		unsigned offset=fdt32_to_cpu(property[i*3U]);
		unsigned delay=fdt32_to_cpu(property[i*3U+2U]);
		if((offset&3U)||offset>pcie->phy_size||4U>pcie->phy_size-offset)return EFAULT;
		if(delay>1000000U)return ERANGE;
	}
	property=fdt_getprop(tree,pcie->dev->of.node,"qcom,phy-status-offset",&length);
	if(!property||length!=4)return EINVAL;
	pcie->phy_status_offset=fdt32_to_cpu(*property);
	if(
		(pcie->phy_status_offset&3U)||pcie->phy_status_offset>pcie->phy_size||
		4U>pcie->phy_size-pcie->phy_status_offset
	)return EFAULT;
	pcie->downstream_slv_size=DOWNSTREAM_SLV_ADDR_SPACE_SZ;
	property=fdt_getprop(tree,pcie->dev->of.node,"qcom,slv-addr-space-size",&length);
	if(property)
		if(length!=4||!(pcie->downstream_slv_size=fdt32_to_cpu(*property)))return EINVAL;
	pcie->endpoint_latency_ms=0;
	property=fdt_getprop(tree,pcie->dev->of.node,"qcom,ep-latency",&length);
	if(property){
		if(length!=4||(value=fdt32_to_cpu(*property))>1000U)return EINVAL;
		pcie->endpoint_latency_ms=value;
	}
	return 0;
}

static int qcom_pcie_configure_downstream_supply(qcom_pcie*pcie,unsigned index){
	fdt tree=of_node_get_fdt(&pcie->dev->of);
	const fdt32_t*property;
	char name[80];
	uint32_t maximum;
	uint32_t minimum;
	uint32_t load;
	int length;
	int r;
	if(snprintf(name,sizeof(name),"qcom,%s-voltage-level",pcie->supply_names[index])>=(int)sizeof(name))return ENAMETOOLONG;
	property=fdt_getprop(tree,pcie->dev->of.node,name,&length);
	if(!property)return length==-FDT_ERR_NOTFOUND?0:EINVAL;
	if(length!=12)return EINVAL;
	maximum=fdt32_to_cpu(property[0]);
	minimum=fdt32_to_cpu(property[1]);
	load=fdt32_to_cpu(property[2]);
	if(minimum||maximum){
		if(maximum<minimum||maximum>INT_MAX)return ERANGE;
		if((r=regulator_set_voltage(pcie->supplies[index],(int)minimum,(int)maximum))!=0)return r;
	}
	if(load){
		if(load>INT_MAX)return ERANGE;
		if((r=regulator_set_load(pcie->supplies[index],(int)load))!=0)return r;
	}
	return 0;
}

static int qcom_pcie_enable_downstream_supplies(qcom_pcie*pcie){
	int r;
	for(unsigned i=0;i<pcie->supply_count;i++){
		if((r=qcom_pcie_configure_downstream_supply(pcie,i))!=0)return r;
		if((r=regulator_enable(pcie->supplies[i]))!=0)return r;
		pcie->supply_enabled[i]=true;
	}
	return 0;
}

static int qcom_pcie_enable_downstream_clock(qcom_pcie*pcie,unsigned index){
	int r;
	if(pcie->clock_enabled[index])return 0;
	if(pcie->clock_rates[index])
		if((r=clk_set_rate(pcie->clocks[index],pcie->clock_rates[index]))!=0)return r;
	if((r=clk_prepare_enable(pcie->clocks[index]))!=0)return r;
	pcie->clock_enabled[index]=true;
	return 0;
}

static int qcom_pcie_enable_downstream_clocks(qcom_pcie*pcie){
	int r;
	for(unsigned i=0;i<pcie->clock_count;i++){
		if(i==pcie->pipe_clock_index)continue;
		if((r=qcom_pcie_enable_downstream_clock(pcie,i))!=0)return r;
	}
	return 0;
}

static int qcom_pcie_cycle_downstream_resets(qcom_pcie*pcie){
	int r;
	for(unsigned i=0;i<pcie->reset_count;i++){
		if((r=reset_control_assert(pcie->resets[i]))!=0)return r;
		pcie->reset_asserted[i]=true;
		pcie->reset_touched[i]=true;
		usleep(1000);
		if((r=reset_control_deassert(pcie->resets[i]))!=0)return r;
		pcie->reset_asserted[i]=false;
	}
	return 0;
}

static int qcom_pcie_init_downstream(qcom_pcie*pcie){
	int r;
	if((r=qcom_pcie_parf_write(pcie,PARF_DEVICE_TYPE,DEVICE_TYPE_RC))!=0)return r;
	if((r=qcom_pcie_parf_update(pcie,PARF_PHY_CTRL,PHY_TEST_PWR_DOWN,0))!=0)return r;
	if((r=qcom_pcie_parf_write(pcie,PARF_DBI_BASE_ADDR_V2,0))!=0)return r;
	if((r=qcom_pcie_parf_write(pcie,PARF_SYS_CTRL,DOWNSTREAM_SYS_CTRL))!=0)return r;
	if((r=qcom_pcie_parf_update(pcie,PARF_MHI_CLOCK_RESET_CTRL,0,MHI_BYPASS))!=0)return r;
	if(qcom_pcie_property_present(pcie,"qcom,l1-supported"))
		if((r=qcom_pcie_parf_update(pcie,PARF_PM_CTRL,REQ_NOT_ENTR_L1,0))!=0)return r;
	if((r=qcom_pcie_parf_write(pcie,PARF_SLV_ADDR_SPACE_SIZE_V2,pcie->downstream_slv_size))!=0)return r;
	return qcom_pcie_parf_update(pcie,PARF_AXI_MSTR_WR_ADDR_HALT_V2,0,AXI_MSTR_HALT_EN);
}

static int qcom_pcie_start_downstream_phy(qcom_pcie*pcie){
	int r;
	for(unsigned i=0;i<pcie->phy_sequence_count;i++){
		unsigned offset=fdt32_to_cpu(pcie->phy_sequence[i*3U]);
		uint32_t value=fdt32_to_cpu(pcie->phy_sequence[i*3U+1U]);
		unsigned delay=fdt32_to_cpu(pcie->phy_sequence[i*3U+2U]);
		mmio_write32(pcie->phy+offset,value);
		if(delay)usleep(delay);
	}
	mem_barrier();
	usleep(1000);
	if((r=qcom_pcie_enable_downstream_clock(pcie,pcie->pipe_clock_index))!=0)return r;
	for(unsigned retry=0;retry<10U;retry++){
		if(!(mmio_read32(pcie->phy+pcie->phy_status_offset)&DOWNSTREAM_PHY_READY))return 0;
		usleep(1000);
	}
	return ETIMEDOUT;
}

int qcom_pcie_enable_downstream_resources(qcom_pcie*pcie){
	int r;
	if((r=qcom_pcie_enable_downstream_supplies(pcie))!=0)return r;
	if((r=qcom_pcie_enable_downstream_clocks(pcie))!=0)return r;
	if((r=qcom_pcie_cycle_downstream_resets(pcie))!=0)return r;
	if((r=qcom_pcie_init_downstream(pcie))!=0)return r;
	return qcom_pcie_start_downstream_phy(pcie);
}

int qcom_pcie_config_downstream_sid(qcom_pcie*pcie){
	fdt tree=of_node_get_fdt(&pcie->dev->of);
	const fdt32_t*map;
	const fdt32_t*property;
	uint32_t sid_base;
	uint16_t used=0;
	int length;
	int r;
	property=fdt_getprop(tree,pcie->dev->of.node,"qcom,smmu-sid-base",&length);
	if(!property||length!=4)return EINVAL;
	sid_base=fdt32_to_cpu(*property);
	map=fdt_getprop(tree,pcie->dev->of.node,"iommu-map",&length);
	if(!map||length<=0||length%16)return EINVAL;
	if((r=qcom_pcie_parf_write(pcie,PARF_BDF_TRANSLATE_CFG,0))!=0)return r;
	if((r=qcom_pcie_parf_write(pcie,PARF_SID_OFFSET,0))!=0)return r;
	for(unsigned index=0;index<QCOM_PCIE_DOWNSTREAM_SID_ENTRIES;index++)
		if((r=qcom_pcie_parf_write(pcie,PARF_BDF_TRANSLATE_N+index*4U,0))!=0)return r;
	for(int offset=0;offset<length;offset+=16,map+=4){
		uint32_t rid=fdt32_to_cpu(map[0]);
		uint32_t sid=fdt32_to_cpu(map[2]);
		uint32_t count=fdt32_to_cpu(map[3]);
		if(!count||rid>UINT16_MAX||count>UINT16_MAX-rid+1U||sid<sid_base)return ERANGE;
		if(sid-sid_base>=QCOM_PCIE_DOWNSTREAM_SID_ENTRIES||count>QCOM_PCIE_DOWNSTREAM_SID_ENTRIES-(sid-sid_base))return ERANGE;
		for(uint32_t entry=0;entry<count;entry++){
			unsigned table=(unsigned)(sid-sid_base+entry);
			if(used&BIT(table))return EEXIST;
			used|=(uint16_t)BIT(table);
			if((r=qcom_pcie_parf_write(pcie,PARF_BDF_TRANSLATE_N+table*4U,rid+entry))!=0)return r;
		}
	}
	return 0;
}

int qcom_pcie_post_init_downstream(qcom_pcie*pcie){
	uint32_t value;
	if(pcie->dbi_size<PCIE_AUX_CLK_FREQ_REG+4U)return EFAULT;
	qcom_pcie_dbi_write32(
		pcie,PCIE_AUX_CLK_FREQ_REG,
		qcom_pcie_property_present(pcie,"qcom,use-19p2mhz-aux-clk")?0x14U:0x01U
	);
	value=qcom_pcie_dbi_read32(pcie,PCIE_DEVICE_CONTROL_STATUS);
	qcom_pcie_dbi_write32(pcie,PCIE_DEVICE_CONTROL_STATUS,(value&~0x7000U)|(5U<<12));
	if(pcie->max_link_speed!=3U)return 0;
	value=qcom_pcie_dbi_read32(pcie,PCIE_LINK_WIDTH_SPEED_CONTROL);
	qcom_pcie_dbi_write32(pcie,PCIE_LINK_WIDTH_SPEED_CONTROL,(value&~0x1ff00U)|0x100U);
	qcom_pcie_dbi_write32(pcie,PCIE_GEN3_EQ_FB_MODE_DIR_CHANGE,(5U<<14)|(5U<<10)|(13U<<5));
	qcom_pcie_dbi_write32(pcie,PCIE_GEN3_EQ_CONTROL,0x20U);
	value=qcom_pcie_dbi_read32(pcie,GEN3_RELATED_OFF);
	qcom_pcie_dbi_write32(pcie,GEN3_RELATED_OFF,value&~BIT(0));
	qcom_pcie_dbi_write32(pcie,PCIE_GEN3_MISC_CONTROL,1U);
	qcom_pcie_dbi_write32(pcie,PCIE_GEN3_SPCIE_CAP,0x77777777U);
	qcom_pcie_dbi_write32(pcie,PCIE_GEN3_MISC_CONTROL,1U);
	return 0;
}
