/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Rockchip Samsung MIPI DCPHY transmitter, adapted from Linux mainline. */

#include"samsung-dcphy.h"
#include"hardware.h"

#include"hardware-data.h"

static const uint16_t samsung_dcphy_data_bases[]={
	DPHY_DATA0_BASE,DPHY_DATA1_BASE,DPHY_DATA2_BASE,DPHY_DATA3_BASE,
};

static int samsung_dcphy_enable_clocks(samsung_dcphy*d){
	int r;
	if(d->clocks_on)return 0;
	CHKRET(clk_prepare_enable(d->pclk));
	if((r=clk_prepare_enable(d->ref))!=0){
		clk_disable_unprepare(d->pclk);return r;
	}
	d->clocks_on=true;
	return 0;
}

static void samsung_dcphy_disable_clocks(samsung_dcphy*d){
	if(!d||!d->clocks_on)return;
	clk_disable_unprepare(d->ref);
	clk_disable_unprepare(d->pclk);
	d->clocks_on=false;
}

static int64_t samsung_dcphy_div_round_signed(int64_t value,int64_t divisor){
	if(value>=0)return (value+divisor/2)/divisor;
	return -((-value+divisor/2)/divisor);
}

static int samsung_dcphy_pll_find(
	samsung_dcphy*d,uint64_t target,
	samsung_dcphy_pll*pll
){
	uint64_t parent=clk_get_rate(d->ref),best_delta=UINT64_MAX;
	samsung_dcphy_pll best={0};
	unsigned min_prediv,max_prediv;
	if(unlikely(!parent||!target||!pll))RET(EINVAL);
	if(target<DCPHY_MIN_RATE||target>d->variant->max_rate)RET(ERANGE);
	min_prediv=(unsigned)MAX(1ULL,(parent+30000000U-1U)/30000000U);
	max_prediv=(unsigned)MIN(63ULL,(parent+3000000U)/6000000U);
	if(min_prediv>max_prediv)RET(ERANGE);
	for(unsigned scaler=0;scaler<=6U;scaler++){
		uint64_t scale=1ULL<<scaler,fvco;
		if(target>UINT64_MAX/scale)continue;
		fvco=target*scale;
		if(fvco<DCPHY_PLL_MIN_VCO||fvco>DCPHY_PLL_MAX_VCO)continue;
		for(unsigned prediv=min_prediv;prediv<=max_prediv;prediv++){
			uint64_t denominator=2U*parent;
			uint64_t fb64=(fvco*prediv+denominator/2U)/denominator;
			int64_t difference,dsm64,n;
			uint64_t actual_vco,actual,delta,numerator,divider;
			if(fb64<64U||fb64>1023U)continue;
			difference=(int64_t)(fvco*prediv)-
				(int64_t)(2U*fb64*parent);
			if(difference>INT64_MAX/32768LL||difference<INT64_MIN/32768LL)continue;
			dsm64=samsung_dcphy_div_round_signed(difference*32768LL,(int64_t)parent);
			if(dsm64<-32767LL||dsm64>32767LL)continue;
			n=(int64_t)(fb64*65536U)+dsm64;
			if(n<=0||(uint64_t)n>UINT64_MAX/(2U*parent))continue;
			numerator=2U*parent*(uint64_t)n;
			divider=(uint64_t)prediv*65536U;
			actual_vco=(numerator+divider/2U)/divider;
			actual=(actual_vco+scale/2U)/scale;
			delta=actual>target?actual-target:target-actual;
			if(delta<best_delta){
				best=(samsung_dcphy_pll){
					.rate=actual,
					.fbdiv=(uint16_t)fb64,
					.dsm=(int16_t)dsm64,
					.prediv=(uint8_t)prediv,
					.scaler=(uint8_t)scaler,
				};
				best_delta=delta;
				if(!delta)break;
			}
		}
		if(!best_delta)break;
	}
	if(!best.rate)RET(ERANGE);
	*pll=best;
	return 0;
}

