/* SPDX-License-Identifier: GPL-2.0-or-later */
#define TAG "rockchip-hdptx-phy"
#include"rockchip-hdptx.h"
#include"hardware-data.h"

static rk_hdptx_phy*to_rk_hdptx_phy(clk_hw*hw){
	return hw?hw->private:NULL;
}

static int rk_hdptx_phy_clk_prepare(clk_hw*hw){
	rk_hdptx_phy*hdptx=to_rk_hdptx_phy(hw);
	return rk_hdptx_phy_consumer_get(hdptx);
}

static void rk_hdptx_phy_clk_unprepare(clk_hw*hw){
	rk_hdptx_phy*hdptx=to_rk_hdptx_phy(hw);
	(void)rk_hdptx_phy_consumer_put(hdptx,true);
}

#define PLL_REF_CLK 24000000ULL

static uint64_t rk_hdptx_div_u64(uint64_t numerator,uint64_t denominator){
	return numerator/denominator;
}

static uint64_t rk_hdptx_phy_clk_calc_rate_from_pll_cfg(rk_hdptx_phy*hdptx){
	struct lcpll_config lcpll_hw;
	struct ropll_config ropll_hw;
	uint64_t fout,sdm;
	uint32_t mode,val;
	int ret,i;
	ret=regmap_read(hdptx->regmap,CMN_REG(0008),&mode);
	if(ret)return 0;
	if(mode&LCPLL_LCVCO_MODE_EN_MASK){
		ret=regmap_read(hdptx->regmap,CMN_REG(0020),&val);
		if(ret)return 0;
		lcpll_hw.pms_mdiv=val;
		ret=regmap_read(hdptx->regmap,CMN_REG(0023),&val);
		if(ret)return 0;
		lcpll_hw.pms_sdiv=val&0xf;
		ret=regmap_read(hdptx->regmap,CMN_REG(002B),&val);
		if(ret)return 0;
		lcpll_hw.sdm_num_sign=val;
		ret=regmap_read(hdptx->regmap,CMN_REG(002C),&val);
		if(ret)return 0;
		lcpll_hw.sdm_num = val;

		ret = regmap_read(hdptx->regmap, CMN_REG(002A), &val);
		if (ret)
			return 0;
		lcpll_hw.sdm_deno = val;

		ret = regmap_read(hdptx->regmap, CMN_REG(002D), &val);
		if (ret)
			return 0;
		lcpll_hw.sdc_n = (val & LCPLL_SDC_N_MASK) >> 1;

		for (i = 0; i < ARRAY_SIZE(rk_hdptx_frl_lcpll_cfg); i++) {
			const struct lcpll_config *cfg = &rk_hdptx_frl_lcpll_cfg[i];

			if (cfg->pms_mdiv == lcpll_hw.pms_mdiv &&
			cfg->pms_sdiv == lcpll_hw.pms_sdiv &&
			cfg->sdm_num_sign == lcpll_hw.sdm_num_sign &&
			cfg->sdm_num == lcpll_hw.sdm_num &&
			cfg->sdm_deno == lcpll_hw.sdm_deno &&
			cfg->sdc_n == lcpll_hw.sdc_n)
				return cfg->rate;
		}

		dev_dbg(hdptx->dev, "%s no FRL match found\n", __func__);
		return 0;
	}

	ret = regmap_read(hdptx->regmap, CMN_REG(0051), &val);
	if (ret)
		return 0;
	ropll_hw.pms_mdiv = val;

	ret = regmap_read(hdptx->regmap, CMN_REG(005E), &val);
	if (ret)
		return 0;
	ropll_hw.sdm_en = val & ROPLL_SDM_EN_MASK;

	ret = regmap_read(hdptx->regmap, CMN_REG(0064), &val);
	if (ret)
		return 0;
	ropll_hw.sdm_num_sign = val & ROPLL_SDM_NUM_SIGN_RBR_MASK;

	ret = regmap_read(hdptx->regmap, CMN_REG(0065), &val);
	if (ret)
		return 0;
	ropll_hw.sdm_num = val;

	ret = regmap_read(hdptx->regmap, CMN_REG(0060), &val);
	if (ret)
		return 0;
	ropll_hw.sdm_deno = val;

	ret = regmap_read(hdptx->regmap, CMN_REG(0069), &val);
	if (ret)
		return 0;
	ropll_hw.sdc_n = (val & ROPLL_SDC_N_RBR_MASK) + 3;

	ret = regmap_read(hdptx->regmap, CMN_REG(006c), &val);
	if (ret)
		return 0;
	ropll_hw.sdc_num = val;

	ret = regmap_read(hdptx->regmap, CMN_REG(0070), &val);
	if (ret)
		return 0;
	ropll_hw.sdc_deno = val;

	ret = regmap_read(hdptx->regmap, CMN_REG(0086), &val);
	if (ret)
		return 0;
	ropll_hw.pms_sdiv = ((val & PLL_PCG_POSTDIV_SEL_MASK) >> 4) + 1;

	fout = PLL_REF_CLK * ropll_hw.pms_mdiv;
	if (ropll_hw.sdm_en) {
		sdm = rk_hdptx_div_u64(PLL_REF_CLK * ropll_hw.sdc_deno *
			ropll_hw.pms_mdiv * ropll_hw.sdm_num,
			16 * ropll_hw.sdm_deno *
			(ropll_hw.sdc_deno * ropll_hw.sdc_n - ropll_hw.sdc_num));

		if (ropll_hw.sdm_num_sign)
			fout = fout - sdm;
		else
			fout = fout + sdm;
	}

	return rk_hdptx_div_u64(fout * 2,ropll_hw.pms_sdiv * 10);
}

