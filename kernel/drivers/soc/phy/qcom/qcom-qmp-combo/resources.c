/* SPDX-License-Identifier: GPL-2.0 */
#define TAG "qcom-qmp-combo-phy"
#include"qcom-qmp-combo.h"
#include"hardware-data.h"

static clk*qmp_combo_get_optional_alias(device*dev,const char*name,const char*alias){
	clk*clock;
	errno=0;
	clock=clk_get_optional(dev,name);
	if(clock||(errno!=ENOENT&&errno!=ENODEV)||!alias)return clock;
	errno=0;
	return clk_get_optional(dev,alias);
}

static reset_control*qmp_combo_get_reset_alias(device*dev,const char*name,const char*alias){
	reset_control*reset;
	errno=0;
	reset=reset_control_get(dev,name);
	if(reset||(errno!=ENOENT&&errno!=ENODEV)||!alias)return reset;
	errno=0;
	return reset_control_get(dev,alias);
}

static regulator*qmp_combo_get_regulator_alias(device*dev,const char*name,const char*alias){
	regulator*supply;
	errno=0;
	supply=regulator_get(dev,name);
	if(supply||(errno!=ENOENT&&errno!=ENODEV)||!alias)return supply;
	errno=0;
	return regulator_get(dev,alias);
}

void qmp_combo_put_resources(struct qmp_combo*qmp){
	for(unsigned i=0;i<qmp->num_vregs;i++){
		regulator_put(qmp->vregs[i]);qmp->vregs[i]=NULL;
	}
	qmp->num_vregs=0;
	for(unsigned i=0;i<qmp->num_resets;i++){
		reset_control_put(qmp->resets[i]);qmp->resets[i]=NULL;
	}
	qmp->num_resets=0;
	clk_put(qmp->pipe_clk),qmp->pipe_clk=NULL;
	clk_put(qmp->ref_clk_src),qmp->ref_clk_src=NULL;
	for(unsigned i=0;i<QMP_COMBO_MAX_CLOCKS;i++){
		clk_put(qmp->clks[i]);qmp->clks[i]=NULL;
	}
}

int qmp_combo_get_resources(struct qmp_combo*qmp){
	static const char*const clock_aliases[]={"aux_clk","cfg_ahb_clk","ref_clk","com_aux_clk"};
	static const char*const reset_aliases[]={"phy_reset","global_phy_reset"};
	static const char*const regulator_aliases[]={"vdd","core",NULL};
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	int r;
	for(unsigned i=0;i<ARRAYLEN(qmp_combo_phy_clk_l);i++){
		const char*alias=qmp->downstream?clock_aliases[i]:NULL;
		qmp->clks[i]=qmp_combo_get_optional_alias(qmp->dev,qmp_combo_phy_clk_l[i],alias);
		if(!qmp->clks[i]&&errno)return errno;
	}
	if(qmp->downstream){
		qmp->ref_clk_src=clk_get_optional(qmp->dev,"ref_clk_src");
		if(!qmp->ref_clk_src&&errno)return errno;
	}
	if(qmp->legacy){
		if(qmp->usb_node.fdt!=qmp->dev->of.fdt||qmp->usb_node.node<0)return EINVAL;
		qmp->legacy_clock_consumer.of=(of_node){
			.fdt=qmp->dev->of.fdt,
			.node=qmp->usb_node.node,
		};
		qmp->pipe_clk=clk_get_index(&qmp->legacy_clock_consumer,0);
	}else qmp->pipe_clk=clk_get(qmp->dev,qmp->downstream?"pipe_clk":"usb3_pipe");
	if(!qmp->pipe_clk)return errno?:EPROBE_DEFER;
	if(cfg->num_resets<1||(unsigned)cfg->num_resets>QMP_COMBO_MAX_RESETS)return E2BIG;
	for(unsigned i=0;i<(unsigned)cfg->num_resets;i++){
		const char*alias=qmp->downstream?reset_aliases[i]:NULL;
		qmp->resets[i]=qmp_combo_get_reset_alias(qmp->dev,cfg->reset_list[i],alias);
		if(!qmp->resets[i])return errno?:EPROBE_DEFER;
		qmp->num_resets++;
	}
	if(cfg->num_vregs<1||(unsigned)cfg->num_vregs>QMP_COMBO_MAX_VREGS)return E2BIG;
	for(unsigned i=0;i<(unsigned)cfg->num_vregs;i++){
		const char*alias=qmp->downstream?regulator_aliases[i]:NULL;
		qmp->vregs[i]=qmp_combo_get_regulator_alias(qmp->dev,cfg->vreg_list[i].supply,alias);
		if(!qmp->vregs[i])return errno?:EPROBE_DEFER;
		qmp->num_vregs++;
		if(cfg->vreg_list[i].init_load_uA>0&&(r=regulator_set_load(qmp->vregs[i],cfg->vreg_list[i].init_load_uA))!=0)return r;
	}
	return 0;
}
