/* SPDX-License-Identifier: GPL-2.0-or-later */
#define TAG "rockchip-usbdp-phy"
#include"rockchip-usbdp.h"

static const char*const rk_udphy_clock_names[RK_UDPHY_MAX_CLOCKS]={
	"refclk","immortal","pclk","utmi",
};

static const char*const rk_udphy_reset_names[RK_UDPHY_MAX_RESETS]={
	"init","cmn","lane","pcs_apb","pma_apb",
};

static int rk_udphy_parse_lane_mux(rk_udphy*udphy){
	bool dynamic=rk_udphy_property_present(udphy->dev,"mode-switch")||
		rk_udphy_property_present(udphy->dev,"orientation-switch");
	int count;
	udphy->typec_dynamic=dynamic;
	udphy->dp_lane_sel[0]=2;
	udphy->dp_lane_sel[1]=3;
	udphy->dp_lane_sel[2]=1;
	udphy->dp_lane_sel[3]=0;
	if(!rk_udphy_property_present(udphy->dev,"rockchip,dp-lane-mux")){
		if(!dynamic){
			udphy->mode=UDPHY_MODE_USB;
			return 0;
		}
		udphy->lane_mux_sel[0]=PHY_LANE_MUX_USB;
		udphy->lane_mux_sel[1]=PHY_LANE_MUX_USB;
		udphy->lane_mux_sel[2]=PHY_LANE_MUX_DP;
		udphy->lane_mux_sel[3]=PHY_LANE_MUX_DP;
		udphy->mode=UDPHY_MODE_DP_USB;
		return 0;
	}
	count=of_count_u32(&udphy->dev->of,"rockchip,dp-lane-mux");
	if(count!=2&&count!=4)return EINVAL;
	memzero(udphy->dp_lane_sel,sizeof(udphy->dp_lane_sel));
	for(int i=0;i<count;i++){
		if(of_read_u32_index(&udphy->dev->of,"rockchip,dp-lane-mux",i,&udphy->dp_lane_sel[i])<0||udphy->dp_lane_sel[i]>3)return EINVAL;
		for(int j=0;j<i;j++)
			if(udphy->dp_lane_sel[j]==udphy->dp_lane_sel[i])return EINVAL;
		udphy->lane_mux_sel[udphy->dp_lane_sel[i]]=PHY_LANE_MUX_DP;
	}
	udphy->mode=count==2?UDPHY_MODE_DP_USB:UDPHY_MODE_DP;
	if(count==2){
		udphy->flip=udphy->lane_mux_sel[0]==PHY_LANE_MUX_DP;
		if(udphy->flip){
			udphy->dp_aux_dout_sel=PHY_AUX_DP_DATA_POL_INVERT;
			udphy->dp_aux_din_sel=PHY_AUX_DP_DATA_POL_INVERT;
		}
	}
	return 0;
}

static int rk_udphy_get_gpio(rk_udphy*udphy,const char*name,gpio_desc**slot){
	int r;
	*slot=gpiod_get_optional(udphy->dev,name,0);
	if(!*slot){
		r=errno;
		if(r==ENODEV||r==ENOENT){
			errno=0;
			return 0;
		}
		return r?:EIO;
	}
	if((r=gpiod_request(*slot,name))!=0||(r=gpiod_direction_output(*slot,false))!=0){
		gpiod_put(*slot);
		*slot=NULL;
		return r;
	}
	return 0;
}

static int rk_udphy_set_static_orientation(rk_udphy*udphy){
	int r;
	if(udphy->typec_dynamic)return rk_udphy_usb_bvalid_enable(udphy,false);
	if(udphy->mode==UDPHY_MODE_DP_USB){
		if(udphy->flip){
			if(udphy->sbu1_dc_gpio&&(r=gpiod_set_value(udphy->sbu1_dc_gpio,true))!=0)return r;
			if(udphy->sbu2_dc_gpio&&(r=gpiod_set_value(udphy->sbu2_dc_gpio,false))!=0)return r;
		}else{
			if(udphy->sbu1_dc_gpio&&(r=gpiod_set_value(udphy->sbu1_dc_gpio,false))!=0)return r;
			if(udphy->sbu2_dc_gpio&&(r=gpiod_set_value(udphy->sbu2_dc_gpio,true))!=0)return r;
		}
	}
	return 0;
}

