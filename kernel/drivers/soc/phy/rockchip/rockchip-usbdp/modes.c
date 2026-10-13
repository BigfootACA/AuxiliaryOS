/* SPDX-License-Identifier: GPL-2.0-or-later */
#define TAG "rockchip-usbdp-phy"
#include"rockchip-usbdp.h"

void rk_udphy_disable(rk_udphy*udphy){
	if(udphy->resources_on||udphy->clocks_on){
		(void)rk_udphy_reset_assert_all(udphy);
		(void)rk_udphy_grf_write(udphy->udphygrf,&udphy->cfg->grfcfg.rx_lfps,false);
		(void)rk_udphy_grf_write(udphy->udphygrf,&udphy->cfg->grfcfg.low_pwrn,false);
	}
	rk_udphy_disable_clocks(udphy);
	rk_udphy_supply_disable(udphy);
	udphy->resources_on=false;
	udphy->hw_mode=UDPHY_MODE_NONE;
	udphy->boot_active=false;
}

static int rk_udphy_shared_power_on(rk_udphy*udphy,uint8_t mode){
	uint8_t old_status;
	int r;
	if(!(udphy->mode&mode))return ENOTSUP;
	old_status=udphy->boot_active?UDPHY_MODE_NONE:udphy->status;
	if(udphy->resources_on&&(udphy->mode_change||!(udphy->hw_mode&mode))){
		rk_udphy_disable(udphy);
		udphy->status=UDPHY_MODE_NONE;
	}
	if(!udphy->resources_on){
		if((r=rk_udphy_setup(udphy))!=0){
			udphy->status=UDPHY_MODE_NONE;
			return r;
		}
	}
	udphy->mode_change=false;
	udphy->status=(old_status&udphy->mode)|mode;
	udphy->boot_active=false;
	return 0;
}

static void rk_udphy_shared_power_off(rk_udphy*udphy,uint8_t mode){
	udphy->status&=(uint8_t)~mode;
	if(!udphy->status)rk_udphy_disable(udphy);
}

static int rk_udphy_dp_rate_to_bw(unsigned link_rate,uint8_t*bw){
	if(unlikely(!bw))return EINVAL;
	switch(link_rate){
	case 1620:*bw=DP_BW_RBR;return 0;
	case 2700:*bw=DP_BW_HBR;return 0;
	case 5400:*bw=DP_BW_HBR2;return 0;
	case 8100:*bw=DP_BW_HBR3;return 0;
	default:return EINVAL;
	}
}

static int rk_udphy_dp_verify(rk_udphy*udphy,const phy_configure_opts_dp*opts,phy_configure_opts_dp*next){
	uint8_t bw;
	if(unlikely(!udphy||!opts||!next))return EINVAL;
	*next=udphy->dp_opts;
	if(opts->set_rate){
		if(rk_udphy_dp_rate_to_bw(opts->link_rate,&bw)!=0)return EINVAL;
		next->link_rate=opts->link_rate;
		next->ssc=opts->ssc;
	}
	if(opts->set_lanes){
		if((opts->lanes!=1&&opts->lanes!=2&&opts->lanes!=4)||opts->lanes>rk_udphy_dplane_count(udphy))return EINVAL;
		next->lanes=opts->lanes;
	}
	if(opts->set_voltages){
		if(!next->lanes||next->lanes>rk_udphy_dplane_count(udphy))
			return EINVAL;
		for(unsigned i=0;i<next->lanes;i++){
			if(opts->voltage[i]>3||opts->pre[i]>3||opts->voltage[i]+opts->pre[i]>3)return EINVAL;
			next->voltage[i]=opts->voltage[i];
			next->pre[i]=opts->pre[i];
		}
	}
	return 0;
}

