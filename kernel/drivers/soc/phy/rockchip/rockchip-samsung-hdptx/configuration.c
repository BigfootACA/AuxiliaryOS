/* SPDX-License-Identifier: GPL-2.0-or-later */
#define TAG "rockchip-hdptx-phy"
#include"rockchip-hdptx.h"
#include"hardware-data.h"

int rk_hdptx_phy_verify_hdmi_config(rk_hdptx_phy*hdptx,phy_configure_opts_hdmi*hdmi_in,rk_hdptx_hdmi_cfg*hdmi_out){
	int i;
	if(hdptx->hdmi_cfg.mode==PHY_HDMI_MODE_FRL){
		unsigned long long frl_rate=100000000ULL*hdmi_in->frl_lanes*hdmi_in->frl_rate_per_lane;
		switch(hdmi_in->frl_rate_per_lane){
		case 3:
		case 6:
		case 8:
		case 10:
		case 12:
			break;
		default:
			return EINVAL;
		}

		if (!hdmi_in->frl_lanes || hdmi_in->frl_lanes > 4)
			return EINVAL;

		if (frl_rate != FRL_8G4L_RATE) {
			for (i = 0; i < ARRAY_SIZE(rk_hdptx_frl_lcpll_cfg); i++)
				if (frl_rate == rk_hdptx_frl_lcpll_cfg[i].rate)
					break;
			if (i == ARRAY_SIZE(rk_hdptx_frl_lcpll_cfg))
				return EINVAL;
		}

		if (hdmi_out)
			hdmi_out->rate = frl_rate;
	} else {
		if (!hdmi_in->tmds_char_rate || hdmi_in->tmds_char_rate > HDMI20_MAX_RATE)
			return EINVAL;

		for (i = 0; i < ARRAY_SIZE(rk_hdptx_tmds_ropll_cfg); i++)
			if (hdmi_in->tmds_char_rate == rk_hdptx_tmds_ropll_cfg[i].rate)
				break;

		if (i == ARRAY_SIZE(rk_hdptx_tmds_ropll_cfg) &&
		!rk_hdptx_phy_clk_pll_calc(hdmi_in->tmds_char_rate, NULL))
			return EINVAL;

		if (hdmi_out)
			hdmi_out->rate = hdmi_in->tmds_char_rate;
	}

	switch (hdmi_in->bpc) {
	case 0:
	case 8:
	case 10:
	case 12:
	case 16:
		break;
	default:
		return EINVAL;
	}

	if (hdmi_out)
		hdmi_out->bpc = hdmi_in->bpc ?: 8;

	return 0;
}

static int rk_hdptx_phy_verify_dp_config(rk_hdptx_phy *hdptx,const phy_configure_opts_dp *dp){
	unsigned lanes=dp->set_lanes?dp->lanes:hdptx->lanes;
	unsigned rate=dp->set_rate?dp->link_rate:hdptx->link_rate;

	if (dp->set_rate) {
		switch (dp->link_rate) {
		case 1620:
		case 2700:
		case 5400:
			break;
		default:
			return EINVAL;
		}
	}

	if (dp->set_lanes) {
		switch (dp->lanes) {
		case 1:
		case 2:
		case 4:
			break;
		default:
			return EINVAL;
		}
	}

	if (dp->set_voltages) {
		if(!lanes||!rate)return EINVAL;
		for(unsigned i=0;i<lanes;i++){
			if (dp->voltage[i] > 3 || dp->pre[i] > 3)
				return EINVAL;

			if (dp->voltage[i] + dp->pre[i] > 3)
				return EINVAL;
		}
	}

	return 0;
}