static int rk_udphy_get_resources(rk_udphy*udphy){
	char*speed;
	int r;
	udphy->u2phygrf=syscon_regmap_lookup_by_phandle(udphy->dev,"rockchip,u2phy-grf");
	if(!udphy->u2phygrf)return errno?:EPROBE_DEFER;
	udphy->udphygrf=syscon_regmap_lookup_by_phandle(udphy->dev,"rockchip,usbdpphy-grf");
	if(!udphy->udphygrf)return errno?:EPROBE_DEFER;
	udphy->usbgrf=syscon_regmap_lookup_by_phandle(udphy->dev,"rockchip,usb-grf");
	if(!udphy->usbgrf)return errno?:EPROBE_DEFER;
	udphy->vogrf=syscon_regmap_lookup_by_phandle(udphy->dev,"rockchip,vo-grf");
	if(!udphy->vogrf)return errno?:EPROBE_DEFER;
	for(unsigned i=0;i<RK_UDPHY_MAX_CLOCKS;i++){
		udphy->clks[i]=clk_get(udphy->dev,rk_udphy_clock_names[i]);
		if(!udphy->clks[i])return errno?:EPROBE_DEFER;
	}
	udphy->refclk=udphy->clks[0];
	for(unsigned i=0;i<RK_UDPHY_MAX_RESETS;i++){
		udphy->resets[i]=reset_control_get(udphy->dev,rk_udphy_reset_names[i]);
		if(!udphy->resets[i])return errno?:EPROBE_DEFER;
	}
	if(rk_udphy_property_present(udphy->dev,"phy-supply")){
		udphy->supply=regulator_get(udphy->dev,"phy");
		if(!udphy->supply)return errno?:EPROBE_DEFER;
	}
	if((r=rk_udphy_get_gpio(udphy,"sbu1-dc",&udphy->sbu1_dc_gpio))!=0)return r;
	if((r=rk_udphy_get_gpio(udphy,"sbu2-dc",&udphy->sbu2_dc_gpio))!=0)return r;
	if(rk_udphy_property_present(udphy->dev,"maximum-speed")){
		speed=of_read_string(&udphy->dev->of,"maximum-speed",NULL);
		if(!speed)return errno?:EINVAL;
		udphy->high_speed_only=!strcmp(speed,"low-speed")||
			!strcmp(speed,"full-speed")||!strcmp(speed,"high-speed");
		free(speed);
	}
	return rk_udphy_set_static_orientation(udphy);
}

static void rk_udphy_put_resources(rk_udphy*udphy){
	if(!udphy)return;
	rk_udphy_disable(udphy);
	gpiod_put(udphy->sbu2_dc_gpio);
	udphy->sbu2_dc_gpio=NULL;
	gpiod_put(udphy->sbu1_dc_gpio);
	udphy->sbu1_dc_gpio=NULL;
	regulator_put(udphy->supply);
	udphy->supply=NULL;
	for(unsigned i=0;i<RK_UDPHY_MAX_RESETS;i++){
		reset_control_put(udphy->resets[i]);
		udphy->resets[i]=NULL;
	}
	for(unsigned i=0;i<RK_UDPHY_MAX_CLOCKS;i++){
		clk_put(udphy->clks[i]);
		udphy->clks[i]=NULL;
	}
	udphy->refclk=NULL;
	if(udphy->pma){
		(void)regmap_exit(udphy->pma);
		udphy->pma=NULL;
	}
}

static int rk_udphy_get_initial_status(rk_udphy*udphy){
	uint32_t value=0,mux,enabled;
	int r=0;
	if((r=rk_udphy_supply_enable(udphy))!=0)return r;
	if((r=rk_udphy_enable_clocks(udphy))!=0)goto disable_supply;
	if((r=rk_udphy_reset_deassert_all(udphy))!=0)goto disable_all;
	if((r=regmap_read(udphy->pma,CMN_LANE_MUX_AND_EN_OFFSET,&value))!=0)goto disable_all;
	mux=RK_FIELD_GET(CMN_DP_LANE_MUX_ALL,value);
	enabled=RK_FIELD_GET(CMN_DP_LANE_EN_ALL,value);
	if(mux&&enabled){
		udphy->status=UDPHY_MODE_DP;
		udphy->hw_mode=(mux==0xfU)?UDPHY_MODE_DP:UDPHY_MODE_DP_USB;
		udphy->resources_on=true;
		udphy->boot_active=true;
		return 0;
	}
	disable_all:
	(void)rk_udphy_reset_assert_all(udphy);
	rk_udphy_disable_clocks(udphy);
	disable_supply:
	rk_udphy_supply_disable(udphy);
	return r;
}

