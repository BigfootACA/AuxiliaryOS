// SPDX-License-Identifier: GPL-2.0
#include"qcom-edp.h"
#include<errno.h>
#include<kernel/core/kernel.h>

static int edp_poll(
	const edp_region*region,unsigned offset,uint32_t mask,
	unsigned interval_us,unsigned timeout_us
){
	while(timeout_us){
		if(edp_read(region,offset)&mask)return 0;
		unsigned delay=MIN(interval_us,timeout_us);
		usleep(delay);
		timeout_us-=delay;
	}
	return ETIMEDOUT;
}

static const qcom_edp_pll_rate*edp_find_rate(const qcom_edp*edp){
	for(unsigned i=0;i<4U;i++)
		if(edp->cfg->rates[i].link_rate==edp->opts.link_rate)
			return &edp->cfg->rates[i];
	return NULL;
}

static int edp_validate_options(const phy_configure_opts_dp*opts){
	if(
		unlikely(!opts||(opts->link_rate!=1620&&opts->link_rate!=2700&&opts->link_rate!=5400&&opts->link_rate!=8100)||
		(opts->lanes!=1&&opts->lanes!=2&&opts->lanes!=4))
	)return EINVAL;
	for(unsigned i=0;i<opts->lanes;i++)
		if(opts->voltage[i]>3U||opts->pre[i]>3U||opts->voltage[i]+opts->pre[i]>3U)return EINVAL;
	return 0;
}

static uint32_t edp_ldo_value(const qcom_edp*edp){
	if(!edp->is_edp)return 0;
	switch(edp->cfg->ldo){
		case QCOM_EDP_LDO_V3:return edp->opts.link_rate<=2700?0x81:0x41;
		case QCOM_EDP_LDO_V4:return edp->opts.link_rate<=2700?0xc1:0x81;
		case QCOM_EDP_LDO_V6:return edp->opts.link_rate<=2700?0x51:0x91;
	}
	return 0;
}

static void edp_configure_ldo(qcom_edp*edp){
	uint32_t value=edp_ldo_value(edp);
	edp_write(&edp->tx0,TXN_LDO_CONFIG,value);
	edp_write(&edp->tx1,TXN_LDO_CONFIG,edp->opts.lanes>2U?value:0);
}

static int edp_set_voltages(
	qcom_edp*edp,
	const phy_configure_opts_dp*opts
){
	const qcom_edp_swing_cfg*cfg=edp->is_edp?edp->cfg->edp_swing:
		edp->cfg->dp_swing;
	unsigned voltage=0,pre=0;
	uint8_t swing,emphasis;
	for(unsigned i=0;i<opts->lanes;i++){
		voltage=MAX(voltage,opts->voltage[i]);
		pre=MAX(pre,opts->pre[i]);
	}
	if(opts->link_rate<=2700){
		swing=cfg->swing_low[voltage][pre];
		emphasis=cfg->pre_low[voltage][pre];
	}else{
		swing=cfg->swing_high[voltage][pre];
		emphasis=cfg->pre_high[voltage][pre];
	}
	if(swing==0xff||emphasis==0xff)return EINVAL;
	edp_configure_ldo(edp);
	edp_write(&edp->tx0,TXN_TX_DRV_LVL,swing);
	edp_write(&edp->tx0,TXN_TX_EMP_POST1_LVL,emphasis);
	edp_write(&edp->tx1,TXN_TX_DRV_LVL,swing);
	edp_write(&edp->tx1,TXN_TX_EMP_POST1_LVL,emphasis);
	return 0;
}