int rk_hdptx_phy_set_rate(rk_hdptx_phy *hdptx,phy_configure_opts_dp *dp){
	uint32_t bw, status;
	uint32_t mask,value;
	int ret;

	regmap_write(hdptx->grf,GRF_HDPTX_CON0,HDPTX_I_PLL_EN<<16|FIELD_PREP(HDPTX_I_PLL_EN,0x0));

	switch (dp->link_rate) {
	case 1620:
		bw = DP_BW_RBR;
		break;
	case 2700:
		bw = DP_BW_HBR;
		break;
	case 5400:
		bw = DP_BW_HBR2;
		break;
	default:
		return EINVAL;
	}
	hdptx->link_rate = dp->link_rate;

	mask=OVRD_LCPLL_EN_MASK|LCPLL_EN_MASK;
	value=FIELD_PREP(OVRD_LCPLL_EN_MASK,0x1)|FIELD_PREP(LCPLL_EN_MASK,0x0);
	regmap_update_bits(hdptx->regmap,CMN_REG(0008),mask,value);

	mask=OVRD_ROPLL_EN_MASK|ROPLL_EN_MASK;
	value=FIELD_PREP(OVRD_ROPLL_EN_MASK,0x1)|FIELD_PREP(ROPLL_EN_MASK,0x1);
	regmap_update_bits(hdptx->regmap,CMN_REG(003d),mask,value);

	if (dp->ssc) {
		mask=OVRD_ROPLL_SSC_EN_MASK|ROPLL_SSC_EN_MASK;
		value=FIELD_PREP(OVRD_ROPLL_SSC_EN_MASK,0x1)|FIELD_PREP(ROPLL_SSC_EN_MASK,0x1);
		regmap_update_bits(hdptx->regmap,CMN_REG(0074),mask,value);
		regmap_write(hdptx->regmap,CMN_REG(0075),FIELD_PREP(ANA_ROPLL_SSC_FM_DEVIATION_MASK,0xc));
		regmap_update_bits(hdptx->regmap,CMN_REG(0076),ANA_ROPLL_SSC_FM_FREQ_MASK,FIELD_PREP(ANA_ROPLL_SSC_FM_FREQ_MASK,0x1f));
		regmap_update_bits(hdptx->regmap,CMN_REG(0099),SSC_EN_MASK,FIELD_PREP(SSC_EN_MASK,0x2));
	} else {
		mask=OVRD_ROPLL_SSC_EN_MASK|ROPLL_SSC_EN_MASK;
		value=FIELD_PREP(OVRD_ROPLL_SSC_EN_MASK,0x1)|FIELD_PREP(ROPLL_SSC_EN_MASK,0x0);
		regmap_update_bits(hdptx->regmap,CMN_REG(0074),mask,value);
		regmap_write(hdptx->regmap,CMN_REG(0075),FIELD_PREP(ANA_ROPLL_SSC_FM_DEVIATION_MASK,0x20));
		regmap_update_bits(hdptx->regmap,CMN_REG(0076),ANA_ROPLL_SSC_FM_FREQ_MASK,FIELD_PREP(ANA_ROPLL_SSC_FM_FREQ_MASK,0xc));
		regmap_update_bits(hdptx->regmap,CMN_REG(0099),SSC_EN_MASK,FIELD_PREP(SSC_EN_MASK,0x0));
	}

	regmap_update_bits(hdptx->regmap,CMN_REG(0095),DP_TX_LINK_BW_MASK,FIELD_PREP(DP_TX_LINK_BW_MASK,bw));

	regmap_write(hdptx->grf,GRF_HDPTX_CON0,HDPTX_I_PLL_EN<<16|FIELD_PREP(HDPTX_I_PLL_EN,0x1));

	ret=rk_hdptx_poll(hdptx,GRF_HDPTX_STATUS,HDPTX_O_PLL_LOCK_DONE,HDPTX_O_PLL_LOCK_DONE,50,1000,&status);
	if (ret) {
		dev_err(hdptx->dev, "Failed to get phy pll lock: %d\n", ret);
		return ret;
	}

	return 0;
}

int rk_hdptx_phy_set_lanes(rk_hdptx_phy *hdptx,phy_configure_opts_dp *dp){
	hdptx->lanes = dp->lanes;

	regmap_update_bits(hdptx->regmap,LNTOP_REG(0207),LANE_EN_MASK,FIELD_PREP(LANE_EN_MASK,(1U<<hdptx->lanes)-1U));

	return 0;
}