static int samsung_dcphy_ssc_calculate(
	samsung_dcphy*d,
	samsung_dcphy_pll*pll
){
	uint64_t parent=clk_get_rate(d->ref);
	uint64_t fin_khz=parent/1000U;
	unsigned minimum,maximum;
	if(unlikely(!fin_khz||!pll->prediv||!pll->fbdiv))RET(EINVAL);
	maximum=(unsigned)((fin_khz+20U*pll->prediv*32U-1U)/
		(20U*pll->prediv*32U));
	minimum=(unsigned)(fin_khz/(150U*pll->prediv*32U));
	maximum=MIN(maximum,256U);
	for(unsigned mfr=minimum;mfr<maximum;mfr++)for(unsigned mrr=1;mrr<32U;
	mrr++){
		unsigned mr=(unsigned)(((uint64_t)mfr*mrr*100U+
			((uint64_t)pll->fbdiv<<6)-1U)/
			((uint64_t)pll->fbdiv<<6));
		if(mr<=5U&&mfr*mrr<513U){
			pll->mfr=(uint8_t)mfr,pll->mrr=(uint8_t)mrr;
			pll->ssc=true;
			break;
		}
	}
	return pll->ssc?0:ERANGE;
}

static const samsung_mipi_dphy_timing*samsung_dcphy_find_timing(
	const samsung_mipi_dphy_timing*timings,size_t count,unsigned lane_mbps
){
	for(size_t i=count;i>1U;i--)
		if(lane_mbps<=timings[i-1U].max_lane_mbps)return &timings[i-1U];
	return &timings[0];
}

static const samsung_mipi_dphy_timing*samsung_dcphy_timing(const samsung_dcphy*d){
	unsigned lane_mbps=(unsigned)((d->pll.rate+999999U)/1000000U);
	if(lane_mbps<=samsung_mipi_dphy_low_timings[0].max_lane_mbps)
		return samsung_dcphy_find_timing(
			samsung_mipi_dphy_low_timings,
			ARRAY_SIZE(samsung_mipi_dphy_low_timings),
			lane_mbps
		);
	return samsung_dcphy_find_timing(
		samsung_mipi_dphy_high_timings,
		ARRAY_SIZE(samsung_mipi_dphy_high_timings),
		lane_mbps
	);
}

static int samsung_dcphy_bias_enable(samsung_dcphy*d){
	CHKRET(regmap_write(d->regs,BIAS_CON0,DCPHY_FIELD(BIAS_I_DEV_MASK,0)|DCPHY_FIELD(BIAS_I_RES_MASK,1)));
	CHKRET(regmap_write(d->regs,BIAS_CON1,DCPHY_FIELD(BIAS_I_VBG_MASK,1)|DCPHY_FIELD(BIAS_I_BGR_MASK,1)|DCPHY_FIELD(BIAS_I_LADDER_MASK,0)));
	CHKRET(regmap_write(
		d->regs,BIAS_CON2,
		DCPHY_FIELD(BIAS_REG_325_MASK,3)|DCPHY_FIELD(BIAS_REG_LP_400_MASK,2)|DCPHY_FIELD(BIAS_REG_400_MASK,2)|DCPHY_FIELD(BIAS_REG_645_MASK,3)
	));
	return regmap_update_bits(d->regs,BIAS_CON4,BIAS_I_MUX_MASK,DCPHY_FIELD(BIAS_I_MUX_MASK,0));
}

