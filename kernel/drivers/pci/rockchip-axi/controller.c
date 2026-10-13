/* SPDX-License-Identifier: GPL-2.0 */
/* Rockchip RK3399 AXI PCIe resources, reset sequence, PHYs, and link startup. */

#include "rockchip-axi-pcie.h"

static const char*const rk_axi_pm_reset_names[]={"pm","pclk","aclk"};
static const char*const rk_axi_core_reset_names[]={"pipe","mgmt","core","mgmt-sticky"};
static const char*const rk_axi_supply_names[]={"vpcie12v","vpcie3v3","vpcie1v8","vpcie0v9"};
static const char*const rk_axi_phy_names[]={"pcie-phy-0","pcie-phy-1","pcie-phy-2","pcie-phy-3"};

static device_mem*rk_axi_nth_resource(device*dev,unsigned index){
	device_mem*resource=dev?dev->res:NULL;
	while(resource&&index--)resource=resource->next;
	return resource;
}

static device_mem*rk_axi_named_resource(device*dev,const char*name){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	int index;
	if(!tree||!name)return NULL;
	index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name);
	if(index<0)return NULL;
	return rk_axi_nth_resource(dev,(unsigned)index);
}

int rk_axi_get_resources(rockchip_axi_pcie*pcie){
	int r;
	pcie->axi_res=rk_axi_named_resource(pcie->dev,"axi-base");
	pcie->apb_res=rk_axi_named_resource(pcie->dev,"apb-base");
	if(!pcie->axi_res||!pcie->apb_res||!pcie->axi_res->base||!pcie->apb_res->base)return ENODEV;
	if(pcie->axi_res->length>SIZE_MAX||pcie->apb_res->length>SIZE_MAX)return ENODEV;
	pcie->axi=(uint8_t*)(uintptr_t)pcie->axi_res->base;
	pcie->apb=(uint8_t*)(uintptr_t)pcie->apb_res->base;
	pcie->axi_size=(size_t)pcie->axi_res->length;
	pcie->apb_size=(size_t)pcie->apb_res->length;
	if(pcie->axi_size<AXI_REGION_0_SIZE||pcie->apb_size<PCIE_CORE_AXI_INBOUND_BASE+0x20U)return EFAULT;
	for(unsigned i=0;i<RK_AXI_PCIE_MAX_CLOCKS;i++){
		pcie->clocks[i]=clk_get_index(pcie->dev,i);
		if(!pcie->clocks[i])return errno?:EPROBE_DEFER;
	}
	for(unsigned i=0;i<ARRAY_SIZE(pcie->pm_resets);i++){
		pcie->pm_resets[i]=reset_control_get(pcie->dev,rk_axi_pm_reset_names[i]);
		if(!pcie->pm_resets[i])return errno?:EPROBE_DEFER;
	}
	for(unsigned i=0;i<ARRAY_SIZE(pcie->core_resets);i++){
		pcie->core_resets[i]=reset_control_get(pcie->dev,rk_axi_core_reset_names[i]);
		if(!pcie->core_resets[i])return errno?:EPROBE_DEFER;
	}
	for(unsigned i=0;i<RK_AXI_PCIE_MAX_SUPPLIES;i++){
		errno=0;
		if(i<2)pcie->supplies[i]=regulator_get_optional(pcie->dev,rk_axi_supply_names[i]);
		else pcie->supplies[i]=regulator_get(pcie->dev,rk_axi_supply_names[i]);
		if(!pcie->supplies[i]&&!(i<2&&(errno==0||errno==ENOENT||errno==ENODEV)))return errno?:EPROBE_DEFER;
	}
	errno=0;
	pcie->perst=gpiod_get_optional(pcie->dev,"ep",0);
	if(!pcie->perst&&errno!=0&&errno!=ENOENT&&errno!=ENODEV)return errno;
	if(pcie->perst){
		if((r=gpiod_request(pcie->perst,"rockchip-pcie-perst"))!=0)return r;
		if((r=gpiod_direction_output(pcie->perst,false))!=0)return r;
	}
	errno=0;
	pcie->phys[0]=phy_get_optional(pcie->dev,"pcie-phy");
	if(pcie->phys[0]){
		pcie->legacy_phy=true;
		pcie->phy_count=1;
	}else if(errno)return errno;
	else for(unsigned i=0;i<RK_AXI_PCIE_MAX_PHYS;i++){
		pcie->phys[i]=phy_get(pcie->dev,rk_axi_phy_names[i]);
		if(!pcie->phys[i])return errno?:EPROBE_DEFER;
		pcie->phy_count++;
	}
	return 0;
}