static uint64_t rk_hdptx_phy_clk_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	rk_hdptx_phy*hdptx=to_rk_hdptx_phy(hw);
	uint32_t status;
	uint64_t rate;
	int ret;
	(void)parent_rate;
	if(unlikely(!hdptx))return 0;
	if(!hdptx->clocks_on){
		rate=hdptx->hdmi_cfg.rate;
		return hdptx->hdmi_cfg.mode==PHY_HDMI_MODE_FRL?rate:
			DIV_ROUND_CLOSEST_ULL(rate*8U,hdptx->hdmi_cfg.bpc?:8U);
	}
	ret=regmap_read(hdptx->grf,GRF_HDPTX_CON0,&status);
	if(ret||!(status&HDPTX_I_PLL_EN))return 0;
	rate=rk_hdptx_phy_clk_calc_rate_from_pll_cfg(hdptx);
	if(hdptx->hdmi_cfg.mode==PHY_HDMI_MODE_FRL)return rate;
	return DIV_ROUND_CLOSEST_ULL(rate*8U,hdptx->hdmi_cfg.bpc?:8U);
}

static int64_t rk_hdptx_phy_clk_round_rate(clk_hw*hw,uint64_t rate,uint64_t*parent_rate){
	rk_hdptx_phy*hdptx=to_rk_hdptx_phy(hw);
	phy_configure_opts_hdmi hdmi={0};
	uint64_t link_rate;
	unsigned bpc;
	int r;
	(void)parent_rate;
	if(unlikely(!hdptx||rate>INT64_MAX))return -(int64_t)EINVAL;
	if(hdptx->hdmi_cfg.mode==PHY_HDMI_MODE_FRL)
		return hdptx->hdmi_cfg.rate?(int64_t)hdptx->hdmi_cfg.rate:
			-(int64_t)EINVAL;
	bpc=hdptx->hdmi_cfg.bpc?:8U;
	if(hdptx->restrict_rate_change)
		return (int64_t)DIV_ROUND_CLOSEST_ULL(
			hdptx->hdmi_cfg.rate*8U,bpc);
	link_rate=DIV_ROUND_CLOSEST_ULL(rate*bpc,8U);
	hdmi.tmds_char_rate=link_rate;
	hdmi.bpc=bpc;
	r=rk_hdptx_phy_verify_hdmi_config(hdptx,&hdmi,&hdptx->hdmi_cfg);
	return r?-(int64_t)r:(int64_t)rate;
}

static int rk_hdptx_phy_clk_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	rk_hdptx_phy*hdptx=to_rk_hdptx_phy(hw);
	phy_configure_opts_hdmi hdmi={0};
	uint64_t link_rate=rate;
	int r;
	(void)parent_rate;
	if(unlikely(!hdptx))return EINVAL;
	if(hdptx->hdmi_cfg.mode!=PHY_HDMI_MODE_FRL){
		link_rate=DIV_ROUND_CLOSEST_ULL(rate*
			(hdptx->hdmi_cfg.bpc?:8U),8U);
		hdmi.tmds_char_rate=link_rate;
		hdmi.bpc=hdptx->hdmi_cfg.bpc?:8U;
		if((r=rk_hdptx_phy_verify_hdmi_config(hdptx,&hdmi,&hdptx->hdmi_cfg))!=0)return r;
	}else if(link_rate!=hdptx->hdmi_cfg.rate)return EINVAL;
	if((r=mutex_lock(&hdptx->lock))!=0)return r;
	r=hdptx->usage_count?rk_hdptx_pll_cmn_config(hdptx):0;
	mutex_unlock(&hdptx->lock);
	return r;
}