static int edp_configure_ssc(qcom_edp*edp){
	const qcom_edp_pll_regs*r=edp->cfg->regs;
	uint8_t step1,step2,per1,per2;
	switch(edp->cfg->generation){
		case QCOM_EDP_V4:
			step1=edp->opts.link_rate==5400?0x5c:0x45;
			step2=edp->opts.link_rate==5400?0x08:0x06;
			per1=0x36;
			per2=0x01;
			break;
		case QCOM_EDP_V6:
			step1=edp->opts.link_rate==5400?0x18:0x92;
			step2=edp->opts.link_rate==5400?0x02:0x01;
			per1=0x36;
			per2=0x01;
			break;
		case QCOM_EDP_V8:
			step1=0x5b;
			step2=0x02;
			per1=0x6b;
			per2=0x02;
			break;
		default:return EINVAL;
	}
	edp_write(&edp->pll,r->ssc_center,0x01);
	edp_write(&edp->pll,r->ssc_adj1,0x00);
	edp_write(&edp->pll,r->ssc_per1,per1);
	edp_write(&edp->pll,r->ssc_per2,per2);
	edp_write(&edp->pll,r->ssc_step1,step1);
	edp_write(&edp->pll,r->ssc_step2,step2);
	return 0;
}

static int edp_configure_pll(qcom_edp*edp){
	const qcom_edp_pll_regs*r=edp->cfg->regs;
	const qcom_edp_pll_rate*p=edp_find_rate(edp);
	uint8_t sysclk_en,ivco,lock_cmp,cmn,core_div,bias,core_clk,tune2;
	if(!p)return EINVAL;
	sysclk_en=edp->cfg->generation==QCOM_EDP_V8?0x3b:0x0b;
	ivco=edp->cfg->generation==QCOM_EDP_V4?0x0f:0x07;
	lock_cmp=edp->cfg->generation==QCOM_EDP_V8?0x00:0x08;
	cmn=edp->cfg->generation==QCOM_EDP_V4?0x02:
		edp->cfg->generation==QCOM_EDP_V6?0x12:0x96;
	core_div=edp->cfg->generation==QCOM_EDP_V8?0x0a:0x14;
	bias=edp->cfg->generation==QCOM_EDP_V4?0x17:0x1f;
	core_clk=edp->cfg->generation==QCOM_EDP_V8?0x00:0x0f;
	tune2=edp->cfg->generation==QCOM_EDP_V8?0x01:0x03;
	edp_write(&edp->pll,r->svs_clk_sel,0x01);
	edp_write(&edp->pll,r->sysclk_en,sysclk_en);
	edp_write(&edp->pll,r->sys_clk_ctrl,0x02);
	edp_write(&edp->pll,r->clk_enable,0x0c);
	edp_write(&edp->pll,r->sysclk_buf,0x06);
	edp_write(&edp->pll,r->clk_select,0x30);
	edp_write(&edp->pll,r->hsclk_sel,p->hsclk_sel);
	edp_write(&edp->pll,r->pll_ivco,ivco);
	edp_write(&edp->pll,r->lock_cmp_en,lock_cmp);
	edp_write(&edp->pll,r->pll_cctrl,0x36);
	edp_write(&edp->pll,r->pll_rctrl,0x16);
	edp_write(&edp->pll,r->cp_ctrl,0x06);
	edp_write(&edp->pll,r->dec_start,p->dec_start);
	edp_write(&edp->pll,r->frac1,0x00);
	edp_write(&edp->pll,r->frac2,p->frac2);
	edp_write(&edp->pll,r->frac3,p->frac3);
	edp_write(&edp->pll,r->cmn_config,cmn);
	edp_write(&edp->pll,r->integ0,0x3f);
	edp_write(&edp->pll,r->integ1,0x00);
	edp_write(&edp->pll,r->vco_tune_map,0x00);
	edp_write(&edp->pll,r->lock1,p->lock1);
	edp_write(&edp->pll,r->lock2,p->lock2);
	edp_write(&edp->pll,r->bg_timer,0x0a);
	edp_write(&edp->pll,r->core_div,core_div);
	edp_write(&edp->pll,r->vco_tune_ctrl,0x00);
	edp_write(&edp->pll,r->bias,bias);
	edp_write(&edp->pll,r->core_clk_en,core_clk);
	edp_write(&edp->pll,r->tune1,0xa0);
	edp_write(&edp->pll,r->tune2,tune2);
	if(edp->cfg->generation!=QCOM_EDP_V4){
		edp_write(&edp->pll,r->code1,p->code1);
		edp_write(&edp->pll,r->code2,p->code2);
	}
	return 0;
}

