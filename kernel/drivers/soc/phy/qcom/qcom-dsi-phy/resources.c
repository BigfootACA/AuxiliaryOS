/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qcom-dsi-phy.h"

static bool dsi_phy_property_present(of_node*node,const char*name){
	fdt tree=node?of_node_get_fdt(node):NULL;
	return tree&&fdt_getprop(tree,node->node,name,NULL)!=NULL;
}

static device_mem*dsi_phy_named_resource(device*dev,const char*name,unsigned fallback){
	fdt tree=of_node_get_fdt(&dev->of);
	device_mem*resource=dev->res;
	int index=-1;
	if(tree)index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name);
	if(index<0)index=(int)fallback;
	while(resource&&index-->0)resource=resource->next;
	return resource;
}

int dsi_phy_parse_tuning(qcom_dsi_phy*d){
	uint32_t value,phy_type;
	d->ldo_mode=dsi_phy_property_present(&d->dev->of,"qcom,dsi-phy-regulator-ldo-mode");
	if(!of_read_u32(&d->dev->of,"phy-type",&phy_type))d->cphy=phy_type==11;
	d->vreg_ctrl=0x59;
	if(!of_read_u32(&d->dev->of,"qcom,phy-drive-ldo-level",&value)){
		if(value<375||value>500||(value-375)%25)return EINVAL;
		d->vreg_ctrl=(uint8_t)(0x58|((value-375)/25));
	}
	for(unsigned i=0;i<DSI_PHY_LANE_COUNT;i++){
		if(!of_read_u32_index(&d->dev->of,"qcom,rescode-offset-top",i,&value))d->rescode_top[i]=(uint8_t)value;
		if(!of_read_u32_index(&d->dev->of,"qcom,rescode-offset-bot",i,&value))d->rescode_bot[i]=(uint8_t)value;
	}
	return 0;
}

int dsi_phy_map_resources(qcom_dsi_phy*d){
	device_mem*base=dsi_phy_named_resource(d->dev,"dsi_phy",0);
	device_mem*lane=NULL,*pll=NULL,*reg=NULL;
	if(!base||base->length>SIZE_MAX)return ENODEV;
	if(d->variant->has_lane_resource)lane=dsi_phy_named_resource(d->dev,"dsi_phy_lane",1);
	pll=dsi_phy_named_resource(d->dev,"dsi_pll",d->variant->has_lane_resource?2:1);
	if(d->variant->has_regulator_resource)reg=dsi_phy_named_resource(d->dev,"dsi_phy_regulator",2);
	if(!pll&&d->variant->pll_inside_phy){
		if(base->length<=0x600U)return ERANGE;
		d->pll_base=(uint8_t*)(uintptr_t)base->base+0x600U;
		d->pll_length=(size_t)base->length-0x600U;
	}
	if((d->variant->has_lane_resource&&!lane)||(!pll&&!d->pll_base)||(d->variant->has_regulator_resource&&!reg))return ENODEV;
	if((lane&&lane->length>SIZE_MAX)||(pll&&pll->length>SIZE_MAX)||(reg&&reg->length>SIZE_MAX))return EOVERFLOW;
	d->base=(uint8_t*)(uintptr_t)base->base;
	d->base_length=(size_t)base->length;
	if(lane){
		d->lane_base=(uint8_t*)(uintptr_t)lane->base;
		d->lane_length=(size_t)lane->length;
	}else if(d->variant->lane_offset){
		if(d->variant->lane_offset>=d->base_length)return ERANGE;
		d->lane_base=d->base+d->variant->lane_offset;
		d->lane_length=d->base_length-d->variant->lane_offset;
	}else{
		d->lane_base=d->base;
		d->lane_length=d->base_length;
	}
	if(pll){
		d->pll_base=(uint8_t*)(uintptr_t)pll->base;
		d->pll_length=(size_t)pll->length;
	}
	d->reg_base=reg?(uint8_t*)(uintptr_t)reg->base:NULL;
	d->reg_length=reg?(size_t)reg->length:0;
	d->id=(unsigned)((base->base>>(d->variant->id_shift?:13U))&1U);
	switch(d->variant->generation){
	case QCOM_DSI_PHY_7NM:
		if(d->base_length<0x1b0||d->lane_length<0x280||d->pll_length<0x264)return ERANGE;
		break;
	case QCOM_DSI_PHY_10NM:
		/* Mainline DTs describe the second PLL window as 0x10e bytes. */
		if(d->base_length<0xfc||d->lane_length<0x280||d->pll_length<0x10e)return ERANGE;
		if(d->variant->downstream_pll_provider&&d->pll_length<0x1a0)return ERANGE;
		break;
	case QCOM_DSI_PHY_14NM:
		if(d->base_length<0x50||d->lane_length<0x268||d->pll_length<0x104)return ERANGE;
		break;
	case QCOM_DSI_PHY_28NM_8960:
		if(d->base_length<0x1b4||d->pll_length<0x84)return ERANGE;
		break;
	case QCOM_DSI_PHY_28NM:
		if(d->base_length<0x1e0||d->pll_length<0xc4)return ERANGE;
		break;
	case QCOM_DSI_PHY_20NM:
		if(d->base_length<0x1e0)return ERANGE;
		break;
	}
	return 0;
}

void dsi_phy_put_resources(qcom_dsi_phy*d){
	for(unsigned i=0;i<d->supply_count;i++){
		if(d->variant->supply_loads[i]>0)(void)regulator_set_load(d->supplies[i],0);
		regulator_put(d->supplies[i]);
		d->supplies[i]=NULL;
	}
	d->supply_count=0;
	clk_put(d->ref_clk);
	d->ref_clk=NULL;
	clk_put(d->iface_clk);
	d->iface_clk=NULL;
}