static void rk_hdptx_phy_set_voltage(rk_hdptx_phy *hdptx,phy_configure_opts_dp *dp,uint8_t lane){
	const struct tx_drv_ctrl *ctrl;
	uint32_t offset = lane * 0x400;
	uint32_t mask,value;

	switch (hdptx->link_rate) {
	case 1620:
		ctrl = &tx_drv_ctrl_rbr[dp->voltage[lane]][dp->pre[lane]];
		regmap_update_bits(hdptx->regmap,LANE_REG(030a)+offset,LN_TX_JEQ_EVEN_CTRL_RBR_MASK,FIELD_PREP(LN_TX_JEQ_EVEN_CTRL_RBR_MASK,ctrl->tx_jeq_even_ctrl));
		regmap_update_bits(hdptx->regmap,LANE_REG(030c)+offset,LN_TX_JEQ_ODD_CTRL_RBR_MASK,FIELD_PREP(LN_TX_JEQ_ODD_CTRL_RBR_MASK,ctrl->tx_jeq_odd_ctrl));
		regmap_update_bits(hdptx->regmap,LANE_REG(0311)+offset,LN_TX_SER_40BIT_EN_RBR_MASK,FIELD_PREP(LN_TX_SER_40BIT_EN_RBR_MASK,0x1));
		break;
	case 2700:
		ctrl = &tx_drv_ctrl_hbr[dp->voltage[lane]][dp->pre[lane]];
		regmap_update_bits(hdptx->regmap,LANE_REG(030b)+offset,LN_TX_JEQ_EVEN_CTRL_HBR_MASK,FIELD_PREP(LN_TX_JEQ_EVEN_CTRL_HBR_MASK,ctrl->tx_jeq_even_ctrl));
		regmap_update_bits(hdptx->regmap,LANE_REG(030d)+offset,LN_TX_JEQ_ODD_CTRL_HBR_MASK,FIELD_PREP(LN_TX_JEQ_ODD_CTRL_HBR_MASK,ctrl->tx_jeq_odd_ctrl));
		regmap_update_bits(hdptx->regmap,LANE_REG(0311)+offset,LN_TX_SER_40BIT_EN_HBR_MASK,FIELD_PREP(LN_TX_SER_40BIT_EN_HBR_MASK,0x1));
		break;
	case 5400:
	default:
		ctrl = &tx_drv_ctrl_hbr2[dp->voltage[lane]][dp->pre[lane]];
		regmap_update_bits(hdptx->regmap,LANE_REG(030b)+offset,LN_TX_JEQ_EVEN_CTRL_HBR2_MASK,FIELD_PREP(LN_TX_JEQ_EVEN_CTRL_HBR2_MASK,ctrl->tx_jeq_even_ctrl));
		regmap_update_bits(hdptx->regmap,LANE_REG(030d)+offset,LN_TX_JEQ_ODD_CTRL_HBR2_MASK,FIELD_PREP(LN_TX_JEQ_ODD_CTRL_HBR2_MASK,ctrl->tx_jeq_odd_ctrl));
		regmap_update_bits(hdptx->regmap,LANE_REG(0311)+offset,LN_TX_SER_40BIT_EN_HBR2_MASK,FIELD_PREP(LN_TX_SER_40BIT_EN_HBR2_MASK,0x1));
		break;
	}

	mask=OVRD_LN_TX_DRV_LVL_CTRL_MASK|LN_TX_DRV_LVL_CTRL_MASK;
	value=FIELD_PREP(OVRD_LN_TX_DRV_LVL_CTRL_MASK,0x1)|FIELD_PREP(LN_TX_DRV_LVL_CTRL_MASK,ctrl->tx_drv_lvl_ctrl);
	regmap_update_bits(hdptx->regmap,LANE_REG(0303)+offset,mask,value);
	mask=OVRD_LN_TX_DRV_POST_LVL_CTRL_MASK|LN_TX_DRV_POST_LVL_CTRL_MASK;
	value=FIELD_PREP(OVRD_LN_TX_DRV_POST_LVL_CTRL_MASK,0x1)|FIELD_PREP(LN_TX_DRV_POST_LVL_CTRL_MASK,ctrl->tx_drv_post_lvl_ctrl);
	regmap_update_bits(hdptx->regmap,LANE_REG(0304)+offset,mask,value);
	mask=OVRD_LN_TX_DRV_PRE_LVL_CTRL_MASK|LN_TX_DRV_PRE_LVL_CTRL_MASK;
	value=FIELD_PREP(OVRD_LN_TX_DRV_PRE_LVL_CTRL_MASK,0x1)|FIELD_PREP(LN_TX_DRV_PRE_LVL_CTRL_MASK,ctrl->tx_drv_pre_lvl_ctrl);
	regmap_update_bits(hdptx->regmap,LANE_REG(0305)+offset,mask,value);
	mask=LN_ANA_TX_DRV_IDRV_IDN_CTRL_MASK|LN_ANA_TX_DRV_IDRV_IUP_CTRL_MASK|LN_ANA_TX_DRV_ACCDRV_EN_MASK;
	value=FIELD_PREP(LN_ANA_TX_DRV_IDRV_IDN_CTRL_MASK,ctrl->ana_tx_drv_idrv_idn_ctrl);
	value|=FIELD_PREP(LN_ANA_TX_DRV_IDRV_IUP_CTRL_MASK,ctrl->ana_tx_drv_idrv_iup_ctrl);
	value|=FIELD_PREP(LN_ANA_TX_DRV_ACCDRV_EN_MASK,ctrl->ana_tx_drv_accdrv_en);
	regmap_update_bits(hdptx->regmap,LANE_REG(0306)+offset,mask,value);
	mask=LN_ANA_TX_DRV_ACCDRV_POL_SEL_MASK|LN_ANA_TX_DRV_ACCDRV_CTRL_MASK;
	value=FIELD_PREP(LN_ANA_TX_DRV_ACCDRV_POL_SEL_MASK,0x1)|FIELD_PREP(LN_ANA_TX_DRV_ACCDRV_CTRL_MASK,ctrl->ana_tx_drv_accdrv_ctrl);
	regmap_update_bits(hdptx->regmap,LANE_REG(0307)+offset,mask,value);
	regmap_update_bits(hdptx->regmap,LANE_REG(030a)+offset,LN_ANA_TX_JEQ_EN_MASK,FIELD_PREP(LN_ANA_TX_JEQ_EN_MASK,ctrl->ana_tx_jeq_en));
	regmap_update_bits(hdptx->regmap,LANE_REG(0310)+offset,LN_ANA_TX_SYNC_LOSS_DET_MODE_MASK,FIELD_PREP(LN_ANA_TX_SYNC_LOSS_DET_MODE_MASK,0x3));
	regmap_update_bits(hdptx->regmap,LANE_REG(0316)+offset,LN_ANA_TX_SER_VREG_GAIN_CTRL_MASK,FIELD_PREP(LN_ANA_TX_SER_VREG_GAIN_CTRL_MASK,0x2));
	regmap_update_bits(hdptx->regmap,LANE_REG(031b)+offset,LN_ANA_TX_RESERVED_MASK,FIELD_PREP(LN_ANA_TX_RESERVED_MASK,0x1));
}

