/* SPDX-License-Identifier: GPL-2.0-or-later */
#define TAG "rockchip-hdptx-phy"
#include"rockchip-hdptx.h"
#include"hardware-data.h"

static int rk_hdptx_write_sequence(rk_hdptx_phy*hdptx,const rk_hdptx_reg_sequence*sequence,unsigned count){
	int r;
	if(unlikely(!hdptx||!sequence))return EINVAL;
	for(unsigned i=0;i<count;i++)
		if((r=regmap_write(hdptx->regmap,sequence[i].reg,sequence[i].value))!=0)return r;
	return 0;
}

#define rk_hdptx_multi_reg_write(_hdptx,_seq) \
	rk_hdptx_write_sequence((_hdptx),(_seq),ARRAY_SIZE(_seq))

int rk_hdptx_poll(rk_hdptx_phy*hdptx,uint32_t reg,uint32_t mask,uint32_t expected,unsigned interval_us,unsigned timeout_us,uint32_t*last){
	uint32_t value=0;
	int r;
	regmap*map;
	if(unlikely(!hdptx||!mask||!interval_us))return EINVAL;
	map=reg==GRF_HDPTX_STATUS?hdptx->grf:hdptx->regmap;
	for(unsigned elapsed=0;elapsed<=timeout_us;elapsed+=interval_us){
		if((r=regmap_read(map,reg,&value))!=0)return r;
		if((value&mask)==expected){
			if(last)*last=value;
			return 0;
		}
		if(elapsed<timeout_us)usleep(interval_us);
	}
	if(last)*last=value;
	return ETIMEDOUT;
}

static void rk_hdptx_rational_best_approximation(
	uint64_t numerator,
	uint64_t denominator,
	uint64_t max_numerator,
	uint64_t max_denominator,
	unsigned long*best_numerator,
	unsigned long*best_denominator
){
	uint64_t n=numerator,d=denominator,n0=0,d0=1,n1=1,d1=0;
	while(d){
		uint64_t previous=d,a=n/d,n2,d2,t=UINT64_MAX;
		d=n%d,n=previous;
		n2=n0+a*n1,d2=d0+a*d1;
		if(n2>max_numerator||d2>max_denominator){
			if(d1)t=(max_denominator-d0)/d1;
			if(n1){
				uint64_t limit=(max_numerator-n0)/n1;
				if(limit<t)t=limit;
			}
			if(!d1||2U*t>a||(2U*t==a&&d0*previous>d1*d)){
				n1=n0+t*n1,d1=d0+t*d1;
			}
			break;
		}
		n0=n1,n1=n2,d0=d1,d1=d2;
	}
	*best_numerator=(unsigned long)n1;
	*best_denominator=(unsigned long)d1;
}
#define rational_best_approximation rk_hdptx_rational_best_approximation
#define div_u64(_n,_d) ((uint64_t)(_n)/(uint64_t)(_d))
#define DIV_ROUND_UP(_n,_d) DIV_ROUND_UP_ULL((_n),(_d))

static void rk_hdptx_pre_power_up(rk_hdptx_phy *hdptx)
{
	uint32_t val;

	reset_control_assert(hdptx->resets[RST_APB]);
	usleep(20);
	reset_control_deassert(hdptx->resets[RST_APB]);

	reset_control_assert(hdptx->resets[RST_LANE]);
	reset_control_assert(hdptx->resets[RST_CMN]);
	reset_control_assert(hdptx->resets[RST_INIT]);

	val = (HDPTX_I_PLL_EN | HDPTX_I_BIAS_EN | HDPTX_I_BGR_EN) << 16;
	regmap_write(hdptx->grf, GRF_HDPTX_CON0, val);
}