static int samsung_dcphy_pll_program(samsung_dcphy*d){
	uint32_t value;
	CHKRET(regmap_update_bits(
		d->regs,PLL_CON0,PLL_SCALER_MASK|PLL_PREDIV_MASK,
		DCPHY_FIELD(PLL_SCALER_MASK,d->pll.scaler)|DCPHY_FIELD(PLL_PREDIV_MASK,d->pll.prediv)
	));
	CHKRET(regmap_write(d->regs,PLL_CON1,(uint16_t)d->pll.dsm));
	CHKRET(regmap_update_bits(d->regs,PLL_CON2,PLL_FBDIV_MASK,DCPHY_FIELD(PLL_FBDIV_MASK,d->pll.fbdiv)));
	value=DCPHY_FIELD(PLL_MRR_MASK,d->pll.mrr)|
		DCPHY_FIELD(PLL_MFR_MASK,d->pll.mfr);
	CHKRET(regmap_write(d->regs,PLL_CON3,d->pll.ssc?value:0));
	CHKRET(regmap_update_bits(d->regs,PLL_CON4,PLL_SSC_ENABLE,d->pll.ssc?PLL_SSC_ENABLE:0));
	CHKRET(regmap_write(d->regs,PLL_CON5,PLL_RESET_N_SELECT|PLL_ENABLE_SELECT));
	CHKRET(regmap_write(d->regs,PLL_CON7,0xf000U));
	return regmap_write(d->regs,PLL_CON8,0xf000U);
}

static int samsung_dcphy_clock_lane_program(samsung_dcphy*d){
	const samsung_mipi_dphy_timing*t=samsung_dcphy_timing(d);
	unsigned rate=(unsigned)((d->pll.rate+999999U)/1000000U);
	uint32_t value=DPHY_EDGE(7)|DPHY_EDGE_DIR(0)|DPHY_EDGE_ENABLE|
		DPHY_RES_UP(d->variant->drive->clk_up)|
		DPHY_RES_DOWN(d->variant->drive->clk_down);
	CHKRET(regmap_write(d->regs,DPHY_CLOCK_BASE+DPHY_GNR_CON0,0xf000U));
	CHKRET(regmap_write(d->regs,DPHY_CLOCK_BASE+DPHY_ANA_CON0,value));
	CHKRET(regmap_write(d->regs,DPHY_CLOCK_BASE+DPHY_ANA_CON1,rate>=4500U?1U:0U));
	value=(rate<1500U?DPHY_HSTX_CLK_DIV2:0)|DPHY_T_LPX(t->lpx);
	CHKRET(regmap_write(d->regs,DPHY_CLOCK_BASE+DPHY_TIME_CON0,value));
	CHKRET(regmap_write(d->regs,DPHY_CLOCK_BASE+DPHY_TIME_CON1,DPHY_T_ZERO(t->clk_zero)|DPHY_T_PREPARE(t->clk_prepare)));
	CHKRET(regmap_write(d->regs,DPHY_CLOCK_BASE+DPHY_TIME_CON2,DPHY_T_EXIT(t->hs_exit)|DPHY_T_TRAIL(t->clk_trail_eot)));
	CHKRET(regmap_write(d->regs,DPHY_CLOCK_BASE+DPHY_TIME_CON3,DPHY_T_POST(t->clk_post)));
	CHKRET(regmap_write(d->regs,DPHY_CLOCK_BASE+DPHY_TIME_CON4,0x1f4U));
	return regmap_write(d->regs,DPHY_CLOCK_BASE+DPHY_DESKEW_CON0,rate>1500U?0x9cb1U:0U);
}