static phy*rk_udphy_xlate(phy_provider*provider,const uint32_t*args,unsigned count){
	rk_udphy*udphy;
	if(unlikely(!provider||!provider->phys||!provider->phys[0]||!args||count!=1)){
		SETERR(EINVAL);
		return NULL;
	}
	udphy=provider->phys[0]->private;
	switch(args[0]){
	case PHY_TYPE_USB3:return &udphy->usb3_phy;
	case PHY_TYPE_DP:return &udphy->dp_phy;
	default:SETERR(EINVAL);return NULL;
	}
}

static int rk_udphy_probe(device*dev){
	static const regmap_config pma_config={
		.reg_bits=32,
		.val_bits=32,
		.reg_stride=4,
		.max_register=RK_UDPHY_PMA_MAX_REG,
	};
	rk_udphy*udphy;
	device_mem*mem;
	uint32_t cells;
	int r;
	if(unlikely(!dev||!(udphy=dev->data)||!dev->of.match||!(udphy->cfg=dev->of.match->data)))return EINVAL;
	mem=dev->res;
	if(unlikely(!mem||mem->length>SIZE_MAX||mem->length<RK_UDPHY_PMA+RK_UDPHY_PMA_MAX_REG+4U))return EINVAL;
	if(of_read_u32(&dev->of,"#phy-cells",&cells)<0||cells!=1)return EINVAL;
	udphy->dev=dev;
	mutex_init(&udphy->lock,"rockchip-usbdp");
	for(udphy->id=0;udphy->id<udphy->cfg->num_phys;udphy->id++)
		if(mem->real==udphy->cfg->phy_ids[udphy->id])break;
	if(udphy->id>=udphy->cfg->num_phys)
		r_dev_printf(ENODEV,dev,LOG_ERROR,"no configuration for PHY address 0x%llx",(unsigned long long)mem->real);
	udphy->pma=regmap_init_mmio(dev,(uint8_t*)(uintptr_t)mem->base+RK_UDPHY_PMA,(size_t)mem->length-RK_UDPHY_PMA,&pma_config);
	if(!udphy->pma)return errno?:ENOMEM;
	if((r=rk_udphy_parse_lane_mux(udphy))!=0)goto fail;
	if((r=rk_udphy_get_resources(udphy))!=0)goto fail;
	if((r=rk_udphy_get_initial_status(udphy))!=0)goto fail;
	if((r=rk_udphy_register_typec(udphy))!=0)goto fail;
	udphy->dp_opts=(phy_configure_opts_dp){
		.link_rate=1620,
		.lanes=rk_udphy_dplane_count(udphy),
	};
	udphy->usb3_phy=(phy){
		.dev=dev,
		.ops=&rk_udphy_usb3_ops,
		.private=udphy,
	};
	udphy->dp_phy=(phy){
		.dev=dev,
		.ops=&rk_udphy_dp_ops,
		.private=udphy,
	};
	udphy->phys[RK_UDPHY_USB3_PHY]=&udphy->usb3_phy;
	udphy->phys[RK_UDPHY_DP_PHY]=&udphy->dp_phy;
	udphy->provider=(phy_provider){
		.dev=dev,
		.phys=udphy->phys,
		.count=2,
		.cells=1,
		.xlate=rk_udphy_xlate,
	};
	if((r=phy_provider_register(&udphy->provider))!=0)goto fail_typec;
	dev_info(dev,"Rockchip USBDP PHY%u registered (mode 0x%x)",udphy->id,(unsigned)udphy->mode);
	return 0;
fail_typec:
	rk_udphy_unregister_typec(udphy);
fail:
	rk_udphy_put_resources(udphy);
	return r;
}

static int rk_udphy_remove(device*dev){
	rk_udphy*udphy=dev?dev->data:NULL;
	int r;
	if(unlikely(!udphy))return EINVAL;
	if(udphy->provider.registered&&(r=phy_provider_unregister(&udphy->provider))!=0)return r;
	rk_udphy_unregister_typec(udphy);
	rk_udphy_put_resources(udphy);
	return 0;
}

static const of_match rk_udphy_of_match[]={
	{"rockchip,rk3576-usbdp-phy",&rk3576_udphy_cfg},
	{"rockchip,rk3588-usbdp-phy",&rk3588_udphy_cfg},
	{NULL,NULL},
};

static driver rk_udphy_driver={
	.id="rockchip-usbdp-phy",
	.name="Rockchip USBDP combo PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rk_udphy),
	.probe=rk_udphy_probe,
	.remove=rk_udphy_remove,
	.of=(of_match*)rk_udphy_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(rk_udphy_driver);