static int rk_hdptx_post_enable_lane(rk_hdptx_phy *hdptx)
{
	uint32_t val;
	int ret;

	reset_control_deassert(hdptx->resets[RST_LANE]);

	val = (HDPTX_I_BIAS_EN | HDPTX_I_BGR_EN) << 16 |
	HDPTX_I_BIAS_EN | HDPTX_I_BGR_EN;
	regmap_write(hdptx->grf, GRF_HDPTX_CON0, val);

	/* 3 lanes FRL mode */
	if (hdptx->hdmi_cfg.rate == FRL_6G3L_RATE ||
	hdptx->hdmi_cfg.rate == FRL_3G3L_RATE)
		regmap_write(hdptx->regmap, LNTOP_REG(0207), 0x07);
	else
		regmap_write(hdptx->regmap, LNTOP_REG(0207), 0x0f);

	ret=rk_hdptx_poll(hdptx,GRF_HDPTX_STATUS,HDPTX_O_PHY_RDY|HDPTX_O_PLL_LOCK_DONE,HDPTX_O_PHY_RDY|HDPTX_O_PLL_LOCK_DONE,100,5000,&val);
	if (ret) {
		dev_err(hdptx->dev, "Failed to get PHY lane lock: %d\n", ret);
		return ret;
	}

	dev_dbg(hdptx->dev, "PHY lane locked\n");

	return 0;
}

static int rk_hdptx_post_enable_pll(rk_hdptx_phy *hdptx)
{
	uint32_t val;
	int ret;

	val = (HDPTX_I_BIAS_EN | HDPTX_I_BGR_EN) << 16 |
	HDPTX_I_BIAS_EN | HDPTX_I_BGR_EN;
	regmap_write(hdptx->grf, GRF_HDPTX_CON0, val);

	usleep(10);
	reset_control_deassert(hdptx->resets[RST_INIT]);

	usleep(10);
	val = HDPTX_I_PLL_EN << 16 | HDPTX_I_PLL_EN;
	regmap_write(hdptx->grf, GRF_HDPTX_CON0, val);

	usleep(10);
	reset_control_deassert(hdptx->resets[RST_CMN]);

	ret=rk_hdptx_poll(hdptx,GRF_HDPTX_STATUS,HDPTX_O_PHY_CLK_RDY,HDPTX_O_PHY_CLK_RDY,20,400,&val);
	if (ret) {
		dev_err(hdptx->dev, "Failed to get PHY clk ready: %d\n", ret);
		return ret;
	}

	dev_dbg(hdptx->dev, "PHY clk ready\n");

	return 0;
}

void rk_hdptx_phy_disable(rk_hdptx_phy *hdptx)
{
	uint32_t val;

	reset_control_assert(hdptx->resets[RST_APB]);
	usleep(20);
	reset_control_deassert(hdptx->resets[RST_APB]);

	regmap_write(hdptx->regmap, LNTOP_REG(0207), 0x0);
	regmap_write(hdptx->regmap, LANE_REG(0300), 0x82);
	regmap_write(hdptx->regmap, SB_REG(010f), 0xc1);
	regmap_write(hdptx->regmap, SB_REG(0110), 0x1);
	regmap_write(hdptx->regmap, LANE_REG(0301), 0x80);
	regmap_write(hdptx->regmap, LANE_REG(0401), 0x80);
	regmap_write(hdptx->regmap, LANE_REG(0501), 0x80);
	regmap_write(hdptx->regmap, LANE_REG(0601), 0x80);

	reset_control_assert(hdptx->resets[RST_LANE]);
	reset_control_assert(hdptx->resets[RST_CMN]);
	reset_control_assert(hdptx->resets[RST_INIT]);

	val = (HDPTX_I_PLL_EN | HDPTX_I_BIAS_EN | HDPTX_I_BGR_EN) << 16;
	regmap_write(hdptx->grf, GRF_HDPTX_CON0, val);
}