static int samsung_dcphy_data_lanes_program(samsung_dcphy*d){
	const samsung_mipi_dphy_timing*t=samsung_dcphy_timing(d);
	unsigned rate=(unsigned)((d->pll.rate+999999U)/1000000U);
	uint32_t analog=DPHY_EDGE(7)|DPHY_EDGE_DIR(0)|DPHY_EDGE_ENABLE|
		DPHY_RES_UP(d->variant->drive->data_up)|
		DPHY_RES_DOWN(d->variant->drive->data_down);
	uint32_t lpx=(rate<1500U?DPHY_HSTX_CLK_DIV2:0)|DPHY_T_LPX(t->lpx);
	for(size_t i=0;i<ARRAY_SIZE(samsung_dcphy_data_bases);i++){
		uint32_t base=samsung_dcphy_data_bases[i];
		CHKRET(regmap_write(d->regs,base+DPHY_ANA_CON0,analog));
		CHKRET(regmap_write(d->regs,base+DPHY_ANA_CON1,rate>=4500U?1U:0U));
		CHKRET(regmap_write(d->regs,base+DPHY_TIME_CON0,lpx));
		CHKRET(regmap_write(d->regs,base+DPHY_TIME_CON1,DPHY_T_ZERO(t->hs_zero)|DPHY_T_PREPARE(t->hs_prepare)));
		CHKRET(regmap_write(d->regs,base+DPHY_TIME_CON2,DPHY_T_EXIT(t->hs_exit)|DPHY_T_TRAIL(t->hs_trail_eot)));
		CHKRET(regmap_write(d->regs,base+DPHY_TIME_CON3,DPHY_T_TA_GET(3)|DPHY_T_TA_GO(0)));
		CHKRET(regmap_write(d->regs,base+DPHY_TIME_CON4,0x1f4U));
	}
	return 0;
}

static void samsung_dcphy_lanes_disable(samsung_dcphy*d){
	(void)regmap_clear_bits(d->regs,DPHY_CLOCK_BASE+DPHY_GNR_CON0,DPHY_ENABLE);
	for(size_t i=0;i<ARRAY_SIZE(samsung_dcphy_data_bases);i++)
		(void)regmap_clear_bits(d->regs,samsung_dcphy_data_bases[i]+DPHY_GNR_CON0,DPHY_ENABLE);
}

static int samsung_dcphy_lanes_enable(samsung_dcphy*d){
	CHKRET(regmap_write(d->regs,DPHY_CLOCK_BASE+DPHY_GNR_CON1,DPHY_READY_TIME(0x2000)));
	CHKRET(regmap_set_bits(d->regs,DPHY_CLOCK_BASE+DPHY_GNR_CON0,DPHY_ENABLE));
	for(size_t i=0;i<ARRAY_SIZE(samsung_dcphy_data_bases);i++){
		uint32_t base=samsung_dcphy_data_bases[i];
		if(i>=d->config.lanes){
			CHKRET(regmap_clear_bits(d->regs,base+DPHY_GNR_CON0,DPHY_ENABLE));
			continue;
		}
		CHKRET(regmap_write(d->regs,base+DPHY_GNR_CON1,DPHY_READY_TIME(0x2000)));
		CHKRET(regmap_set_bits(d->regs,base+DPHY_GNR_CON0,DPHY_ENABLE));
	}
	return 0;
}

static int samsung_dcphy_pll_enable(samsung_dcphy*d){
	uint32_t status;
	CHKRET(regmap_set_bits(d->regs,PLL_CON0,PLL_ENABLE));
	for(unsigned elapsed=0;elapsed<20000U;elapsed+=100U){
		CHKRET(regmap_read(d->regs,PLL_STAT0,&status));
		if(status&PLL_LOCK)return 0;
		usleep(100);
	}
	(void)regmap_clear_bits(d->regs,PLL_CON0,PLL_ENABLE);
	RET(ETIMEDOUT);
}

static int samsung_dcphy_set_mode(phy*lane,phy_mode mode,unsigned submode){
	samsung_dcphy*d=lane?lane->private:NULL;
	(void)submode;
	if(unlikely(!d))RET(EINVAL);
	if(d->powered)RET(EBUSY);
	return mode==PHY_MODE_MIPI_DPHY?0:ENOTSUP;
}

static int samsung_dcphy_configure(phy*lane,const void*options){
	samsung_dcphy*d=lane?lane->private:NULL;
	const phy_configure_opts_mipi_dphy*config=options;
	samsung_dcphy_pll pll;
	int r;
	if(unlikely(!d||!config||lane->mode!=PHY_MODE_MIPI_DPHY))RET(EINVAL);
	if(d->powered)RET(EBUSY);
	CHKRET(phy_mipi_dphy_config_validate(config));
	if(config->hs_clk_rate<DCPHY_MIN_RATE||config->hs_clk_rate>d->variant->max_rate)RET(ERANGE);
	if((r=samsung_dcphy_pll_find(d,config->hs_clk_rate,&pll))!=0)return r;
	if(pll.rate>2500000000ULL)(void)samsung_dcphy_ssc_calculate(d,&pll);
	d->config=*config,d->config.hs_clk_rate=pll.rate,d->pll=pll;
	return 0;
}

