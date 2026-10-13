/* SPDX-License-Identifier: GPL-2.0-or-later */
#define TAG "rockchip-hdptx-phy"
#include"rockchip-hdptx.h"

static void rk_hdptx_dp_reset(rk_hdptx_phy*hdptx){
	reset_control_assert(hdptx->resets[RST_LANE]);
	reset_control_assert(hdptx->resets[RST_CMN]);
	reset_control_assert(hdptx->resets[RST_INIT]);
	reset_control_assert(hdptx->resets[RST_APB]);
	usleep(10);
	reset_control_deassert(hdptx->resets[RST_APB]);
	regmap_update_bits(
		hdptx->regmap,LANE_REG(0301),OVRD_LN_TX_DRV_EI_EN_MASK|LN_TX_DRV_EI_EN_MASK,
		FIELD_PREP(OVRD_LN_TX_DRV_EI_EN_MASK,1)|FIELD_PREP(LN_TX_DRV_EI_EN_MASK,0)
	);
	regmap_update_bits(
		hdptx->regmap,LANE_REG(0401),OVRD_LN_TX_DRV_EI_EN_MASK|LN_TX_DRV_EI_EN_MASK,
		FIELD_PREP(OVRD_LN_TX_DRV_EI_EN_MASK,1)|FIELD_PREP(LN_TX_DRV_EI_EN_MASK,0)
	);
	regmap_update_bits(
		hdptx->regmap,LANE_REG(0501),OVRD_LN_TX_DRV_EI_EN_MASK|LN_TX_DRV_EI_EN_MASK,
		FIELD_PREP(OVRD_LN_TX_DRV_EI_EN_MASK,1)|FIELD_PREP(LN_TX_DRV_EI_EN_MASK,0)
	);
	regmap_update_bits(
		hdptx->regmap,LANE_REG(0601),OVRD_LN_TX_DRV_EI_EN_MASK|LN_TX_DRV_EI_EN_MASK,
		FIELD_PREP(OVRD_LN_TX_DRV_EI_EN_MASK,1)|FIELD_PREP(LN_TX_DRV_EI_EN_MASK,0)
	);
	regmap_write(hdptx->grf,GRF_HDPTX_CON0,HDPTX_I_PLL_EN<<16|FIELD_PREP(HDPTX_I_PLL_EN,0x0));
	regmap_write(hdptx->grf,GRF_HDPTX_CON0,HDPTX_I_BIAS_EN<<16|FIELD_PREP(HDPTX_I_BIAS_EN,0x0));
	regmap_write(hdptx->grf,GRF_HDPTX_CON0,HDPTX_I_BGR_EN<<16|FIELD_PREP(HDPTX_I_BGR_EN,0x0));
}

int rk_hdptx_enable_clocks(rk_hdptx_phy*hdptx){
	int r;
	if(hdptx->clocks_on)return 0;
	if((r=clk_prepare_enable(hdptx->clks[0]))!=0)return r;
	if((r=clk_prepare_enable(hdptx->clks[1]))!=0){
		clk_disable_unprepare(hdptx->clks[0]);
		return r;
	}
	hdptx->clocks_on=true;
	return 0;
}

void rk_hdptx_disable_clocks(rk_hdptx_phy*hdptx){
	if(!hdptx->clocks_on)return;
	clk_disable_unprepare(hdptx->clks[1]);
	clk_disable_unprepare(hdptx->clks[0]);
	hdptx->clocks_on=false;
}

int rk_hdptx_phy_consumer_get(rk_hdptx_phy*hdptx){
	phy_mode mode;
	uint32_t status;
	int ret;
	if(unlikely(!hdptx))return EINVAL;
	if((ret=mutex_lock(&hdptx->lock))!=0)return ret;
	if(hdptx->usage_count++){
		mutex_unlock(&hdptx->lock);
		return 0;
	}
	if((ret=rk_hdptx_enable_clocks(hdptx))!=0)goto fail_usage;
	mode=hdptx->lane.mode;
	if((ret=regmap_read(hdptx->grf,GRF_HDPTX_STATUS,&status))!=0)goto fail_clocks;
	if(status&HDPTX_O_PLL_LOCK_DONE)dev_warn(hdptx->dev,"PLL was already locked before first consumer");
	if(mode==PHY_MODE_DP)rk_hdptx_dp_reset(hdptx);
	else if((ret=rk_hdptx_pll_cmn_config(hdptx))!=0)goto fail_clocks;
	mutex_unlock(&hdptx->lock);
	return 0;
fail_clocks:
	rk_hdptx_disable_clocks(hdptx);
fail_usage:
	hdptx->usage_count=0;
	mutex_unlock(&hdptx->lock);
	return ret;
}