static int edp_set_vco_div(qcom_edp*edp){
	unsigned index;
	switch(edp->opts.link_rate){
		case 1620:index=0;break;
		case 2700:index=1;break;
		case 5400:index=2;break;
		case 8100:index=3;break;
		default:return EINVAL;
	}
	edp_write(&edp->edp,DP_PHY_VCO_DIV,edp->cfg->vco_div[index]);
	return 0;
}

static int edp_phy_init(phy*lane){
	qcom_edp*edp=lane?lane->private:NULL;
	const qcom_edp_pll_regs*r;
	unsigned enabled=0;
	int ret=0;
	if(unlikely(!edp))return EINVAL;
	if((ret=mutex_lock(&edp->lock))!=0)return ret;
	if(edp->initialized)goto done;
	for(unsigned i=0;i<EDP_SUPPLY_COUNT;i++){
		if((ret=regulator_enable(edp->supplies[i]))!=0)goto fail_supplies;
		enabled++;
	}
	for(unsigned i=0;i<edp->clock_count;i++){
		if((ret=clk_prepare_enable(edp->clocks[i]))!=0){
			enabled=i;
			goto fail_clocks;
		}
	}
	r=edp->cfg->regs;
	if(r->clk_fwd)edp_write(&edp->pll,r->clk_fwd,0x3f);
	edp_write(
		&edp->edp,DP_PHY_PD_CTL,
		DP_PHY_PD_CTL_PWRDN|DP_PHY_PD_CTL_AUX_PWRDN|DP_PHY_PD_CTL_PLL_PWRDN|DP_PHY_PD_CTL_DP_CLAMP_EN
	);
	edp_write(&edp->pll,r->bias,edp->cfg->generation==QCOM_EDP_V4?0x17:0x1f);
	edp_write(&edp->edp,DP_PHY_PD_CTL,DP_PHY_PD_CTL_PSR_PWRDN);
	msleep(20);
	edp_write(
		&edp->edp,DP_PHY_PD_CTL,
		DP_PHY_PD_CTL_PWRDN|DP_PHY_PD_CTL_AUX_PWRDN|DP_PHY_PD_CTL_LANE_0_1_PWRDN|DP_PHY_PD_CTL_LANE_2_3_PWRDN|
		DP_PHY_PD_CTL_PLL_PWRDN|DP_PHY_PD_CTL_DP_CLAMP_EN
	);
	edp_write(&edp->edp,DP_PHY_MODE,0xfc);
	for(unsigned i=0;i<EDP_AUX_CFG_COUNT;i++){
		uint8_t value=edp->cfg->aux_cfg[i];
		if(!edp->is_edp&&i==8U)value=0xb7;
		edp_write(&edp->edp,DP_PHY_AUX_CFG(i),value);
	}
	edp_write(
		&edp->edp,DP_PHY_AUX_INTERRUPT_MASK,
		PHY_AUX_STOP_ERR_MASK|PHY_AUX_DEC_ERR_MASK|PHY_AUX_SYNC_ERR_MASK|PHY_AUX_ALIGN_ERR_MASK|PHY_AUX_REQ_ERR_MASK
	);
	msleep(20);
	edp->initialized=true;
	goto done;
fail_clocks:
	while(enabled)clk_disable_unprepare(edp->clocks[--enabled]);
	enabled=EDP_SUPPLY_COUNT;
fail_supplies:
	while(enabled)(void)regulator_disable(edp->supplies[--enabled]);
done:
	mutex_unlock(&edp->lock);
	return ret;
}