static int rk_udphy_dp_set_voltage(rk_udphy*udphy,uint8_t bw,uint32_t voltage,uint32_t pre,uint32_t lane){
	const rk_udphy_dp_tx_drv_ctrl(*table)[4];
	const rk_udphy_dp_tx_drv_ctrl*ctrl;
	uint32_t offset=0x800U*lane;
	int r;
	table=udphy->mode_mux?
		udphy->cfg->dp_tx_ctrl_cfg_typec[bw]:
		udphy->cfg->dp_tx_ctrl_cfg[bw];
	if(unlikely(!table||voltage>3||pre>3))return EINVAL;
	ctrl=&table[voltage][pre];
	if((r=regmap_write(udphy->pma,0x0810U+offset,ctrl->trsv_reg0204))!=0)return r;
	if((r=regmap_write(udphy->pma,0x0814U+offset,ctrl->trsv_reg0205))!=0)return r;
	if((r=regmap_write(udphy->pma,0x0818U+offset,ctrl->trsv_reg0206))!=0)return r;
	return regmap_write(udphy->pma,0x081cU+offset,ctrl->trsv_reg0207);
}

static int rk_udphy_dp_apply(rk_udphy*udphy,const phy_configure_opts_dp*opts){
	uint32_t value=0,lane;
	uint8_t bw;
	int r;
	if(opts->set_rate){
		if((r=rk_udphy_dp_rate_to_bw(opts->link_rate,&bw))!=0)return r;
		if((r=regmap_update_bits(udphy->pma,CMN_DP_RSTN_OFFSET,CMN_DP_CMN_RSTN,0))!=0)return r;
		if((r=regmap_update_bits(udphy->pma,CMN_DP_LINK_OFFSET,CMN_DP_TX_LINK_BW,RK_FIELD_PREP(CMN_DP_TX_LINK_BW,bw)))!=0)return r;
		if((r=regmap_update_bits(udphy->pma,CMN_SSC_EN_OFFSET,CMN_ROPLL_SSC_EN,opts->ssc?CMN_ROPLL_SSC_EN:0))!=0)return r;
		if((r=regmap_update_bits(udphy->pma,CMN_DP_RSTN_OFFSET,CMN_DP_CMN_RSTN,CMN_DP_CMN_RSTN))!=0)return r;
		r=rk_udphy_poll(
			udphy,CMN_ANA_ROPLL_DONE_OFFSET,
			CMN_ANA_ROPLL_LOCK_DONE|CMN_ANA_ROPLL_AFC_DONE,
			CMN_ANA_ROPLL_LOCK_DONE|CMN_ANA_ROPLL_AFC_DONE,
			1,1000,&value
		);
		if(r){
			dev_err(udphy->dev,"ROPLL lock timeout (0x%08x)",value);
			return r;
		}
		udphy->bw=bw;
	}
	if(!opts->set_voltages)return 0;
	if((r=rk_udphy_dp_rate_to_bw(opts->link_rate,&bw))!=0)return r;
	for(unsigned i=0;i<opts->lanes;i++){
		lane=udphy->dp_lane_sel[i];
		value=opts->link_rate<=2700?udphy->lane_mux_sel[lane]:0;
		r=regmap_update_bits(
			udphy->pma,
			TRSV_ANA_TX_CLK_OFFSET_N(lane),LN_ANA_TX_SER_TXCLK_INV,
			RK_FIELD_PREP(LN_ANA_TX_SER_TXCLK_INV,value)
		);
		if(r)return r;
		if((r=rk_udphy_dp_set_voltage(udphy,bw,opts->voltage[i],opts->pre[i],lane))!=0)return r;
	}
	return 0;
}

static int rk_udphy_usb3_init(phy*lane){
	rk_udphy*udphy=lane?lane->private:NULL;
	int r=0;
	if(unlikely(!udphy))return EINVAL;
	if((r=mutex_lock(&udphy->lock))!=0)return r;
	if(!(udphy->mode&UDPHY_MODE_USB)||udphy->high_speed_only)
		r=rk_udphy_u3_port_disable(udphy,true);
	mutex_unlock(&udphy->lock);
	return r;
}

static int rk_udphy_usb3_power_on(phy*lane){
	rk_udphy*udphy=lane?lane->private:NULL;
	int r;
	if(unlikely(!udphy))return EINVAL;
	if((r=mutex_lock(&udphy->lock))!=0)return r;
	if(!(udphy->mode&UDPHY_MODE_USB)||udphy->high_speed_only){
		r=rk_udphy_u3_port_disable(udphy,true);
		goto out;
	}
	if((r=rk_udphy_shared_power_on(udphy,UDPHY_MODE_USB))!=0)goto out;
	if((r=rk_udphy_u3_port_disable(udphy,false))!=0)
		rk_udphy_shared_power_off(udphy,UDPHY_MODE_USB);
out:
	mutex_unlock(&udphy->lock);
	return r;
}