static int samsung_dcphy_init(phy*lane){
	samsung_dcphy*d=lane?lane->private:NULL;
	int r;
	if(unlikely(!d))RET(EINVAL);
	if(d->initialized)return 0;
	CHKRET(samsung_dcphy_enable_clocks(d));
	if((r=reset_control_assert(d->grf_reset))!=0)goto fail;
	usleep(1);
	if((r=reset_control_deassert(d->grf_reset))!=0)goto fail;
	if((r=regmap_write(d->grf,MIPI_DCPHY_GRF_CON0,MIPI_DCPHY_GRF_MODE_MASK<<16))!=0)goto fail;
	d->initialized=true;
	return 0;
fail:
	(void)reset_control_assert(d->grf_reset);
	samsung_dcphy_disable_clocks(d);
	return r;
}

static int samsung_dcphy_power_on(phy*lane){
	samsung_dcphy*d=lane?lane->private:NULL;
	int r;
	if(unlikely(!d||!d->initialized||lane->mode!=PHY_MODE_MIPI_DPHY||!d->config.hs_clk_rate||!d->config.lanes))RET(EINVAL);
	if(d->powered)return 0;
	if((r=reset_control_assert(d->apb_reset))!=0)return r;
	usleep(1);
	if((r=reset_control_deassert(d->apb_reset))!=0){
		(void)reset_control_assert(d->apb_reset);return r;
	}
	if((r=reset_control_assert(d->m_phy_reset))!=0)goto fail;
	if((r=regmap_write(d->grf,MIPI_DCPHY_GRF_CON0,MIPI_DCPHY_GRF_MODE_MASK<<16))!=0)goto fail;
	if((r=samsung_dcphy_bias_enable(d))!=0)goto fail;
	if((r=samsung_dcphy_pll_program(d))!=0)goto fail;
	if((r=samsung_dcphy_clock_lane_program(d))!=0)goto fail;
	if((r=samsung_dcphy_data_lanes_program(d))!=0)goto fail;
	if((r=samsung_dcphy_pll_enable(d))!=0)goto fail;
	if((r=samsung_dcphy_lanes_enable(d))!=0)goto fail;
	if((r=reset_control_deassert(d->m_phy_reset))!=0)goto fail;
	usleep(100);
	d->powered=true;
	return 0;
fail:
	samsung_dcphy_lanes_disable(d);
	(void)regmap_clear_bits(d->regs,PLL_CON0,PLL_ENABLE);
	(void)reset_control_assert(d->m_phy_reset);
	(void)reset_control_assert(d->apb_reset);
	return r;
}

static void samsung_dcphy_power_off(phy*lane){
	samsung_dcphy*d=lane?lane->private:NULL;
	if(!d||!d->powered)return;
	samsung_dcphy_lanes_disable(d);
	(void)regmap_clear_bits(d->regs,PLL_CON0,PLL_ENABLE);
	d->powered=false;
}

static void samsung_dcphy_exit(phy*lane){
	samsung_dcphy*d=lane?lane->private:NULL;
	if(!d||!d->initialized)return;
	samsung_dcphy_power_off(lane);
	samsung_dcphy_disable_clocks(d);
	d->initialized=false;
}

static const phy_ops samsung_dcphy_ops={
	.init=samsung_dcphy_init,
	.exit=samsung_dcphy_exit,
	.power_on=samsung_dcphy_power_on,
	.power_off=samsung_dcphy_power_off,
	.set_mode=samsung_dcphy_set_mode,
	.configure=samsung_dcphy_configure,
};

