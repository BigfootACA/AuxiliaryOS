/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qcom-dsi-phy.h"

static int dsi_phy_enable_supplies(qcom_dsi_phy*d){
	int r;
	for(unsigned i=0;i<d->supply_count;i++)if((r=regulator_enable(d->supplies[i]))!=0){
		while(i)(void)regulator_disable(d->supplies[--i]);
		return r;
	}
	return 0;
}

static void dsi_phy_disable_supplies(qcom_dsi_phy*d){
	for(unsigned i=d->supply_count;i;i--)(void)regulator_disable(d->supplies[i-1]);
}

static int qcom_dsi_phy_init(phy*lane){
	qcom_dsi_phy*d=lane?lane->private:NULL;
	int r;
	if(unlikely(!d))return EINVAL;
	if(d->initialized)return 0;
	if(d->iface_clk&&(r=clk_prepare_enable(d->iface_clk))!=0)return r;
	if(d->ref_clk&&(r=clk_prepare_enable(d->ref_clk))!=0){
		if(d->iface_clk)clk_disable_unprepare(d->iface_clk);
		return r;
	}
	d->initialized=true;
	return 0;
}

static void qcom_dsi_phy_exit(phy*lane){
	qcom_dsi_phy*d=lane?lane->private:NULL;
	if(!d||!d->initialized)return;
	if(d->powered)lane->ops->power_off(lane);
	if(d->ref_clk)clk_disable_unprepare(d->ref_clk);
	if(d->iface_clk)clk_disable_unprepare(d->iface_clk);
	d->initialized=false;
}

static int qcom_dsi_phy_set_mode(phy*lane,phy_mode mode,unsigned submode){
	qcom_dsi_phy*d=lane?lane->private:NULL;
	(void)submode;
	if(unlikely(!d||mode!=PHY_MODE_MIPI_DPHY))return ENOTSUP;
	return 0;
}

static int qcom_dsi_phy_configure(phy*lane,const void*options){
	qcom_dsi_phy*d=lane?lane->private:NULL;
	const qcom_dsi_phy_config*cfg=options;
	qcom_dsi_phy_timing requested={0};
	int r;
	if(unlikely(!d||!cfg||!cfg->bit_rate||!cfg->pixel_rate||!cfg->esc_rate||!cfg->lanes||cfg->lanes>(cfg->cphy?3U:4U)))return EINVAL;
	if(d->powered)return EBUSY;
	if(cfg->cphy&&!d->variant->supports_cphy)return ENOTSUP;
	d->configured=false;
	d->config=*cfg;
	d->bit_rate=cfg->bit_rate;
	d->pixel_rate=cfg->pixel_rate;
	d->cphy=cfg->cphy;
	d->byte_rate=cfg->bit_rate/(d->cphy?7U:8U);
	if(cfg->timing)requested=*cfg->timing;
	if(d->cphy)r=dsi_phy_calc_cphy_timing(d);
	else r=dsi_phy_calc_dphy_timing(d);
	if(r)return r;
	if(!d->cphy&&requested.dphy_timing_valid&&(r=dsi_phy_apply_dphy_timing(d,&requested))!=0)return r;
	if(requested.clk_pre_valid)d->timing.shared.clk_pre=requested.clk_pre;
	if(requested.clk_post_valid)d->timing.shared.clk_post=requested.clk_post;
	if(requested.clk_pre_valid)d->timing.shared.clk_pre_inc_by_2=false;
	if(cfg->timing){
		cfg->timing->clk_pre=d->timing.shared.clk_pre;
		cfg->timing->clk_post=d->timing.shared.clk_post;
		cfg->timing->clk_pre_inc_by_2=d->timing.shared.clk_pre_inc_by_2;
		cfg->timing->byte_intf_clk_div_2=d->timing.shared.byte_intf_clk_div_2;
	}
	d->configured=true;
	return 0;
}

static int qcom_dsi_phy_power_on(phy*lane){
	qcom_dsi_phy*d=lane?lane->private:NULL;
	int r;
	if(unlikely(!d||!d->initialized||!d->configured))return EINVAL;
	if(d->powered)return 0;
	if((r=dsi_phy_enable_supplies(d))!=0)return r;
	if((r=dsi_phy_program_hardware(d))!=0)goto fail_supplies;
	if((r=dsi_phy_program_pll(d))!=0)goto fail_hardware;
	d->powered=true;
	return 0;
fail_hardware:
	dsi_phy_disable_hardware(d);
fail_supplies:
	dsi_phy_disable_supplies(d);
	return r;
}

static void qcom_dsi_phy_power_off(phy*lane){
	qcom_dsi_phy*d=lane?lane->private:NULL;
	if(!d||!d->powered)return;
	dsi_phy_stop_pll(d);
	dsi_phy_disable_hardware(d);
	dsi_phy_disable_supplies(d);
	d->powered=false;
}

const phy_ops qcom_dsi_phy_ops={
	.init=qcom_dsi_phy_init,
	.exit=qcom_dsi_phy_exit,
	.power_on=qcom_dsi_phy_power_on,
	.power_off=qcom_dsi_phy_power_off,
	.set_mode=qcom_dsi_phy_set_mode,
	.configure=qcom_dsi_phy_configure,
};