static void rk_udphy_usb3_power_off(phy*lane){
	rk_udphy*udphy=lane?lane->private:NULL;
	if(!udphy||mutex_lock(&udphy->lock)!=0)return;
	if((udphy->mode&UDPHY_MODE_USB)&&!udphy->high_speed_only)
		rk_udphy_shared_power_off(udphy,UDPHY_MODE_USB);
	mutex_unlock(&udphy->lock);
}

static int rk_udphy_usb3_set_mode(phy*lane,phy_mode mode,unsigned submode){
	(void)submode;
	if(unlikely(!lane||!lane->private))return EINVAL;
	return mode>=PHY_MODE_USB_HOST&&mode<=PHY_MODE_USB_OTG?0:ENOTSUP;
}

static int rk_udphy_dp_init(phy*lane){
	rk_udphy*udphy=lane?lane->private:NULL;
	int r;
	if(unlikely(!udphy))return EINVAL;
	if((r=mutex_lock(&udphy->lock))!=0)return r;
	udphy->dp_in_use=true;
	mutex_unlock(&udphy->lock);
	return 0;
}

static void rk_udphy_dp_exit(phy*lane){
	rk_udphy*udphy=lane?lane->private:NULL;
	if(!udphy||mutex_lock(&udphy->lock)!=0)return;
	udphy->dp_in_use=false;
	mutex_unlock(&udphy->lock);
}

static int rk_udphy_dp_power_on(phy*lane){
	rk_udphy*udphy=lane?lane->private:NULL;
	phy_configure_opts_dp apply;
	unsigned lanes;
	int r;
	if(unlikely(!udphy))return EINVAL;
	if((r=mutex_lock(&udphy->lock))!=0)return r;
	lanes=rk_udphy_dplane_count(udphy);
	if(!lanes){
		r=ENOTSUP;
		goto out;
	}
	if((r=rk_udphy_shared_power_on(udphy,UDPHY_MODE_DP))!=0)goto out;
	if((r=rk_udphy_dplane_enable(udphy,lanes))!=0)goto fail;
	if((r=rk_udphy_dplane_select(udphy))!=0)goto fail;
	apply=udphy->dp_opts;
	apply.set_rate=true;
	apply.set_lanes=true;
	apply.set_voltages=true;
	if((r=rk_udphy_dp_apply(udphy,&apply))!=0)goto fail;
	mutex_unlock(&udphy->lock);
	usleep(10000);
	return 0;
fail:
	(void)rk_udphy_dplane_enable(udphy,0);
	rk_udphy_shared_power_off(udphy,UDPHY_MODE_DP);
out:
	mutex_unlock(&udphy->lock);
	return r;
}

static void rk_udphy_dp_power_off(phy*lane){
	rk_udphy*udphy=lane?lane->private:NULL;
	if(!udphy||mutex_lock(&udphy->lock)!=0)return;
	if(udphy->resources_on&&(udphy->status&UDPHY_MODE_DP))
		(void)rk_udphy_dplane_enable(udphy,0);
	if(udphy->status&UDPHY_MODE_DP)
		rk_udphy_shared_power_off(udphy,UDPHY_MODE_DP);
	mutex_unlock(&udphy->lock);
}

static int rk_udphy_dp_configure(phy*lane,const void*options){
	rk_udphy*udphy=lane?lane->private:NULL;
	const phy_configure_opts_dp*opts=options;
	phy_configure_opts_dp next,apply;
	int r;
	if(unlikely(!udphy||!opts))return EINVAL;
	if((r=mutex_lock(&udphy->lock))!=0)return r;
	if(!(udphy->mode&UDPHY_MODE_DP)){
		r=ENOTSUP;
		goto out;
	}
	if((r=rk_udphy_dp_verify(udphy,opts,&next))!=0)goto out;
	udphy->dp_opts=next;
	if(udphy->status&UDPHY_MODE_DP){
		apply=next;
		apply.set_rate=opts->set_rate;
		apply.set_lanes=opts->set_lanes;
		apply.set_voltages=opts->set_voltages;
		r=rk_udphy_dp_apply(udphy,&apply);
	}
out:
	mutex_unlock(&udphy->lock);
	return r;
}

