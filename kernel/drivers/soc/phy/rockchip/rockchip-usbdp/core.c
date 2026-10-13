/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Rockchip Samsung USBDP combo PHY, adapted from Linux mainline. */

#define TAG "rockchip-usbdp-phy"
#include"rockchip-usbdp.h"
#include"hardware-data.h"

bool rk_udphy_property_present(device*dev,const char*name){
	fdt tree;
	return dev&&name&&(tree=of_node_get_fdt(&dev->of))&&
		fdt_getprop(tree,dev->of.node,name,NULL);
}

int rk_udphy_grf_write(regmap*map,const rk_udphy_grf_reg*reg,bool enable){
	if(unlikely(!map||!reg))return EINVAL;
	return regmap_write(map,reg->offset,enable?reg->enable:reg->disable);
}

static int rk_udphy_write_sequence(rk_udphy*udphy,const rk_udphy_reg_sequence*sequence,unsigned count){
	int r;
	if(unlikely(!udphy||!sequence))return EINVAL;
	for(unsigned i=0;i<count;i++)if((r=regmap_write(udphy->pma,sequence[i].reg,sequence[i].value))!=0)return r;
	return 0;
}

int rk_udphy_poll(rk_udphy*udphy,uint32_t reg,uint32_t mask,uint32_t expected,unsigned interval_us,unsigned timeout_us,uint32_t*last){
	uint32_t value=0;
	int r;
	if(unlikely(!udphy||!mask||!interval_us))return EINVAL;
	for(unsigned elapsed=0;elapsed<=timeout_us;elapsed+=interval_us){
		if((r=regmap_read(udphy->pma,reg,&value))!=0)return r;
		if((value&mask)==expected){
			if(last)*last=value;
			return 0;
		}
		if(elapsed<timeout_us)usleep(interval_us);
	}
	if(last)*last=value;
	return ETIMEDOUT;
}

int rk_udphy_reset_assert_all(rk_udphy*udphy){
	int first=0,r;
	for(unsigned i=0;i<RK_UDPHY_MAX_RESETS;i++)
		if((r=reset_control_assert(udphy->resets[i]))!=0&&!first)first=r;
	return first;
}

int rk_udphy_reset_deassert_all(rk_udphy*udphy){
	int r;
	for(unsigned i=0;i<RK_UDPHY_MAX_RESETS;i++)
		if((r=reset_control_deassert(udphy->resets[i]))!=0)return r;
	return 0;
}

int rk_udphy_enable_clocks(rk_udphy*udphy){
	unsigned i;
	int r;
	if(udphy->clocks_on)return 0;
	for(i=0;i<RK_UDPHY_MAX_CLOCKS;i++)
		if((r=clk_prepare_enable(udphy->clks[i]))!=0){
			while(i)clk_disable_unprepare(udphy->clks[--i]);
			return r;
		}
	udphy->clocks_on=true;
	return 0;
}

void rk_udphy_disable_clocks(rk_udphy*udphy){
	if(!udphy->clocks_on)return;
	for(unsigned i=RK_UDPHY_MAX_CLOCKS;i;i--)
		clk_disable_unprepare(udphy->clks[i-1U]);
	udphy->clocks_on=false;
}

int rk_udphy_supply_enable(rk_udphy*udphy){
	int r;
	if(!udphy->supply||udphy->supply_on)return 0;
	if((r=regulator_enable(udphy->supply))!=0)return r;
	udphy->supply_on=true;
	return 0;
}

void rk_udphy_supply_disable(rk_udphy*udphy){
	if(udphy->supply&&udphy->supply_on){
		(void)regulator_disable(udphy->supply);
		udphy->supply_on=false;
	}
}

int rk_udphy_u3_port_disable(rk_udphy*udphy,bool disable){
	const rk_udphy_grf_reg*reg=udphy->id?
		&udphy->cfg->grfcfg.usb3otg1_cfg:
		&udphy->cfg->grfcfg.usb3otg0_cfg;
	return rk_udphy_grf_write(udphy->usbgrf,reg,disable);
}