int rk_axi_enable_resources(rockchip_axi_pcie*pcie){
	int r;
	for(unsigned i=0;i<RK_AXI_PCIE_MAX_CLOCKS;i++){
		if((r=clk_prepare_enable(pcie->clocks[i]))!=0)return r;
		pcie->clock_enable_count++;
	}
	for(unsigned i=0;i<RK_AXI_PCIE_MAX_SUPPLIES;i++)if(pcie->supplies[i]){
		if((r=regulator_enable(pcie->supplies[i]))!=0)return r;
		pcie->supply_enable_mask|=(uint32_t)BIT(i);
	}
	for(unsigned i=0;i<pcie->phy_count;i++)
		if((r=phy_set_mode(pcie->phys[i],PHY_MODE_PCIE,PHY_MODE_PCIE_RC))!=0)return r;
	return 0;
}

int rk_axi_reset_group(reset_control*const*resets,unsigned count,bool assert_reset){
	for(unsigned i=0;i<count;i++){
		int r=assert_reset?reset_control_assert(resets[i]):reset_control_deassert(resets[i]);
		if(r)return r;
	}
	return 0;
}

static int rk_axi_initialize_port(rockchip_axi_pcie*pcie){
	uint32_t value;
	int r;
	pcie->resets_touched=true;
	if((r=rk_axi_reset_group(pcie->pm_resets,ARRAY_SIZE(pcie->pm_resets),true))!=0)return r;
	for(unsigned i=0;i<pcie->phy_count;i++){
		if((r=phy_init(pcie->phys[i]))!=0)return r;
		pcie->phy_init_mask|=(uint32_t)BIT(i);
	}
	if((r=rk_axi_reset_group(pcie->core_resets,ARRAY_SIZE(pcie->core_resets),true))!=0)return r;
	usleep(10);
	if((r=rk_axi_reset_group(pcie->pm_resets,ARRAY_SIZE(pcie->pm_resets),false))!=0)return r;
	rk_axi_write(pcie,PCIE_CLIENT_CONFIG,rk_axi_wm16(BIT(7),pcie->link_gen==2?BIT(7):0));
	value=PCIE_CLIENT_CONF_ENABLE|PCIE_CLIENT_LINK_TRAIN_ENABLE|BIT(3)|BIT(6)|(((pcie->lanes>>1)&3U)<<4);
	rk_axi_write(pcie,PCIE_CLIENT_CONFIG,rk_axi_wm16(BIT(0)|BIT(1)|BIT(3)|BIT(4)|BIT(5)|BIT(6),value));
	for(unsigned i=0;i<pcie->phy_count;i++){
		if((r=phy_power_on(pcie->phys[i]))!=0)return r;
		pcie->phy_power_mask|=(uint32_t)BIT(i);
	}
	for(unsigned elapsed=0;;elapsed+=1000){
		if(!(rk_axi_read(pcie,PCIE_CLIENT_SIDE_BAND_STATUS)&PCIE_CLIENT_PHY_ST))break;
		if(elapsed>=100000)return ETIMEDOUT;
		usleep(1000);
	}
	return rk_axi_reset_group(pcie->core_resets,ARRAY_SIZE(pcie->core_resets),false);
}

static uint8_t rk_axi_lane_map(rockchip_axi_pcie*pcie){
	uint32_t value;
	uint8_t map;
	if(pcie->legacy_phy)return 0x0fU;
	value=rk_axi_read(pcie,PCIE_CORE_LANE_MAP);
	map=(uint8_t)(value&PCIE_CORE_LANE_MAP_MASK);
	if(value&PCIE_CORE_LANE_MAP_REVERSE)
		map=(uint8_t)(((map&1U)<<3)|((map&2U)<<1)|((map&4U)>>1)|((map&8U)>>3));
	return map;
}

static void rk_axi_set_power_limit(rockchip_axi_pcie*pcie){
	uint32_t power;
	uint32_t scale=3;
	uint32_t value;
	int current;
	if(!pcie->supplies[1])return;
	current=regulator_get_current_limit(pcie->supplies[1]);
	if(current<=0)return;
	power=(uint32_t)(((uint64_t)(current/1000)*3300U)/1000U);
	while(power>(PCI_EXP_DEVCAP_PWR_VAL>>18)){
		if(!scale)return;
		scale--;
		power/=10;
	}
	value=rk_axi_read(pcie,PCIE_RC_CONFIG_CR+PCI_EXP_DEVCAP);
	value&=~(PCI_EXP_DEVCAP_PWR_VAL|PCI_EXP_DEVCAP_PWR_SCL);
	value|=(power<<18)&PCI_EXP_DEVCAP_PWR_VAL;
	value|=(scale<<26)&PCI_EXP_DEVCAP_PWR_SCL;
	rk_axi_write(pcie,PCIE_RC_CONFIG_CR+PCI_EXP_DEVCAP,value);
}