const phy_ops rk_udphy_usb3_ops={
	.init=rk_udphy_usb3_init,
	.power_on=rk_udphy_usb3_power_on,
	.power_off=rk_udphy_usb3_power_off,
	.set_mode=rk_udphy_usb3_set_mode,
};

const phy_ops rk_udphy_dp_ops={
	.init=rk_udphy_dp_init,
	.exit=rk_udphy_dp_exit,
	.power_on=rk_udphy_dp_power_on,
	.power_off=rk_udphy_dp_power_off,
	.configure=rk_udphy_dp_configure,
};

static int rk_udphy_typec_set_mapping(rk_udphy*udphy,bool flip){
	int r;
	if(unlikely(!udphy))return EINVAL;
	udphy->flip=flip;
	if(flip){
		udphy->dp_lane_sel[0]=0;
		udphy->dp_lane_sel[1]=1;
		udphy->dp_lane_sel[2]=3;
		udphy->dp_lane_sel[3]=2;
		udphy->lane_mux_sel[0]=PHY_LANE_MUX_DP;
		udphy->lane_mux_sel[1]=PHY_LANE_MUX_DP;
		udphy->lane_mux_sel[2]=PHY_LANE_MUX_USB;
		udphy->lane_mux_sel[3]=PHY_LANE_MUX_USB;
		udphy->dp_aux_dout_sel=PHY_AUX_DP_DATA_POL_INVERT;
		udphy->dp_aux_din_sel=PHY_AUX_DP_DATA_POL_INVERT;
			if(udphy->sbu1_dc_gpio&&(r=gpiod_set_value(udphy->sbu1_dc_gpio,true))!=0)return r;
			if(udphy->sbu2_dc_gpio&&(r=gpiod_set_value(udphy->sbu2_dc_gpio,false))!=0)return r;
	}else{
		udphy->dp_lane_sel[0]=2;
		udphy->dp_lane_sel[1]=3;
		udphy->dp_lane_sel[2]=1;
		udphy->dp_lane_sel[3]=0;
		udphy->lane_mux_sel[0]=PHY_LANE_MUX_USB;
		udphy->lane_mux_sel[1]=PHY_LANE_MUX_USB;
		udphy->lane_mux_sel[2]=PHY_LANE_MUX_DP;
		udphy->lane_mux_sel[3]=PHY_LANE_MUX_DP;
		udphy->dp_aux_dout_sel=PHY_AUX_DP_DATA_POL_NORMAL;
		udphy->dp_aux_din_sel=PHY_AUX_DP_DATA_POL_NORMAL;
			if(udphy->sbu1_dc_gpio&&(r=gpiod_set_value(udphy->sbu1_dc_gpio,false))!=0)return r;
			if(udphy->sbu2_dc_gpio&&(r=gpiod_set_value(udphy->sbu2_dc_gpio,true))!=0)return r;
	}
	udphy->mode=UDPHY_MODE_DP_USB;
	return 0;
}

static int rk_udphy_orientation_set(typec_switch_dev*sw,typec_orientation orientation){
	rk_udphy*udphy=typec_switch_get_drvdata(sw);
	bool old_flip;
	uint8_t old_mode;
	int r=0;
	if(unlikely(!udphy))return EINVAL;
	if((r=mutex_lock(&udphy->lock))!=0)return r;
	if(orientation==TYPEC_ORIENTATION_NONE){
		if(udphy->sbu1_dc_gpio&&(r=gpiod_set_value(udphy->sbu1_dc_gpio,false))!=0)goto out;
		if(udphy->sbu2_dc_gpio&&(r=gpiod_set_value(udphy->sbu2_dc_gpio,false))!=0)goto out;
		r=rk_udphy_usb_bvalid_enable(udphy,false);
		goto out;
	}
	if(orientation!=TYPEC_ORIENTATION_NORMAL&&orientation!=TYPEC_ORIENTATION_REVERSE){
		r=EINVAL;
		goto out;
	}
	old_flip=udphy->flip,old_mode=udphy->mode;
	r=rk_udphy_typec_set_mapping(udphy,orientation==TYPEC_ORIENTATION_REVERSE);
	if(r)goto out;
	if((old_flip!=udphy->flip||old_mode!=udphy->mode)&&udphy->resources_on)udphy->mode_change=true;
	r=rk_udphy_usb_bvalid_enable(udphy,true);
out:
	mutex_unlock(&udphy->lock);
	return r;
}