int rk_hdptx_phy_consumer_put(rk_hdptx_phy*hdptx,bool force){
	int r;
	if(unlikely(!hdptx))return EINVAL;
	if((r=mutex_lock(&hdptx->lock))!=0)return r;
	if(!hdptx->usage_count){
		mutex_unlock(&hdptx->lock);
		return force?0:EINVAL;
	}
	if(--hdptx->usage_count){
		mutex_unlock(&hdptx->lock);
		return 0;
	}
	if(hdptx->lane.mode==PHY_MODE_DP)rk_hdptx_dp_reset(hdptx);
	else rk_hdptx_phy_disable(hdptx);
	rk_hdptx_disable_clocks(hdptx);
	mutex_unlock(&hdptx->lock);
	return 0;
}

static void rk_hdptx_dp_pll_init(rk_hdptx_phy*hdptx){
	regmap_update_bits(hdptx->regmap,CMN_REG(003c),ANA_LCPLL_RESERVED7_MASK,FIELD_PREP(ANA_LCPLL_RESERVED7_MASK,0x1));
	regmap_update_bits(
		hdptx->regmap,CMN_REG(0046),ROPLL_ANA_CPP_CTRL_COARSE_MASK|ROPLL_ANA_CPP_CTRL_FINE_MASK,
		FIELD_PREP(ROPLL_ANA_CPP_CTRL_COARSE_MASK,0xe)|FIELD_PREP(ROPLL_ANA_CPP_CTRL_FINE_MASK,0xe)
	);
	regmap_update_bits(
		hdptx->regmap,CMN_REG(0047),ROPLL_ANA_LPF_C_SEL_COARSE_MASK|ROPLL_ANA_LPF_C_SEL_FINE_MASK,
		FIELD_PREP(ROPLL_ANA_LPF_C_SEL_COARSE_MASK,0x4)|FIELD_PREP(ROPLL_ANA_LPF_C_SEL_FINE_MASK,0x4)
	);
	regmap_write(hdptx->regmap,CMN_REG(0051),FIELD_PREP(ROPLL_PMS_MDIV_MASK,0x87));
	regmap_write(hdptx->regmap,CMN_REG(0052),FIELD_PREP(ROPLL_PMS_MDIV_MASK,0x71));
	regmap_write(hdptx->regmap,CMN_REG(0053),FIELD_PREP(ROPLL_PMS_MDIV_MASK,0x71));
	regmap_write(hdptx->regmap,CMN_REG(0055),FIELD_PREP(ROPLL_PMS_MDIV_AFC_MASK,0x87));
	regmap_write(hdptx->regmap,CMN_REG(0056),FIELD_PREP(ROPLL_PMS_MDIV_AFC_MASK,0x71));
	regmap_write(hdptx->regmap,CMN_REG(0057),FIELD_PREP(ROPLL_PMS_MDIV_AFC_MASK,0x71));
	regmap_write(
		hdptx->regmap,CMN_REG(0059),FIELD_PREP(ANA_ROPLL_PMS_PDIV_MASK,0x1)|FIELD_PREP(ANA_ROPLL_PMS_REFDIV_MASK,0x1)
	);
	regmap_write(hdptx->regmap,CMN_REG(005a),FIELD_PREP(ROPLL_PMS_SDIV_RBR_MASK,0x3)|FIELD_PREP(ROPLL_PMS_SDIV_HBR_MASK,0x1));
	regmap_update_bits(hdptx->regmap,CMN_REG(005b),ROPLL_PMS_SDIV_HBR2_MASK,FIELD_PREP(ROPLL_PMS_SDIV_HBR2_MASK,0x0));
	regmap_update_bits(hdptx->regmap,CMN_REG(005e),ROPLL_SDM_EN_MASK,FIELD_PREP(ROPLL_SDM_EN_MASK,0x1));
	regmap_update_bits(
		hdptx->regmap,CMN_REG(005e),OVRD_ROPLL_SDM_RSTN_MASK|ROPLL_SDM_RSTN_MASK,
		FIELD_PREP(OVRD_ROPLL_SDM_RSTN_MASK,0x1)|FIELD_PREP(ROPLL_SDM_RSTN_MASK,0x1)
	);
	regmap_update_bits(hdptx->regmap,CMN_REG(005e),ROPLL_SDC_FRAC_EN_RBR_MASK,FIELD_PREP(ROPLL_SDC_FRAC_EN_RBR_MASK,0x1));
	regmap_update_bits(hdptx->regmap,CMN_REG(005e),ROPLL_SDC_FRAC_EN_HBR_MASK,FIELD_PREP(ROPLL_SDC_FRAC_EN_HBR_MASK,0x1));
	regmap_update_bits(hdptx->regmap,CMN_REG(005e),ROPLL_SDC_FRAC_EN_HBR2_MASK,FIELD_PREP(ROPLL_SDC_FRAC_EN_HBR2_MASK,0x1));
	regmap_update_bits(
		hdptx->regmap,CMN_REG(005f),OVRD_ROPLL_SDC_RSTN_MASK|ROPLL_SDC_RSTN_MASK,
		FIELD_PREP(OVRD_ROPLL_SDC_RSTN_MASK,0x1)|FIELD_PREP(ROPLL_SDC_RSTN_MASK,0x1)
	);
	regmap_write(hdptx->regmap,CMN_REG(0060),FIELD_PREP(ROPLL_SDM_DENOMINATOR_MASK,0x21));
	regmap_write(hdptx->regmap,CMN_REG(0061),FIELD_PREP(ROPLL_SDM_DENOMINATOR_MASK,0x27));
	regmap_write(hdptx->regmap,CMN_REG(0062),FIELD_PREP(ROPLL_SDM_DENOMINATOR_MASK,0x27));

	regmap_update_bits(
		hdptx->regmap,CMN_REG(0064),ROPLL_SDM_NUM_SIGN_RBR_MASK|ROPLL_SDM_NUM_SIGN_HBR_MASK|ROPLL_SDM_NUM_SIGN_HBR2_MASK,
		FIELD_PREP(ROPLL_SDM_NUM_SIGN_RBR_MASK,0x0)|FIELD_PREP(ROPLL_SDM_NUM_SIGN_HBR_MASK,0x1)|FIELD_PREP(ROPLL_SDM_NUM_SIGN_HBR2_MASK,0x1)
	);
	regmap_write(hdptx->regmap,CMN_REG(0065),FIELD_PREP(ROPLL_SDM_NUM_MASK,0x0));
	regmap_write(hdptx->regmap,CMN_REG(0066),FIELD_PREP(ROPLL_SDM_NUM_MASK,0xd));
	regmap_write(hdptx->regmap,CMN_REG(0067),FIELD_PREP(ROPLL_SDM_NUM_MASK,0xd));
	regmap_update_bits(hdptx->regmap,CMN_REG(0069),ROPLL_SDC_N_RBR_MASK,FIELD_PREP(ROPLL_SDC_N_RBR_MASK,0x2));
	regmap_update_bits(
		hdptx->regmap,CMN_REG(006a),ROPLL_SDC_N_HBR_MASK|ROPLL_SDC_N_HBR2_MASK,
		FIELD_PREP(ROPLL_SDC_N_HBR_MASK,0x1)|FIELD_PREP(ROPLL_SDC_N_HBR2_MASK,0x1)
	);
	regmap_write(hdptx->regmap,CMN_REG(006c),FIELD_PREP(ROPLL_SDC_NUM_MASK,0x3));
	regmap_write(hdptx->regmap,CMN_REG(006d),FIELD_PREP(ROPLL_SDC_NUM_MASK,0x7));
	regmap_write(hdptx->regmap,CMN_REG(006e),FIELD_PREP(ROPLL_SDC_NUM_MASK,0x7));
	regmap_write(hdptx->regmap,CMN_REG(0070),FIELD_PREP(ROPLL_SDC_DENO_MASK,0x8));
	regmap_write(hdptx->regmap,CMN_REG(0071),FIELD_PREP(ROPLL_SDC_DENO_MASK,0x18));
	regmap_write(hdptx->regmap,CMN_REG(0072),FIELD_PREP(ROPLL_SDC_DENO_MASK,0x18));
	regmap_update_bits(
		hdptx->regmap,CMN_REG(0074),OVRD_ROPLL_SDC_NDIV_RSTN_MASK|ROPLL_SDC_NDIV_RSTN_MASK,
		FIELD_PREP(OVRD_ROPLL_SDC_NDIV_RSTN_MASK,0x1)|FIELD_PREP(ROPLL_SDC_NDIV_RSTN_MASK,0x1)
	);
	regmap_update_bits(
		hdptx->regmap,CMN_REG(0077),ANA_ROPLL_SSC_CLK_DIV_SEL_MASK,FIELD_PREP(ANA_ROPLL_SSC_CLK_DIV_SEL_MASK,0x1)
	);
	regmap_update_bits(
		hdptx->regmap,CMN_REG(0081),ANA_PLL_CD_TX_SER_RATE_SEL_MASK,FIELD_PREP(ANA_PLL_CD_TX_SER_RATE_SEL_MASK,0x0)
	);
	regmap_update_bits(
		hdptx->regmap,CMN_REG(0081),ANA_PLL_CD_HSCLK_EAST_EN_MASK|ANA_PLL_CD_HSCLK_WEST_EN_MASK,
		FIELD_PREP(ANA_PLL_CD_HSCLK_EAST_EN_MASK,0x1)|FIELD_PREP(ANA_PLL_CD_HSCLK_WEST_EN_MASK,0x0)
	);
	regmap_update_bits(
		hdptx->regmap,CMN_REG(0082),ANA_PLL_CD_VREG_GAIN_CTRL_MASK,FIELD_PREP(ANA_PLL_CD_VREG_GAIN_CTRL_MASK,0x4)
	);
	regmap_update_bits(hdptx->regmap,CMN_REG(0083),ANA_PLL_CD_VREG_ICTRL_MASK,FIELD_PREP(ANA_PLL_CD_VREG_ICTRL_MASK,0x1));
	regmap_update_bits(hdptx->regmap,CMN_REG(0084),PLL_LCRO_CLK_SEL_MASK,FIELD_PREP(PLL_LCRO_CLK_SEL_MASK,0x1));
	regmap_update_bits(
		hdptx->regmap,CMN_REG(0085),ANA_PLL_SYNC_LOSS_DET_MODE_MASK,FIELD_PREP(ANA_PLL_SYNC_LOSS_DET_MODE_MASK,0x3)
	);
	regmap_update_bits(hdptx->regmap,CMN_REG(0087),ANA_PLL_TX_HS_CLK_EN_MASK,FIELD_PREP(ANA_PLL_TX_HS_CLK_EN_MASK,0x1));
	regmap_update_bits(hdptx->regmap,CMN_REG(0097),DIG_CLK_SEL_MASK,FIELD_PREP(DIG_CLK_SEL_MASK,0x1));
	regmap_update_bits(hdptx->regmap,CMN_REG(0099),CMN_ROPLL_ALONE_MODE_MASK,FIELD_PREP(CMN_ROPLL_ALONE_MODE_MASK,0x1));
	regmap_update_bits(hdptx->regmap,CMN_REG(009a),HS_SPEED_SEL_MASK,FIELD_PREP(HS_SPEED_SEL_MASK,0x1));
	regmap_update_bits(hdptx->regmap,CMN_REG(009b),LS_SPEED_SEL_MASK,FIELD_PREP(LS_SPEED_SEL_MASK,0x1));
}