int rk_udphy_usb_bvalid_enable(rk_udphy*udphy,bool enable){
	int r;
	if((r=rk_udphy_grf_write(udphy->u2phygrf,&udphy->cfg->grfcfg.bvalid_phy_con,enable))!=0)return r;
	return rk_udphy_grf_write(udphy->u2phygrf,&udphy->cfg->grfcfg.bvalid_grf_con,enable);
}

int rk_udphy_dp_hpd_event_trigger(rk_udphy*udphy,bool hpd){
	if(unlikely(!udphy))return EINVAL;
	if(!udphy->dp_in_use)return 0;
	return rk_udphy_grf_write(udphy->vogrf,&udphy->cfg->vogrfcfg[udphy->id].hpd_trigger,hpd);
}

int rk_udphy_dplane_select(rk_udphy*udphy){
	uint32_t value=0;
	int r;
	if(udphy->mode==UDPHY_MODE_DP){
		value|=2U<<(udphy->dp_lane_sel[2]*2U);
		value|=3U<<(udphy->dp_lane_sel[3]*2U);
	}
	if(udphy->mode&UDPHY_MODE_DP){
		value|=0U<<(udphy->dp_lane_sel[0]*2U);
		value|=1U<<(udphy->dp_lane_sel[1]*2U);
	}
	r=regmap_write(
		udphy->vogrf,
		udphy->cfg->vogrfcfg[udphy->id].dp_lane_reg,
		((DP_AUX_DIN_SEL|DP_AUX_DOUT_SEL|DP_LANE_SEL_ALL)<<16)|
		RK_FIELD_PREP(DP_AUX_DIN_SEL,udphy->dp_aux_din_sel)|
		RK_FIELD_PREP(DP_AUX_DOUT_SEL,udphy->dp_aux_dout_sel)|value
	);
	return r;
}

unsigned rk_udphy_dplane_count(const rk_udphy*udphy){
	if(udphy->mode==UDPHY_MODE_DP)return 4;
	if(udphy->mode==UDPHY_MODE_DP_USB)return 2;
	return 0;
}

int rk_udphy_dplane_enable(rk_udphy*udphy,unsigned lanes){
	uint32_t value=0;
	int r;
	for(unsigned i=0;i<lanes;i++)value|=BIT(udphy->dp_lane_sel[i]);
	r=regmap_update_bits(udphy->pma,CMN_LANE_MUX_AND_EN_OFFSET,CMN_DP_LANE_EN_ALL,RK_FIELD_PREP(CMN_DP_LANE_EN_ALL,value));
	if(r)return r;
	if(!lanes)return regmap_update_bits(udphy->pma,CMN_DP_RSTN_OFFSET,CMN_DP_CMN_RSTN,0);
	return 0;
}

static int rk_udphy_refclk_set(rk_udphy*udphy){
	uint64_t rate=clk_get_rate(udphy->refclk);
	dev_dbg(udphy->dev,"reference clock %llu Hz",(unsigned long long)rate);
	switch(rate){
	case 24000000ULL:
		return rk_udphy_write_sequence(udphy,rk_udphy_24m_refclk_cfg,ARRAYLEN(rk_udphy_24m_refclk_cfg));
	case 26000000ULL:
		return rk_udphy_write_sequence(udphy,rk_udphy_26m_refclk_cfg,ARRAYLEN(rk_udphy_26m_refclk_cfg));
	default:
		dev_err(udphy->dev,"unsupported reference clock %llu Hz",(unsigned long long)rate);
		return EINVAL;
	}
}