bool rk_hdptx_phy_clk_pll_calc(unsigned long long rate,struct ropll_config *cfg){
	const unsigned int fout = div_u64(rate, 200), fref = 24000;
	unsigned long k = 0, lc, k_sub, lc_sub;
	unsigned int fvco, sdc;
	uint32_t mdiv, sdiv, n = 8;

	if (fout > 0xfffffff)
		return false;

	for (sdiv = 16; sdiv >= 1; sdiv--) {
		if (sdiv % 2 && sdiv != 1)
			continue;

		fvco = fout * sdiv;

		if (fvco < 2000000 || fvco > 4000000)
			continue;

		mdiv = DIV_ROUND_UP(fvco, fref);
		if (mdiv < 20 || mdiv > 255)
			continue;

		if (fref * mdiv - fvco) {
			for (sdc = 264000; sdc <= 750000; sdc += fref)
				if (sdc * n > fref * mdiv)
					break;

			if (sdc > 750000)
				continue;

			rational_best_approximation(fref*mdiv-fvco,sdc/16,GENMASK(6,0),GENMASK(7,0),&k,&lc);

			rational_best_approximation(sdc*n-fref*mdiv,sdc,GENMASK(6,0),GENMASK(7,0),&k_sub,&lc_sub);
		}

		break;
	}

	if (sdiv < 1)
		return false;

	if (cfg) {
		cfg->pms_mdiv = mdiv;
		cfg->pms_mdiv_afc = mdiv;
		cfg->pms_pdiv = 1;
		cfg->pms_refdiv = 1;
		cfg->pms_sdiv = sdiv - 1;

		cfg->sdm_en = k > 0 ? 1 : 0;
		if (cfg->sdm_en) {
			cfg->sdm_deno = lc;
			cfg->sdm_num_sign = 1;
			cfg->sdm_num = k;
			cfg->sdc_n = n - 3;
			cfg->sdc_num = k_sub;
			cfg->sdc_deno = lc_sub;
		}
	}

	return true;
}

static int rk_hdptx_frl_lcpll_cmn_config(rk_hdptx_phy *hdptx)
{
	const struct lcpll_config *cfg = NULL;
	uint32_t mask,value;
	int i;

	dev_dbg(hdptx->dev, "%s rate=%llu\n", __func__, hdptx->hdmi_cfg.rate);

	for (i = 0; i < ARRAY_SIZE(rk_hdptx_frl_lcpll_cfg); i++) {
		if (hdptx->hdmi_cfg.rate == rk_hdptx_frl_lcpll_cfg[i].rate) {
			cfg = &rk_hdptx_frl_lcpll_cfg[i];
			break;
		}
	}

	if (!cfg) {
		dev_err(hdptx->dev,"%s cannot find pll cfg for rate=%llu\n",__func__,hdptx->hdmi_cfg.rate);
		return EINVAL;
	}

	rk_hdptx_pre_power_up(hdptx);

	regmap_write(hdptx->grf, GRF_HDPTX_CON0, LC_REF_CLK_SEL << 16);

	rk_hdptx_multi_reg_write(hdptx, rk_hdptx_common_cmn_init_seq);
	rk_hdptx_multi_reg_write(hdptx, rk_hdptx_frl_lcpll_cmn_init_seq);

	mask=LCPLL_EN_MASK|LCPLL_LCVCO_MODE_EN_MASK;
	value=FIELD_PREP(LCPLL_EN_MASK,1)|FIELD_PREP(LCPLL_LCVCO_MODE_EN_MASK,cfg->lcvco_mode_en);
	regmap_update_bits(hdptx->regmap,CMN_REG(0008),mask,value);

	mask=LCPLL_PI_EN_MASK|LCPLL_100M_CLK_EN_MASK;
	value=FIELD_PREP(LCPLL_PI_EN_MASK,cfg->pi_en)|FIELD_PREP(LCPLL_100M_CLK_EN_MASK,cfg->clk_en_100m);
	regmap_update_bits(hdptx->regmap,CMN_REG(001e),mask,value);

	regmap_write(hdptx->regmap, CMN_REG(0020), cfg->pms_mdiv);
	regmap_write(hdptx->regmap, CMN_REG(0021), cfg->pms_mdiv_afc);
	regmap_write(hdptx->regmap,CMN_REG(0022),(cfg->pms_pdiv<<4)|cfg->pms_refdiv);
	regmap_write(hdptx->regmap,CMN_REG(0023),(cfg->pms_sdiv<<4)|cfg->pms_sdiv);
	regmap_write(hdptx->regmap, CMN_REG(002a), cfg->sdm_deno);
	regmap_write(hdptx->regmap, CMN_REG(002b), cfg->sdm_num_sign);
	regmap_write(hdptx->regmap, CMN_REG(002c), cfg->sdm_num);

	regmap_update_bits(hdptx->regmap,CMN_REG(002d),LCPLL_SDC_N_MASK,FIELD_PREP(LCPLL_SDC_N_MASK,cfg->sdc_n));

	regmap_update_bits(hdptx->regmap,CMN_REG(0086),PLL_PCG_POSTDIV_SEL_MASK,FIELD_PREP(PLL_PCG_POSTDIV_SEL_MASK,cfg->pms_sdiv));
	value=FIELD_PREP(PLL_PCG_CLK_SEL_MASK,(hdptx->hdmi_cfg.bpc-8)>>1);
	regmap_update_bits(hdptx->regmap,CMN_REG(0086),PLL_PCG_CLK_SEL_MASK,value);

	return rk_hdptx_post_enable_pll(hdptx);
}