static const clk_ops hdptx_phy_clk_ops = {
	.prepare = rk_hdptx_phy_clk_prepare,
	.unprepare = rk_hdptx_phy_clk_unprepare,
	.recalc_rate = rk_hdptx_phy_clk_recalc_rate,
	.round_rate = rk_hdptx_phy_clk_round_rate,
	.set_rate = rk_hdptx_phy_clk_set_rate,
};

static const char*const rk_hdptx_clock_names[]={"ref","apb"};
static const char*const rk_hdptx_reset_names[]={
	"apb","init","cmn","lane",
};

static void rk_hdptx_unregister_clock(rk_hdptx_phy*hdptx){
	if(hdptx->clock_provider_registered){
		(void)clk_provider_unregister(&hdptx->clock_provider);
		hdptx->clock_provider_registered=false;
	}
	if(hdptx->clock_hw_registered){
		(void)clk_hw_unregister(&hdptx->clock_hw);
		hdptx->clock_hw_registered=false;
	}
}

static int rk_hdptx_register_clock(rk_hdptx_phy*hdptx){
	uint32_t cells;
	int r;
	if(of_read_u32(&hdptx->dev->of,"#clock-cells",&cells)<0||cells!=0)
		return EINVAL;
	snprintf(hdptx->clock_name,sizeof(hdptx->clock_name),"clk_hdmiphy_pixel%d",hdptx->phy_id);
	hdptx->clock_parent[0]=hdptx->clks[0]->hw;
	hdptx->clock_hw=(clk_hw){
		.name=hdptx->clock_name,
		.ops=&hdptx_phy_clk_ops,
		.parents=hdptx->clock_parent,
		.num_parents=1,
		.private=hdptx,
	};
	if((r=clk_hw_register(&hdptx->clock_hw))!=0)return r;
	hdptx->clock_hw_registered=true;
	hdptx->clock_hws[0]=&hdptx->clock_hw;
	hdptx->clock_provider=(clk_provider){
		.dev=hdptx->dev,
		.clocks=hdptx->clock_hws,
		.num_clocks=1,
		.clock_cells=0,
	};
	if((r=clk_provider_register(&hdptx->clock_provider))!=0){
		rk_hdptx_unregister_clock(hdptx);
		return r;
	}
	hdptx->clock_provider_registered=true;
	return 0;
}

static void rk_hdptx_put_resources(rk_hdptx_phy*hdptx){
	if(!hdptx)return;
	rk_hdptx_disable_clocks(hdptx);
	for(unsigned i=0;i<RST_MAX;i++){
		reset_control_put(hdptx->resets[i]);
		hdptx->resets[i]=NULL;
	}
	for(unsigned i=0;i<ARRAY_SIZE(hdptx->clks);i++){
		clk_put(hdptx->clks[i]);
		hdptx->clks[i]=NULL;
	}
	if(hdptx->regmap){
		(void)regmap_exit(hdptx->regmap);
		hdptx->regmap=NULL;
	}
}

static int rk_hdptx_unregister_interfaces(rk_hdptx_phy*hdptx){
	int r;
	if(hdptx->phy_provider_registered){
		if((r=phy_provider_unregister(&hdptx->phy_provider))!=0)return r;
		hdptx->phy_provider_registered=false;
	}
	if(hdptx->clock_provider_registered){
		if((r=clk_provider_unregister(&hdptx->clock_provider))!=0){
			if(phy_provider_register(&hdptx->phy_provider)==0)
				hdptx->phy_provider_registered=true;
			return r;
		}
		hdptx->clock_provider_registered=false;
	}
	if(hdptx->clock_hw_registered){
		if((r=clk_hw_unregister(&hdptx->clock_hw))!=0){
			if(clk_provider_register(&hdptx->clock_provider)==0)
				hdptx->clock_provider_registered=true;
			if(phy_provider_register(&hdptx->phy_provider)==0)
				hdptx->phy_provider_registered=true;
			return r;
		}
		hdptx->clock_hw_registered=false;
	}
	return 0;
}