static int rk_udphy_status_check(rk_udphy*udphy){
	uint32_t value=0;
	int r;
	if(!(udphy->mode&UDPHY_MODE_USB))return 0;
	r=rk_udphy_poll(
		udphy,CMN_ANA_LCPLL_DONE_OFFSET,
		CMN_ANA_LCPLL_AFC_DONE|CMN_ANA_LCPLL_LOCK_DONE,
		CMN_ANA_LCPLL_AFC_DONE|CMN_ANA_LCPLL_LOCK_DONE,200,100000,
		&value
	);
	if(r){
		dev_err(udphy->dev,"LCPLL lock timeout (0x%08x)",value);
		return r==ETIMEDOUT?EPROBE_DEFER:r;
	}
	if(!udphy->flip)r=rk_udphy_poll(
		udphy,
		TRSV_LN0_MON_RX_CDR_DONE_OFFSET,
		TRSV_LN0_MON_RX_CDR_LOCK_DONE,TRSV_LN0_MON_RX_CDR_LOCK_DONE,
		200,100000,&value
	);
	else r=rk_udphy_poll(
		udphy,TRSV_LN2_MON_RX_CDR_DONE_OFFSET,
		TRSV_LN2_MON_RX_CDR_LOCK_DONE,TRSV_LN2_MON_RX_CDR_LOCK_DONE,
		200,100000,&value
	);
	if(r)dev_err(udphy->dev,"USB RX CDR lock timeout (0x%08x)",value);
	return r;
}

static int rk_udphy_hw_init(rk_udphy*udphy){
	uint32_t mux=0;
	int r;
	if((r=rk_udphy_reset_assert_all(udphy))!=0)return r;
	usleep(10000);
	if((udphy->mode&UDPHY_MODE_USB)&&(r=rk_udphy_grf_write(udphy->udphygrf,&udphy->cfg->grfcfg.rx_lfps,true))!=0)goto fail;
	if((r=rk_udphy_grf_write(udphy->udphygrf,&udphy->cfg->grfcfg.low_pwrn,true))!=0)goto fail;
	if((r=reset_control_deassert(udphy->resets[UDPHY_RESET_PMA_APB]))!=0)goto fail;
	if((r=reset_control_deassert(udphy->resets[UDPHY_RESET_PCS_APB]))!=0)goto fail;
	if((r=rk_udphy_write_sequence(udphy,rk_udphy_init_sequence,ARRAYLEN(rk_udphy_init_sequence)))!=0)goto fail;
	if((r=rk_udphy_refclk_set(udphy))!=0)goto fail;
	for(unsigned i=0;i<4;i++)
		mux|=RK_FIELD_PREP(CMN_DP_LANE_MUX_N(i),udphy->lane_mux_sel[i]);
	if((r=regmap_update_bits(udphy->pma,CMN_LANE_MUX_AND_EN_OFFSET,CMN_DP_LANE_MUX_ALL|CMN_DP_LANE_EN_ALL,mux))!=0)goto fail;
	if((udphy->mode&UDPHY_MODE_USB)&&(r=reset_control_deassert(udphy->resets[UDPHY_RESET_INIT]))!=0)
		goto fail;
	if((udphy->mode&UDPHY_MODE_DP)&&(r=regmap_update_bits(udphy->pma,CMN_DP_RSTN_OFFSET,CMN_DP_INIT_RSTN,CMN_DP_INIT_RSTN))!=0)goto fail;
	usleep(1);
	if(udphy->mode&UDPHY_MODE_USB){
		if((r=reset_control_deassert(udphy->resets[UDPHY_RESET_CMN]))!=0)goto fail;
		if((r=reset_control_deassert(udphy->resets[UDPHY_RESET_LANE]))!=0)goto fail;
	}
	if((r=rk_udphy_status_check(udphy))!=0)goto fail;
	return 0;
fail:
	(void)rk_udphy_reset_assert_all(udphy);
	return r;
}

int rk_udphy_setup(rk_udphy*udphy){
	int r;
	if((r=rk_udphy_supply_enable(udphy))!=0)return r;
	if((r=rk_udphy_enable_clocks(udphy))!=0)goto fail_supply;
	if((r=rk_udphy_hw_init(udphy))!=0)goto fail_clocks;
	udphy->resources_on=true;
	udphy->hw_mode=udphy->mode;
	return 0;
fail_clocks:
	rk_udphy_disable_clocks(udphy);
fail_supply:
	rk_udphy_supply_disable(udphy);
	return r;
}