int rk_hdptx_phy_set_voltages(rk_hdptx_phy *hdptx,phy_configure_opts_dp *dp){
	uint8_t lane;
	uint32_t status;
	int ret;

	for (lane = 0; lane < hdptx->lanes; lane++)
		rk_hdptx_phy_set_voltage(hdptx, dp, lane);

	reset_control_deassert(hdptx->resets[RST_LANE]);

	ret=rk_hdptx_poll(hdptx,GRF_HDPTX_STATUS,HDPTX_O_PHY_RDY,HDPTX_O_PHY_RDY,50,5000,&status);
	if (ret) {
		dev_err(hdptx->dev, "Failed to get phy ready: %d\n", ret);
		return ret;
	}

	return 0;
}

static int rk_hdptx_phy_set_mode(phy*lane,phy_mode mode,unsigned submode){
	rk_hdptx_phy*hdptx=lane?lane->private:NULL;
	int r;
	if(unlikely(!hdptx))return EINVAL;
	if(mode==PHY_MODE_DP){
		if((r=mutex_lock(&hdptx->lock))!=0)return r;
		r=hdptx->usage_count&&lane->mode!=mode?EBUSY:0;
		mutex_unlock(&hdptx->lock);
		return r;
	}
	if(mode!=PHY_MODE_HDMI){
		dev_err(lane->dev,"invalid PHY mode: %d",mode);
		return EINVAL;
	}
	if(submode!=PHY_HDMI_MODE_TMDS&&submode!=PHY_HDMI_MODE_FRL){
		dev_err(lane->dev,"invalid HDMI mode: %u",submode);
		return EINVAL;
	}
	if((r=mutex_lock(&hdptx->lock))!=0)return r;
	if(hdptx->usage_count&&(lane->mode!=mode||hdptx->hdmi_cfg.mode!=submode))r=EBUSY;
	else hdptx->hdmi_cfg.mode=submode,r=0;
	mutex_unlock(&hdptx->lock);
	if(r)return r;
	return 0;
}