static int rk_hdptx_probe(device*dev){
	static const regmap_config config={
		.reg_bits=32,
		.val_bits=32,
		.reg_stride=4,
		.max_register=0x18b4,
	};
	rk_hdptx_phy*hdptx;
	device_mem*mem;
	uint32_t cells;
	uint64_t physical;
	int r;
	if(unlikely(!dev||!(hdptx=dev->data)||!dev->of.match||!(hdptx->cfg=dev->of.match->data)))return EINVAL;
	mem=dev->res;
	if(unlikely(!mem||mem->length>SIZE_MAX||mem->length<0x18b8U))return EINVAL;
	if(of_read_u32(&dev->of,"#phy-cells",&cells)<0||cells!=0)return EINVAL;
	hdptx->dev=dev;
	physical=mem->real?:mem->base;
	for(hdptx->phy_id=0;hdptx->phy_id<(int)hdptx->cfg->num_phys;
	hdptx->phy_id++)
		if(physical==hdptx->cfg->phy_ids[hdptx->phy_id])break;
	if(hdptx->phy_id>=(int)hdptx->cfg->num_phys)
		r_dev_printf(ENODEV,dev,LOG_ERROR,"no configuration for PHY address 0x%llx",(unsigned long long)physical);
	mutex_init(&hdptx->lock,"rockchip-hdptx");
	hdptx->hdmi_cfg=(rk_hdptx_hdmi_cfg){
		.mode=PHY_HDMI_MODE_TMDS,
		.bpc=8,
	};
	hdptx->link_rate=1620,hdptx->lanes=4;
	hdptx->dp_cfg=(phy_configure_opts_dp){
		.link_rate=1620,
		.lanes=4,
		.set_rate=true,
		.set_lanes=true,
		.set_voltages=true,
	};
	hdptx->regmap=regmap_init_mmio(dev,(void*)(uintptr_t)mem->base,
		(size_t)mem->length,&config);
	if(!hdptx->regmap)return errno?:ENOMEM;
	hdptx->grf=syscon_regmap_lookup_by_phandle(dev,"rockchip,grf");
	if(!hdptx->grf){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	for(unsigned i=0;i<ARRAY_SIZE(hdptx->clks);i++){
		hdptx->clks[i]=clk_get(dev,rk_hdptx_clock_names[i]);
		if(!hdptx->clks[i]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
	}
	for(unsigned i=0;i<RST_MAX;i++){
		hdptx->resets[i]=reset_control_get(dev,rk_hdptx_reset_names[i]);
		if(!hdptx->resets[i]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
	}
	if((r=rk_hdptx_enable_clocks(hdptx))!=0)goto fail;
	if((r=reset_control_deassert(hdptx->resets[RST_APB]))!=0)goto fail;
	if((r=reset_control_deassert(hdptx->resets[RST_CMN]))!=0)goto fail;
	if((r=reset_control_deassert(hdptx->resets[RST_INIT]))!=0)goto fail;
	rk_hdptx_disable_clocks(hdptx);
	hdptx->lane=(phy){
		.dev=dev,
		.ops=&rk_hdptx_phy_ops,
		.private=hdptx,
		.mode=PHY_MODE_HDMI,
	};
	hdptx->phys[0]=&hdptx->lane;
	hdptx->phy_provider=(phy_provider){
		.dev=dev,
		.phys=hdptx->phys,
		.count=1,
		.cells=0,
	};
	if((r=phy_provider_register(&hdptx->phy_provider))!=0)goto fail;
	hdptx->phy_provider_registered=true;
	if((r=rk_hdptx_register_clock(hdptx))!=0)goto fail_interfaces;
	dev_info(dev,"Samsung HDPTX%d PHY provider",hdptx->phy_id);
	return 0;
fail_interfaces:
	(void)rk_hdptx_unregister_interfaces(hdptx);
fail:
	for(unsigned i=0;i<RST_MAX;i++)if(hdptx->resets[i])
		(void)reset_control_assert(hdptx->resets[i]);
	rk_hdptx_put_resources(hdptx);
	return r;
}

static int rk_hdptx_remove(device*dev){
	rk_hdptx_phy*hdptx=dev?dev->data:NULL;
	int r;
	if(unlikely(!hdptx))return EINVAL;
	if(hdptx->usage_count)return EBUSY;
	if((r=rk_hdptx_enable_clocks(hdptx))!=0)return r;
	if((r=rk_hdptx_unregister_interfaces(hdptx))!=0){
		rk_hdptx_disable_clocks(hdptx);
		return r;
	}
	rk_hdptx_phy_disable(hdptx);
	for(unsigned i=0;i<RST_MAX;i++)
		(void)reset_control_assert(hdptx->resets[i]);
	rk_hdptx_put_resources(hdptx);
	return 0;
}

static const rk_hdptx_phy_cfg rk3576_hdptx_cfg={.num_phys=1,.phy_ids={0x2b000000ULL}};
static const rk_hdptx_phy_cfg rk3588_hdptx_cfg={.num_phys=2,.phy_ids={0xfed60000ULL,0xfed70000ULL}};

static const of_match rk_hdptx_matches[]={
	{"rockchip,rk3576-hdptx-phy",&rk3576_hdptx_cfg},
	{"rockchip,rk3588-hdptx-phy",&rk3588_hdptx_cfg},
	{NULL,NULL},
};

static driver rk_hdptx_driver={
	.id="rockchip-hdptx-phy",
	.name="Rockchip Samsung HDPTX PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rk_hdptx_phy),
	.probe=rk_hdptx_probe,
	.remove=rk_hdptx_remove,
	.of=(of_match*)rk_hdptx_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(rk_hdptx_driver);