static int rk_hdptx_dp_aux_init(rk_hdptx_phy*hdptx){
	uint32_t status;
	int ret;

	regmap_update_bits(hdptx->regmap,SB_REG(0102),ANA_SB_RXTERM_OFFSP_MASK,FIELD_PREP(ANA_SB_RXTERM_OFFSP_MASK,0x3));
	regmap_update_bits(hdptx->regmap,SB_REG(0103),ANA_SB_RXTERM_OFFSN_MASK,FIELD_PREP(ANA_SB_RXTERM_OFFSN_MASK,0x3));
	regmap_update_bits(hdptx->regmap,SB_REG(0104),SB_AUX_EN_MASK,FIELD_PREP(SB_AUX_EN_MASK,0x1));
	regmap_update_bits(hdptx->regmap,SB_REG(0105),ANA_SB_TX_HLVL_PROG_MASK,FIELD_PREP(ANA_SB_TX_HLVL_PROG_MASK,0x7));
	regmap_update_bits(hdptx->regmap,SB_REG(0106),ANA_SB_TX_LLVL_PROG_MASK,FIELD_PREP(ANA_SB_TX_LLVL_PROG_MASK,0x7));
	regmap_update_bits(hdptx->regmap,SB_REG(010d),ANA_SB_DMRX_LPBK_DATA_MASK,FIELD_PREP(ANA_SB_DMRX_LPBK_DATA_MASK,0x1));
	regmap_update_bits(hdptx->regmap,SB_REG(010f),ANA_SB_VREG_GAIN_CTRL_MASK,FIELD_PREP(ANA_SB_VREG_GAIN_CTRL_MASK,0x0));
	regmap_update_bits(
		hdptx->regmap,SB_REG(0110),ANA_SB_VREG_OUT_SEL_MASK|ANA_SB_VREG_REF_SEL_MASK,
		FIELD_PREP(ANA_SB_VREG_OUT_SEL_MASK,0x1)|FIELD_PREP(ANA_SB_VREG_REF_SEL_MASK,0x1)
	);
	regmap_update_bits(
		hdptx->regmap,SB_REG(0113),SB_RX_RCAL_OPT_CODE_MASK|SB_RX_RTERM_CTRL_MASK,
		FIELD_PREP(SB_RX_RCAL_OPT_CODE_MASK,0x1)|FIELD_PREP(SB_RX_RTERM_CTRL_MASK,0x3)
	);
	regmap_update_bits(
		hdptx->regmap,SB_REG(0114),SB_TG_SB_EN_DELAY_TIME_MASK|SB_TG_RXTERM_EN_DELAY_TIME_MASK,
		FIELD_PREP(SB_TG_SB_EN_DELAY_TIME_MASK,0x2)|FIELD_PREP(SB_TG_RXTERM_EN_DELAY_TIME_MASK,0x2)
	);
	regmap_update_bits(
		hdptx->regmap,SB_REG(0115),SB_READY_DELAY_TIME_MASK|SB_TG_OSC_EN_DELAY_TIME_MASK,
		FIELD_PREP(SB_READY_DELAY_TIME_MASK,0x2)|FIELD_PREP(SB_TG_OSC_EN_DELAY_TIME_MASK,0x2)
	);
	regmap_update_bits(hdptx->regmap,SB_REG(0116),AFC_RSTN_DELAY_TIME_MASK,FIELD_PREP(AFC_RSTN_DELAY_TIME_MASK,0x2));
	regmap_update_bits(hdptx->regmap,SB_REG(0117),FAST_PULSE_TIME_MASK,FIELD_PREP(FAST_PULSE_TIME_MASK,0x4));
	regmap_update_bits(
		hdptx->regmap,SB_REG(0118),SB_TG_EARC_DMRX_RECVRD_CLK_CNT_MASK,FIELD_PREP(SB_TG_EARC_DMRX_RECVRD_CLK_CNT_MASK,0xa)
	);
	regmap_update_bits(hdptx->regmap,SB_REG(011a),SB_TG_CNT_RUN_NO_7_0_MASK,FIELD_PREP(SB_TG_CNT_RUN_NO_7_0_MASK,0x3));
	regmap_update_bits(
		hdptx->regmap,SB_REG(011b),SB_EARC_SIG_DET_BYPASS_MASK|SB_AFC_TOL_MASK,
		FIELD_PREP(SB_EARC_SIG_DET_BYPASS_MASK,0x1)|FIELD_PREP(SB_AFC_TOL_MASK,0x3)
	);
	regmap_update_bits(hdptx->regmap,SB_REG(011c),SB_AFC_STB_NUM_MASK,FIELD_PREP(SB_AFC_STB_NUM_MASK,0x4));
	regmap_update_bits(hdptx->regmap,SB_REG(011d),SB_TG_OSC_CNT_MIN_MASK,FIELD_PREP(SB_TG_OSC_CNT_MIN_MASK,0x67));
	regmap_update_bits(hdptx->regmap,SB_REG(011e),SB_TG_OSC_CNT_MAX_MASK,FIELD_PREP(SB_TG_OSC_CNT_MAX_MASK,0x6a));
	regmap_update_bits(hdptx->regmap,SB_REG(011f),SB_PWM_AFC_CTRL_MASK,FIELD_PREP(SB_PWM_AFC_CTRL_MASK,0x5));
	regmap_update_bits(hdptx->regmap,SB_REG(011f),SB_RCAL_RSTN_MASK,FIELD_PREP(SB_RCAL_RSTN_MASK,0x1));
	regmap_update_bits(hdptx->regmap,SB_REG(0120),SB_AUX_EN_IN_MASK,FIELD_PREP(SB_AUX_EN_IN_MASK,0x1));
	regmap_update_bits(hdptx->regmap,SB_REG(0102),OVRD_SB_RXTERM_EN_MASK,FIELD_PREP(OVRD_SB_RXTERM_EN_MASK,0x1));
	regmap_update_bits(
		hdptx->regmap,SB_REG(0103),OVRD_SB_RX_RESCAL_DONE_MASK,FIELD_PREP(OVRD_SB_RX_RESCAL_DONE_MASK,0x1)
	);
	regmap_update_bits(hdptx->regmap,SB_REG(0104),OVRD_SB_EN_MASK,FIELD_PREP(OVRD_SB_EN_MASK,0x1));
	regmap_update_bits(hdptx->regmap,SB_REG(0104),OVRD_SB_AUX_EN_MASK,FIELD_PREP(OVRD_SB_AUX_EN_MASK,0x1));
	regmap_update_bits(hdptx->regmap,SB_REG(010f),OVRD_SB_VREG_EN_MASK,FIELD_PREP(OVRD_SB_VREG_EN_MASK,0x1));

	regmap_write(hdptx->grf,GRF_HDPTX_CON0,HDPTX_I_BGR_EN<<16|FIELD_PREP(HDPTX_I_BGR_EN,0x1));
	regmap_write(hdptx->grf,GRF_HDPTX_CON0,HDPTX_I_BIAS_EN<<16|FIELD_PREP(HDPTX_I_BIAS_EN,0x1));
	usleep(20);

	reset_control_deassert(hdptx->resets[RST_INIT]);
	usleep(20);
	reset_control_deassert(hdptx->resets[RST_CMN]);
	usleep(20);

	regmap_update_bits(
		hdptx->regmap,SB_REG(0103),OVRD_SB_RX_RESCAL_DONE_MASK,FIELD_PREP(OVRD_SB_RX_RESCAL_DONE_MASK,0x1)
	);
	usleep(100);
	regmap_update_bits(hdptx->regmap,SB_REG(0104),SB_EN_MASK,FIELD_PREP(SB_EN_MASK,0x1));
	usleep(100);
	regmap_update_bits(hdptx->regmap,SB_REG(0102),SB_RXTERM_EN_MASK,FIELD_PREP(SB_RXTERM_EN_MASK,0x1));
	usleep(20);
	regmap_update_bits(hdptx->regmap,SB_REG(010f),SB_VREG_EN_MASK,FIELD_PREP(SB_VREG_EN_MASK,0x1));
	usleep(20);
	regmap_update_bits(hdptx->regmap,SB_REG(0104),SB_AUX_EN_MASK,FIELD_PREP(SB_AUX_EN_MASK,0x1));
	usleep(100);
	ret=rk_hdptx_poll(hdptx,GRF_HDPTX_STATUS,HDPTX_O_SB_RDY,HDPTX_O_SB_RDY,50,1000,&status);
	if(ret){
		dev_err(hdptx->dev,"Failed to get phy sb ready: %d\n",ret);
		return ret;
	}
	return 0;
}