static int rk_hdptx_phy_configure(phy*lane,const void*options){
	rk_hdptx_phy*hdptx=lane?lane->private:NULL;
	int ret=0;
	if(unlikely(!hdptx||!options))return EINVAL;
	if(lane->mode!=PHY_MODE_DP){
		const phy_configure_opts_hdmi*hdmi=options;
		ret=rk_hdptx_phy_verify_hdmi_config(hdptx,(phy_configure_opts_hdmi*)hdmi,&hdptx->hdmi_cfg);
		if(ret)return ret;
		hdptx->restrict_rate_change=true;
		dev_dbg(hdptx->dev,"HDMI rate=%llu bpc=%u",(unsigned long long)hdptx->hdmi_cfg.rate,hdptx->hdmi_cfg.bpc);
		return 0;
	}

	const phy_configure_opts_dp*dp=options;
	if((ret=rk_hdptx_phy_verify_dp_config(hdptx,dp))!=0)return ret;
	if((ret=mutex_lock(&hdptx->lock))!=0)return ret;
	if(dp->set_rate){
		hdptx->dp_cfg.link_rate=dp->link_rate;
		hdptx->dp_cfg.ssc=dp->ssc;
		hdptx->dp_cfg.set_rate=true;
	}
	if(dp->set_lanes){
		hdptx->dp_cfg.lanes=dp->lanes;
		hdptx->dp_cfg.set_lanes=true;
	}
	if(dp->set_voltages){
		unsigned lanes=dp->set_lanes?dp->lanes:hdptx->lanes;
		for(unsigned i=0;i<lanes;i++){
			hdptx->dp_cfg.voltage[i]=dp->voltage[i];
			hdptx->dp_cfg.pre[i]=dp->pre[i];
		}
		hdptx->dp_cfg.set_voltages=true;
	}
	if(hdptx->usage_count){
		if(dp->set_rate&&(ret=rk_hdptx_phy_set_rate(hdptx,&hdptx->dp_cfg))!=0)goto out;
		if(dp->set_lanes&&(ret=rk_hdptx_phy_set_lanes(hdptx,&hdptx->dp_cfg))!=0)goto out;
		if(dp->set_voltages)
			ret=rk_hdptx_phy_set_voltages(hdptx,&hdptx->dp_cfg);
	}
out:
	mutex_unlock(&hdptx->lock);
	return ret;
}

const phy_ops rk_hdptx_phy_ops={
	.power_on  = rk_hdptx_phy_power_on,
	.power_off = rk_hdptx_phy_power_off,
	.set_mode = rk_hdptx_phy_set_mode,
	.configure = rk_hdptx_phy_configure,
};