static int rk_udphy_mode_mux_set(typec_mux_dev*mux,const typec_mux_state*state){
	rk_udphy*udphy=typec_mux_get_drvdata(mux);
	const typec_displayport_data*dp;
	uint8_t mode;
	int r=0;
	if(unlikely(!udphy||!state))return EINVAL;
	if((r=mutex_lock(&udphy->lock))!=0)return r;
	switch(state->mode){
	case TYPEC_DP_STATE_C:
	case TYPEC_DP_STATE_E:
		for(unsigned i=0;i<4;i++)
			udphy->lane_mux_sel[i]=PHY_LANE_MUX_DP;
		mode=UDPHY_MODE_DP;
		break;
	case TYPEC_DP_STATE_D:
	default:
		if(udphy->flip){
			udphy->lane_mux_sel[0]=PHY_LANE_MUX_DP;
			udphy->lane_mux_sel[1]=PHY_LANE_MUX_DP;
			udphy->lane_mux_sel[2]=PHY_LANE_MUX_USB;
			udphy->lane_mux_sel[3]=PHY_LANE_MUX_USB;
		}else{
			udphy->lane_mux_sel[0]=PHY_LANE_MUX_USB;
			udphy->lane_mux_sel[1]=PHY_LANE_MUX_USB;
			udphy->lane_mux_sel[2]=PHY_LANE_MUX_DP;
			udphy->lane_mux_sel[3]=PHY_LANE_MUX_DP;
		}
		mode=UDPHY_MODE_DP_USB;
		break;
	}
	if(state->svid==USB_TYPEC_DP_SID){
		dp=state->data;
		if(!dp)r=rk_udphy_dp_hpd_event_trigger(udphy,false);
		else if(dp->status&DP_STATUS_IRQ_HPD){
			if((r=rk_udphy_dp_hpd_event_trigger(udphy,false))==0){
				usleep(750);
				r=rk_udphy_dp_hpd_event_trigger(udphy,true);
			}
		}else if(dp->status&DP_STATUS_HPD_STATE){
			if(udphy->mode!=mode){
				udphy->mode=mode;
				udphy->mode_change=true;
			}
			r=rk_udphy_dp_hpd_event_trigger(udphy,true);
		}else r=rk_udphy_dp_hpd_event_trigger(udphy,false);
	}
	mutex_unlock(&udphy->lock);
	return r;
}

void rk_udphy_unregister_typec(rk_udphy*udphy){
	if(!udphy)return;
	if(udphy->mode_mux){
		typec_mux_unregister(udphy->mode_mux);
		udphy->mode_mux=NULL;
	}
	if(udphy->orientation_switch){
		typec_switch_unregister(udphy->orientation_switch);
		udphy->orientation_switch=NULL;
	}
}

int rk_udphy_register_typec(rk_udphy*udphy){
	typec_switch_desc switch_desc;
	typec_mux_desc mux_desc;
	int r;
	if(unlikely(!udphy||!udphy->dev))return EINVAL;
	if(rk_udphy_property_present(udphy->dev,"orientation-switch")){
		switch_desc=(typec_switch_desc){
			.name="rockchip-usbdp-orientation",
			.of_node=&udphy->dev->of,
			.set=rk_udphy_orientation_set,
			.driver_data=udphy,
		};
		udphy->orientation_switch=typec_switch_register(udphy->dev,&switch_desc);
		if(!udphy->orientation_switch)return errno?:EIO;
	}
	if(rk_udphy_property_present(udphy->dev,"mode-switch")){
		mux_desc=(typec_mux_desc){
			.name="rockchip-usbdp-mux",
			.of_node=&udphy->dev->of,
			.set=rk_udphy_mode_mux_set,
			.driver_data=udphy,
		};
		udphy->mode_mux=typec_mux_register(udphy->dev,&mux_desc);
		if(!udphy->mode_mux){
			r=errno?:EIO;
			rk_udphy_unregister_typec(udphy);
			return r;
		}
	}
	return 0;
}