int rk_hdptx_phy_power_on(phy*lane){
	rk_hdptx_phy*hdptx=lane?lane->private:NULL;
	phy_mode mode=lane?lane->mode:PHY_MODE_INVALID;
	int ret,i;
	if(unlikely(!hdptx||mode==PHY_MODE_INVALID))return EINVAL;
	if(mode!=PHY_MODE_DP){
		if(!hdptx->hdmi_cfg.rate)return EINVAL;
		dev_dbg(hdptx->dev,"%s rate=%llu bpc=%u\n",__func__,hdptx->hdmi_cfg.rate,hdptx->hdmi_cfg.bpc);
	}
	if((ret=rk_hdptx_phy_consumer_get(hdptx))!=0)return ret;
	if(mode==PHY_MODE_DP){
		regmap_write(hdptx->grf,GRF_HDPTX_CON0,HDPTX_MODE_SEL<<16|FIELD_PREP(HDPTX_MODE_SEL,0x1));
		for(i=0;i<4;i++){
			regmap_update_bits(
				hdptx->regmap,LANE_REG(031e)+0x400U*i,LN_POLARITY_INV_MASK|LN_LANE_MODE_MASK,
				FIELD_PREP(LN_POLARITY_INV_MASK,0)|FIELD_PREP(LN_LANE_MODE_MASK,1)
			);
		}
		regmap_update_bits(hdptx->regmap,LNTOP_REG(0200),PROTOCOL_SEL_MASK,FIELD_PREP(PROTOCOL_SEL_MASK,0x0));
		regmap_update_bits(hdptx->regmap,LNTOP_REG(0206),DATA_BUS_WIDTH_MASK,FIELD_PREP(DATA_BUS_WIDTH_MASK,0x1));
		regmap_update_bits(
			hdptx->regmap,LNTOP_REG(0206),DATA_BUS_WIDTH_SEL_MASK,FIELD_PREP(DATA_BUS_WIDTH_SEL_MASK,0x0)
		);
		rk_hdptx_dp_pll_init(hdptx);
		ret=rk_hdptx_dp_aux_init(hdptx);
		if(!ret&&hdptx->dp_cfg.set_rate)ret=rk_hdptx_phy_set_rate(hdptx,&hdptx->dp_cfg);
		if(!ret&&hdptx->dp_cfg.set_lanes)ret=rk_hdptx_phy_set_lanes(hdptx,&hdptx->dp_cfg);
		if(!ret&&hdptx->dp_cfg.set_voltages)ret=rk_hdptx_phy_set_voltages(hdptx,&hdptx->dp_cfg);
		if(ret)rk_hdptx_phy_consumer_put(hdptx,true);
	}else{
		regmap_write(hdptx->grf,GRF_HDPTX_CON0,HDPTX_MODE_SEL<<16|FIELD_PREP(HDPTX_MODE_SEL,0x0));
		if(hdptx->hdmi_cfg.mode==PHY_HDMI_MODE_FRL)ret=rk_hdptx_frl_lcpll_mode_config(hdptx);
		else ret=rk_hdptx_tmds_ropll_mode_config(hdptx);
		if(ret)rk_hdptx_phy_consumer_put(hdptx,true);
	}
	return ret;
}

void rk_hdptx_phy_power_off(phy*lane){
	rk_hdptx_phy*hdptx=lane?lane->private:NULL;
	int r;
	if(hdptx&&(r=rk_hdptx_phy_consumer_put(hdptx,false))!=0)dev_warn(hdptx->dev,"failed to power off PHY: %d",r);
}