static int rk_hdptx_frl_lcpll_ropll_cmn_config(rk_hdptx_phy *hdptx)
{
	dev_dbg(hdptx->dev, "%s rate=%llu\n", __func__, hdptx->hdmi_cfg.rate);

	rk_hdptx_pre_power_up(hdptx);

	/* ROPLL input reference clock from LCPLL (cascade mode) */
	regmap_write(hdptx->grf,GRF_HDPTX_CON0,(LC_REF_CLK_SEL<<16)|LC_REF_CLK_SEL);

	rk_hdptx_multi_reg_write(hdptx, rk_hdptx_common_cmn_init_seq);
	rk_hdptx_multi_reg_write(hdptx, rk_hdptx_frl_lcpll_ropll_cmn_init_seq);

	return rk_hdptx_post_enable_pll(hdptx);
}

static int rk_hdptx_tmds_ropll_cmn_config(rk_hdptx_phy *hdptx)
{
	const struct ropll_config *cfg = NULL;
	struct ropll_config rc = {0};
	int i;

	if (!hdptx->hdmi_cfg.rate)
		return 0;

	for (i = 0; i < ARRAY_SIZE(rk_hdptx_tmds_ropll_cfg); i++)
		if (hdptx->hdmi_cfg.rate == rk_hdptx_tmds_ropll_cfg[i].rate) {
			cfg = &rk_hdptx_tmds_ropll_cfg[i];
			break;
		}

	if (!cfg) {
		if (!rk_hdptx_phy_clk_pll_calc(hdptx->hdmi_cfg.rate, &rc)) {
				dev_err(hdptx->dev,"%s cannot find pll cfg for rate=%llu\n",__func__,hdptx->hdmi_cfg.rate);
			return EINVAL;
		}

		cfg = &rc;
	}

	dev_dbg(
		hdptx->dev,
		"%s rate=%llu mdiv=%u sdiv=%u sdm_en=%u k_sign=%u k=%u lc=%u\n",
		__func__,
		hdptx->hdmi_cfg.rate,
		cfg->pms_mdiv,
		cfg->pms_sdiv+1,
		cfg->sdm_en,
		cfg->sdm_num_sign,
		cfg->sdm_num,
		cfg->sdm_deno
	);

	rk_hdptx_pre_power_up(hdptx);

	regmap_write(hdptx->grf, GRF_HDPTX_CON0, LC_REF_CLK_SEL << 16);

	rk_hdptx_multi_reg_write(hdptx, rk_hdptx_common_cmn_init_seq);
	rk_hdptx_multi_reg_write(hdptx, rk_hdptx_tmds_cmn_init_seq);

	regmap_write(hdptx->regmap, CMN_REG(0051), cfg->pms_mdiv);
	regmap_write(hdptx->regmap, CMN_REG(0055), cfg->pms_mdiv_afc);
	regmap_write(hdptx->regmap,CMN_REG(0059),(cfg->pms_pdiv<<4)|cfg->pms_refdiv);
	regmap_write(hdptx->regmap, CMN_REG(005a), cfg->pms_sdiv << 4);

	regmap_update_bits(hdptx->regmap,CMN_REG(005e),ROPLL_SDM_EN_MASK,FIELD_PREP(ROPLL_SDM_EN_MASK,cfg->sdm_en));
	if (!cfg->sdm_en)
		regmap_update_bits(hdptx->regmap, CMN_REG(005e), 0xf, 0);

	regmap_update_bits(hdptx->regmap,CMN_REG(0064),ROPLL_SDM_NUM_SIGN_RBR_MASK,FIELD_PREP(ROPLL_SDM_NUM_SIGN_RBR_MASK,cfg->sdm_num_sign));

	regmap_write(hdptx->regmap, CMN_REG(0060), cfg->sdm_deno);
	regmap_write(hdptx->regmap, CMN_REG(0065), cfg->sdm_num);

	regmap_update_bits(hdptx->regmap,CMN_REG(0069),ROPLL_SDC_N_RBR_MASK,FIELD_PREP(ROPLL_SDC_N_RBR_MASK,cfg->sdc_n));

	regmap_write(hdptx->regmap, CMN_REG(006c), cfg->sdc_num);
	regmap_write(hdptx->regmap, CMN_REG(0070), cfg->sdc_deno);

	regmap_update_bits(hdptx->regmap,CMN_REG(0086),PLL_PCG_POSTDIV_SEL_MASK,FIELD_PREP(PLL_PCG_POSTDIV_SEL_MASK,cfg->pms_sdiv));

	regmap_update_bits(hdptx->regmap,CMN_REG(0086),PLL_PCG_CLK_SEL_MASK,FIELD_PREP(PLL_PCG_CLK_SEL_MASK,(hdptx->hdmi_cfg.bpc-8)>>1));

	regmap_update_bits(hdptx->regmap,CMN_REG(0086),PLL_PCG_CLK_EN_MASK,FIELD_PREP(PLL_PCG_CLK_EN_MASK,0x1));

	return rk_hdptx_post_enable_pll(hdptx);
}