static void edp_phy_exit(phy*lane){
	qcom_edp*edp=lane?lane->private:NULL;
	if(!edp||mutex_lock(&edp->lock)!=0)return;
	if(edp->powered){
		edp_write(&edp->edp,DP_PHY_PD_CTL,DP_PHY_PD_CTL_PSR_PWRDN);
		edp->powered=false;
	}
	if(edp->initialized){
		for(unsigned i=edp->clock_count;i;i--)
			clk_disable_unprepare(edp->clocks[i-1U]);
		for(unsigned i=EDP_SUPPLY_COUNT;i;i--)
			(void)regulator_disable(edp->supplies[i-1U]);
		edp->initialized=false;
	}
	mutex_unlock(&edp->lock);
}

static int edp_phy_set_mode(phy*lane,phy_mode mode,unsigned submode){
	qcom_edp*edp=lane?lane->private:NULL;
	bool is_edp;
	int r=0;
	if(unlikely(!edp||mode!=PHY_MODE_DP||(submode!=PHY_SUBMODE_DP&&submode!=PHY_SUBMODE_EDP)))return EINVAL;
	if((r=mutex_lock(&edp->lock))!=0)return r;
	is_edp=submode==PHY_SUBMODE_EDP;
	if(edp->powered&&edp->is_edp!=is_edp)r=EBUSY;
	else{
		edp->is_edp=is_edp;
		if(edp->initialized)edp_write(&edp->edp,DP_PHY_AUX_CFG(8),edp->is_edp?edp->cfg->aux_cfg[8]:0xb7);
	}
	mutex_unlock(&edp->lock);
	return r;
}

static int edp_phy_configure(phy*lane,const void*options){
	qcom_edp*edp=lane?lane->private:NULL;
	const phy_configure_opts_dp*opts=options;
	phy_configure_opts_dp previous;
	int r=0;
	if(unlikely(!edp))return EINVAL;
	if((r=edp_validate_options(opts))!=0)return r;
	if((r=mutex_lock(&edp->lock))!=0)return r;
	previous=edp->opts;
	edp->opts=*opts;
	if(opts->set_voltages)r=edp_set_voltages(edp,opts);
	if(r)edp->opts=previous;
	mutex_unlock(&edp->lock);
	return r;
}