int rk_axi_start_port(rockchip_axi_pcie*pcie){
	uint32_t value;
	uint32_t width;
	int r;
	if(pcie->perst&&(r=gpiod_set_value(pcie->perst,false))!=0)return r;
	if((r=rk_axi_initialize_port(pcie))!=0)return r;
	value=rk_axi_read(pcie,PCIE_CORE_CTRL_PLC1);
	value=(value&~PCIE_CORE_CTRL_PLC1_FTS_MASK)|PCIE_CORE_CTRL_PLC1_FTS_MASK;
	rk_axi_write(pcie,PCIE_CORE_CTRL_PLC1,value);
	rk_axi_set_power_limit(pcie);
	value=rk_axi_read(pcie,PCIE_RC_CONFIG_CR+PCI_EXP_LNKCTL);
	value|=(PCI_EXP_LNKSTA_SLC<<16)|PCI_EXP_LNKCTL_RCB;
	rk_axi_write(pcie,PCIE_RC_CONFIG_CR+PCI_EXP_LNKCTL,value);
	rk_axi_write(pcie,PCIE_CLIENT_CONFIG,rk_axi_wm16(PCIE_CLIENT_LINK_TRAIN_ENABLE,PCIE_CLIENT_LINK_TRAIN_ENABLE));
	msleep(100);
	if(pcie->perst&&(r=gpiod_set_value(pcie->perst,true))!=0)return r;
	msleep(100);
	for(unsigned elapsed=0;;elapsed+=1000){
		if(rk_axi_link_up(pcie))break;
		if(elapsed>=500000)return ETIMEDOUT;
		usleep(1000);
	}
	if(pcie->link_gen==2){
		value=rk_axi_read(pcie,PCIE_RC_CONFIG_CR+PCI_EXP_LNKCTL2);
		value=(value&~PCI_EXP_LNKCTL2_TLS)|PCI_EXP_LNKCTL2_TLS_5_0GT;
		rk_axi_write(pcie,PCIE_RC_CONFIG_CR+PCI_EXP_LNKCTL2,value);
		value=rk_axi_read(pcie,PCIE_RC_CONFIG_CR+PCI_EXP_LNKCTL);
		rk_axi_write(pcie,PCIE_RC_CONFIG_CR+PCI_EXP_LNKCTL,value|PCI_EXP_LNKCTL_RL);
		for(unsigned elapsed=0;elapsed<500000;elapsed+=1000){
			if((rk_axi_read(pcie,PCIE_CORE_CTRL)&PCIE_CORE_PL_CONF_SPEED_MASK)==PCIE_CORE_PL_CONF_SPEED_5G)break;
			usleep(1000);
		}
	}
	value=rk_axi_read(pcie,PCIE_CORE_CTRL);
	width=1U<<((value&PCIE_CORE_PL_CONF_LANE_MASK)>>PCIE_CORE_PL_CONF_LANE_SHIFT);
	pcie->lanes_map=rk_axi_lane_map(pcie);
	for(unsigned i=0;i<pcie->phy_count;i++)if(!(pcie->lanes_map&BIT(i))&&(pcie->phy_power_mask&BIT(i))){
		phy_power_off(pcie->phys[i]);
		pcie->phy_power_mask&=~(uint32_t)BIT(i);
	}
	rk_axi_write(pcie,PCIE_CORE_CONFIG_VENDOR,PCI_VENDOR_ID_ROCKCHIP);
	rk_axi_write(pcie,PCIE_RC_CONFIG_RID_CCR,PCI_CLASS_BRIDGE_PCI<<8);
	value=rk_axi_read(pcie,PCIE_RC_CONFIG_THP_CAP);
	rk_axi_write(pcie,PCIE_RC_CONFIG_THP_CAP,value&~PCIE_RC_CONFIG_THP_NEXT_MASK);
	if(pcie->aspm_no_l0s){
		value=rk_axi_read(pcie,PCIE_RC_CONFIG_CR+PCI_EXP_LNKCAP);
		rk_axi_write(pcie,PCIE_RC_CONFIG_CR+PCI_EXP_LNKCAP,value&~PCI_EXP_LNKCAP_ASPM_L0S);
	}
	value=rk_axi_read(pcie,PCIE_RC_CONFIG_CR+PCI_EXP_DEVCTL);
	value=(value&~PCI_EXP_DEVCTL_PAYLOAD)|PCI_EXP_DEVCTL_PAYLOAD_256B;
	rk_axi_write(pcie,PCIE_RC_CONFIG_CR+PCI_EXP_DEVCTL,value);
	dev_info(pcie->dev,"RK3399 AXI PCIe Gen%u x%u (negotiated x%u)",pcie->link_gen,pcie->lanes,width);
	return 0;
}