int rk_hdptx_pll_cmn_config(rk_hdptx_phy *hdptx)
{
	if (hdptx->hdmi_cfg.rate <= HDMI20_MAX_RATE)
		return rk_hdptx_tmds_ropll_cmn_config(hdptx);

	if (hdptx->hdmi_cfg.rate == FRL_8G4L_RATE)
		return rk_hdptx_frl_lcpll_ropll_cmn_config(hdptx);

	return rk_hdptx_frl_lcpll_cmn_config(hdptx);
}

int rk_hdptx_frl_lcpll_mode_config(rk_hdptx_phy *hdptx)
{
	rk_hdptx_multi_reg_write(hdptx, rk_hdptx_common_sb_init_seq);
	rk_hdptx_multi_reg_write(hdptx, rk_hdptx_frl_lntop_init_seq);

	rk_hdptx_multi_reg_write(hdptx, rk_hdptx_common_lane_init_seq);
	rk_hdptx_multi_reg_write(hdptx, rk_hdptx_frl_lane_init_seq);

	return rk_hdptx_post_enable_lane(hdptx);
}

int rk_hdptx_tmds_ropll_mode_config(rk_hdptx_phy *hdptx)
{
	rk_hdptx_multi_reg_write(hdptx, rk_hdptx_common_sb_init_seq);

	regmap_write(hdptx->regmap, LNTOP_REG(0200), 0x06);

	if (hdptx->hdmi_cfg.rate > HDMI14_MAX_RATE) {
		/* For 1/40 bitrate clk */
		rk_hdptx_multi_reg_write(hdptx, rk_hdptx_tmds_lntop_highbr_seq);
	} else {
		/* For 1/10 bitrate clk */
		rk_hdptx_multi_reg_write(hdptx, rk_hdptx_tmds_lntop_lowbr_seq);
	}

	regmap_write(hdptx->regmap, LNTOP_REG(0206), 0x07);

	rk_hdptx_multi_reg_write(hdptx, rk_hdptx_common_lane_init_seq);
	rk_hdptx_multi_reg_write(hdptx, rk_hdptx_tmds_lane_init_seq);

	return rk_hdptx_post_enable_lane(hdptx);
}
