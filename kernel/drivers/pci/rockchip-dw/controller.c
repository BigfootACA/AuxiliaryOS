/* SPDX-License-Identifier: GPL-2.0 */
/* Rockchip DesignWare PCIe clocks, resets, PHY, regulator, and link startup. */

#include "rockchip-dw-pcie.h"

static device_mem*rk_pcie_nth_resource(device*dev,unsigned index){
	device_mem*resource=dev?dev->res:NULL;
	while(resource&&index--)resource=resource->next;
	return resource;
}

static device_mem*rk_pcie_named_resource(device*dev,const char*name){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	int index;
	if(!tree||!name)return NULL;
	index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name);
	if(index<0)return NULL;
	return rk_pcie_nth_resource(dev,(unsigned)index);
}

int rk_pcie_get_resources(rockchip_dw_pcie*pcie){
	int count;
	int r;
	pcie->dbi_res=rk_pcie_named_resource(pcie->dev,"dbi");
	pcie->apb_res=rk_pcie_named_resource(pcie->dev,"apb");
	pcie->cfg_res=rk_pcie_named_resource(pcie->dev,"config");
	if(!pcie->dbi_res||!pcie->apb_res||!pcie->cfg_res)return ENODEV;
	if(!pcie->dbi_res->base||!pcie->apb_res->base||!pcie->cfg_res->base)return ENODEV;
	if(pcie->dbi_res->length>SIZE_MAX||pcie->apb_res->length>SIZE_MAX||pcie->cfg_res->length>SIZE_MAX)return ENODEV;
	pcie->dbi=(uint8_t*)(uintptr_t)pcie->dbi_res->base;
	pcie->apb=(uint8_t*)(uintptr_t)pcie->apb_res->base;
	pcie->cfg=(uint8_t*)(uintptr_t)pcie->cfg_res->base;
	pcie->dbi_size=(size_t)pcie->dbi_res->length;
	pcie->apb_size=(size_t)pcie->apb_res->length;
	pcie->cfg_size=(size_t)pcie->cfg_res->length;
	if(pcie->apb_size<PCIE_CLIENT_LTSSM_STATUS+4||pcie->cfg_size<4096)return EFAULT;
	count=of_count_string(&pcie->dev->of,"clock-names");
	if(count<1)return ENODEV;
	if((unsigned)count>RK_PCIE_MAX_CLOCKS)return E2BIG;
	for(int i=0;i<count;i++){
		pcie->clocks[i]=clk_get_index(pcie->dev,(unsigned)i);
		if(!pcie->clocks[i])return errno?:EPROBE_DEFER;
		pcie->clock_count++;
	}
	count=of_count_string(&pcie->dev->of,"reset-names");
	if(count<1)return ENODEV;
	if((unsigned)count>RK_PCIE_MAX_RESETS)return E2BIG;
	for(int i=0;i<count;i++){
		pcie->resets[i]=reset_control_get_index(pcie->dev,(unsigned)i);
		if(!pcie->resets[i])return errno?:EPROBE_DEFER;
		pcie->reset_count++;
	}
	errno=0;
	pcie->vpcie3v3=regulator_get_optional(pcie->dev,"vpcie3v3");
	if(!pcie->vpcie3v3&&errno!=0&&errno!=ENOENT&&errno!=ENODEV)return errno;
	errno=0;
	pcie->reset_gpio=gpiod_get_optional(pcie->dev,"reset",0);
	if(!pcie->reset_gpio&&errno!=0&&errno!=ENOENT&&errno!=ENODEV)return errno;
	if(pcie->reset_gpio){
		if((r=gpiod_request(pcie->reset_gpio,"rockchip-pcie-reset"))!=0)return r;
		if((r=gpiod_direction_output(pcie->reset_gpio,false))!=0)return r;
	}
	pcie->pcie_phy=phy_get(pcie->dev,"pcie-phy");
	if(!pcie->pcie_phy)return errno?:EPROBE_DEFER;
	return 0;
}

int rk_pcie_enable_resources(rockchip_dw_pcie*pcie){
	int r;
	for(unsigned i=0;i<pcie->reset_count;i++)
		if((r=reset_control_assert(pcie->resets[i]))!=0)return r;
	pcie->resets_asserted=true;
	if(pcie->vpcie3v3){
		if((r=regulator_enable(pcie->vpcie3v3))!=0)return r;
		pcie->regulator_enabled=true;
	}
	if((r=phy_set_mode(pcie->pcie_phy,PHY_MODE_PCIE,PHY_MODE_PCIE_RC))!=0)return r;
	if((r=phy_init(pcie->pcie_phy))!=0)return r;
	pcie->phy_initialized=true;
	if((r=phy_power_on(pcie->pcie_phy))!=0)return r;
	pcie->phy_powered=true;
	for(unsigned i=0;i<pcie->reset_count;i++)
		if((r=reset_control_deassert(pcie->resets[i]))!=0)return r;
	pcie->resets_asserted=false;
	for(unsigned i=0;i<pcie->clock_count;i++)if((r=clk_prepare_enable(pcie->clocks[i]))!=0){
		while(i)clk_disable_unprepare(pcie->clocks[--i]);
		return r;
	}
	pcie->clocks_enabled=true;
	return 0;
}

int rk_pcie_start_link(rockchip_dw_pcie*pcie){
	int r;
	if(pcie->reset_gpio&&(r=gpiod_set_value(pcie->reset_gpio,false))!=0)return r;
	rk_pcie_apb_write(pcie,PCIE_CLIENT_GENERAL_CON,rk_pcie_wm16(PCIE_CLIENT_LTSSM_ENABLE,PCIE_CLIENT_LTSSM_ENABLE));
	pcie->ltssm_enabled=true;
	msleep(100);
	if(pcie->reset_gpio&&(r=gpiod_set_value(pcie->reset_gpio,true))!=0)return r;
	for(unsigned elapsed=0;elapsed<=1000;elapsed+=20){
		if(rk_pcie_link_up(pcie))return 0;
		if(elapsed!=1000)msleep(20);
	}
	return ETIMEDOUT;
}