static phy*samsung_dcphy_xlate(
	phy_provider*provider,const uint32_t*args,
	unsigned count
){
	samsung_dcphy*d=provider&&provider->dev?provider->dev->data:NULL;
	if(unlikely(!d||!args||count!=1U||args[0]!=PHY_TYPE_DPHY))return NULL;
	d->type=args[0];
	return &d->lane;
}

static void samsung_dcphy_release(samsung_dcphy*d){
	if(!d)return;
	samsung_dcphy_exit(&d->lane);
	if(d->m_phy_reset)(void)reset_control_assert(d->m_phy_reset);
	if(d->s_phy_reset)(void)reset_control_assert(d->s_phy_reset);
	if(d->apb_reset)(void)reset_control_assert(d->apb_reset);
	if(d->grf_reset)(void)reset_control_assert(d->grf_reset);
	reset_control_put(d->grf_reset),d->grf_reset=NULL;
	reset_control_put(d->apb_reset),d->apb_reset=NULL;
	reset_control_put(d->s_phy_reset),d->s_phy_reset=NULL;
	reset_control_put(d->m_phy_reset),d->m_phy_reset=NULL;
	clk_put(d->ref),d->ref=NULL;
	clk_put(d->pclk),d->pclk=NULL;
	if(d->regs)(void)regmap_exit(d->regs),d->regs=NULL;
}

int samsung_dcphy_probe(device*dev){
	static const regmap_config regmap_cfg={
		.reg_bits=32,
		.val_bits=32,
		.reg_stride=4,
		.max_register=0x744,
	};
	samsung_dcphy*d;
	const samsung_dcphy_variant*variant;
	uint32_t cells;
	int r;
	if(unlikely(!dev||!(d=dev->data)||!dev->of.match||!(variant=dev->of.match->data)))RET(ENODEV);
	if(unlikely(!dev->res||dev->res->length>SIZE_MAX||dev->res->length<0x748U))RET(ENODEV);
	if(of_read_u32(&dev->of,"#phy-cells",&cells)<0||cells!=1U)RET(EINVAL);
	d->dev=dev,d->variant=variant;
	d->regs=regmap_init_mmio(dev,(void*)(uintptr_t)dev->res->base,(size_t)dev->res->length,&regmap_cfg);
	if(!d->regs)RET(errno?:ENOMEM);
	d->grf=syscon_regmap_lookup_by_phandle(dev,"rockchip,grf");
	if(!d->grf){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	d->ref=clk_get(dev,"ref"),d->pclk=clk_get(dev,"pclk");
	if(!d->ref||!d->pclk){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	d->m_phy_reset=reset_control_get(dev,"m_phy");
	d->s_phy_reset=reset_control_get(dev,"s_phy");
	d->apb_reset=reset_control_get(dev,"apb");
	d->grf_reset=reset_control_get(dev,"grf");
	if(!d->m_phy_reset||!d->s_phy_reset||!d->apb_reset||!d->grf_reset){
		r=errno?:EPROBE_DEFER;goto fail;
	}
	d->lane=(phy){
		.dev=dev,
		.ops=&samsung_dcphy_ops,
		.private=d,
	};
	d->phys[0]=&d->lane;
	d->provider=(phy_provider){
		.dev=dev,
		.phys=d->phys,
		.count=1,
		.cells=1,
		.xlate=samsung_dcphy_xlate,
	};
	if((r=phy_provider_register(&d->provider))!=0)goto fail;
	dev_info(dev,"Samsung MIPI DCPHY (%s, up to %llu Mbps)",variant->name,(unsigned long long)(variant->max_rate/1000000U));
	return 0;
fail:
	samsung_dcphy_release(d);
	return r;
}

int samsung_dcphy_remove(device*dev){
	samsung_dcphy*d=dev?dev->data:NULL;
	int r;
	if(unlikely(!d))RET(EINVAL);
	if(d->provider.registered&&(r=phy_provider_unregister(&d->provider))!=0)return r;
	samsung_dcphy_release(d);
	return 0;
}