static int edp_phy_power_on(phy*lane){
	qcom_edp*edp=lane?lane->private:NULL;
	const qcom_edp_pll_regs*r;
	uint32_t bias0,driver0,bias1,driver1,cfg1;
	int ret=0;
	if(unlikely(!edp))return EINVAL;
	if((ret=mutex_lock(&edp->lock))!=0)return ret;
	if(edp->powered)goto done;
	if(!edp->initialized||(ret=edp_validate_options(&edp->opts))!=0)
		goto done;
	r=edp->cfg->regs;
	edp_write(
		&edp->edp,DP_PHY_PD_CTL,
		DP_PHY_PD_CTL_PWRDN|DP_PHY_PD_CTL_AUX_PWRDN|DP_PHY_PD_CTL_LANE_0_1_PWRDN|DP_PHY_PD_CTL_LANE_2_3_PWRDN|
		DP_PHY_PD_CTL_PLL_PWRDN|DP_PHY_PD_CTL_DP_CLAMP_EN
	);
	edp_write(&edp->edp,DP_PHY_MODE,0xfc);
	if((ret=edp_poll(&edp->pll,r->cmn_status,BIT(7),5,200))!=0)goto fail;
	edp_configure_ldo(edp);
	edp_write(&edp->tx0,TXN_LANE_MODE_1,0);
	edp_write(&edp->tx1,TXN_LANE_MODE_1,0);
	if(edp->opts.ssc&&(ret=edp_configure_ssc(edp))!=0)goto fail;
	if((ret=edp_configure_pll(edp))!=0)goto fail;
	edp_write(&edp->edp,DP_PHY_TX0_TX1_LANE_CTL,0x05);
	edp_write(&edp->edp,DP_PHY_TX2_TX3_LANE_CTL,0x05);
	for(unsigned block=0;block<2U;block++){
		edp_region*tx=block?&edp->tx1:&edp->tx0;
		edp_write(tx,TXN_TRANSCEIVER_BIAS_EN,0x03);
		edp_write(tx,TXN_CLKBUF_ENABLE,0x0f);
		edp_write(tx,TXN_RESET_TSYNC_EN,0x03);
		edp_write(tx,TXN_TRAN_DRVR_EMP_EN,0x01);
		edp_write(tx,TXN_TX_BAND,0x04);
	}
	if((ret=edp_set_vco_div(edp))!=0)goto fail;
	edp_write(&edp->edp,DP_PHY_CFG,0x01);
	edp_write(&edp->edp,DP_PHY_CFG,0x05);
	edp_write(&edp->edp,DP_PHY_CFG,0x01);
	edp_write(&edp->edp,DP_PHY_CFG,0x09);
	edp_write(&edp->pll,r->reset_sm,0x20);
	if((ret=edp_poll(&edp->pll,r->ready_status,BIT(0),500,10000))!=0)
		goto fail;
	edp_write(&edp->edp,DP_PHY_CFG,0x19);
	for(unsigned block=0;block<2U;block++){
		edp_region*tx=block?&edp->tx1:&edp->tx0;
		edp_write(tx,TXN_HIGHZ_DRVR_EN,0x1f);
		edp_write(tx,TXN_HIGHZ_DRVR_EN,0x04);
		edp_write(tx,TXN_TX_POL_INV,0x00);
		edp_write(tx,TXN_TX_DRV_LVL_OFFSET,0x10);
		edp_write(tx,TXN_RES_CODE_LANE_OFFSET_TX0,0x11);
		edp_write(tx,TXN_RES_CODE_LANE_OFFSET_TX1,0x11);
		edp_write(tx,TXN_TX_EMP_POST1_LVL,0x10);
		edp_write(tx,TXN_TX_DRV_LVL,0x1f);
	}
	if(edp->opts.lanes==1U){
		bias0=0x01;
		bias1=0;
		driver0=0x06;
		driver1=0x07;
		cfg1=0x01;
	}else if(edp->opts.lanes==2U){
		bias0=0x03;
		bias1=0;
		driver0=0x04;
		driver1=0x07;
		cfg1=0x03;
	}else{
		bias0=0x03;
		bias1=0x03;
		driver0=0x04;
		driver1=0x04;
		cfg1=0x0f;
	}
	edp_write(&edp->tx0,TXN_HIGHZ_DRVR_EN,driver0);
	edp_write(&edp->tx0,TXN_TRANSCEIVER_BIAS_EN,bias0);
	edp_write(&edp->tx1,TXN_HIGHZ_DRVR_EN,driver1);
	edp_write(&edp->tx1,TXN_TRANSCEIVER_BIAS_EN,bias1);
	edp_write(&edp->edp,DP_PHY_CFG_1,cfg1);
	edp_write(&edp->edp,DP_PHY_CFG,0x18);
	usleep(100);
	edp_write(&edp->edp,DP_PHY_CFG,0x19);
	if((ret=edp_poll(&edp->edp,DP_PHY_STATUS,BIT(1),500,10000))!=0)
		goto fail;
	edp->powered=true;
	goto done;
fail:
	edp_write(&edp->edp,DP_PHY_PD_CTL,DP_PHY_PD_CTL_PSR_PWRDN);
done:
	mutex_unlock(&edp->lock);
	return ret;
}

static void edp_phy_power_off(phy*lane){
	qcom_edp*edp=lane?lane->private:NULL;
	if(!edp||mutex_lock(&edp->lock)!=0)return;
	if(edp->powered)
		edp_write(&edp->edp,DP_PHY_PD_CTL,DP_PHY_PD_CTL_PSR_PWRDN);
	edp->powered=false;
	mutex_unlock(&edp->lock);
}

const phy_ops edp_phy_ops={
	.init=edp_phy_init,
	.exit=edp_phy_exit,
	.set_mode=edp_phy_set_mode,
	.configure=edp_phy_configure,
	.power_on=edp_phy_power_on,
	.power_off=edp_phy_power_off,
};
