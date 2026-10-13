/* SPDX-License-Identifier: GPL-2.0 */
#define TAG "qcom-qmp-usb-phy"
#include"qcom-qmp-usb.h"
#include"hardware-data.h"

static clk*qmp_usb_get_optional_alias(device*dev,const char*name,const char*alias){
	clk*clock;
	errno=0;
	clock=clk_get_optional(dev,name);
	if(clock||(errno!=ENOENT&&errno!=ENODEV)||!alias)return clock;
	errno=0;
	return clk_get_optional(dev,alias);
}

static int qmp_usb_get_clocks(qcom_qmp_usb*qmp){
	static const char*const aliases[]={"aux_clk","cfg_ahb_clk","ref_clk","com_aux_clk"};
	int r;
	for(unsigned i=0;i<ARRAYLEN(qmp_usb_phy_clk_l);i++){
		qmp->clks[i]=qmp_usb_get_optional_alias(qmp->dev,qmp_usb_phy_clk_l[i],qmp->downstream?aliases[i]:NULL);
		if(!qmp->clks[i]&&errno)return errno;
	}
	if(qmp->legacy){
		qmp->legacy_clock_consumer.of=qmp->provider_node;
		qmp->pipe_clk=clk_get_index(&qmp->legacy_clock_consumer,0);
	}else qmp->pipe_clk=clk_get(qmp->dev,qmp->downstream?"pipe_clk":"pipe");
	if(!qmp->pipe_clk){
		r=errno?:EPROBE_DEFER;
		return r;
	}
	return 0;
}

static int qmp_usb_get_resets(qcom_qmp_usb*qmp){
	static const char*const aliases[]={"phy_phy_reset","phy_reset"};
	const char*const*names=qmp->legacy?usb3phy_legacy_reset_l:
		usb3phy_reset_l;
	for(unsigned i=0;i<QMP_USB_MAX_RESETS;i++){
		qmp->resets[i]=reset_control_get(qmp->dev,names[i]);
		if(!qmp->resets[i]&&qmp->downstream&&(errno==ENOENT||errno==ENODEV)){
			errno=0;
			qmp->resets[i]=reset_control_get(qmp->dev,aliases[i]);
		}
		if(!qmp->resets[i])return errno?:EPROBE_DEFER;
		qmp->num_resets++;
	}
	return 0;
}

static int qmp_usb_get_regulators(qcom_qmp_usb*qmp){
	static const char*const aliases[]={"vdd","core",NULL};
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	int r;
	if(cfg->num_vregs<0||(unsigned)cfg->num_vregs>QMP_USB_MAX_VREGS)
		return E2BIG;
	for(unsigned i=0;i<(unsigned)cfg->num_vregs;i++){
		qmp->vregs[i]=regulator_get(qmp->dev,cfg->vreg_list[i].supply);
		if(!qmp->vregs[i]&&qmp->downstream&&(errno==ENOENT||errno==ENODEV)&&aliases[i]){
			errno=0;
			qmp->vregs[i]=regulator_get(qmp->dev,aliases[i]);
		}
		if(!qmp->vregs[i])return errno?:EPROBE_DEFER;
		qmp->num_vregs++;
		if(cfg->vreg_list[i].init_load_uA>0&&(r=regulator_set_load(qmp->vregs[i],cfg->vreg_list[i].init_load_uA))!=0)return r;
	}
	return 0;
}

static void qmp_usb_unregister_pipe_clock(qcom_qmp_usb*qmp){
	if(qmp->pipe_clk_provider_registered){
		(void)clk_provider_unregister(&qmp->pipe_clk_provider);
		qmp->pipe_clk_provider_registered=false;
	}
	if(qmp->pipe_clk_hw_registered){
		(void)clk_hw_unregister(qmp->pipe_clk_hw);
		qmp->pipe_clk_hw_registered=false;
	}
	free(qmp->pipe_clk_name),qmp->pipe_clk_name=NULL;
}

static int qmp_usb_register_pipe_clock(qcom_qmp_usb*qmp){
	fdt tree=of_node_get_fdt(&qmp->provider_node);
	uint32_t cells;
	int r;
	if(qmp->downstream)return 0;
	if(unlikely(!tree))return ENODEV;
	if(of_read_u32(&qmp->provider_node,"#clock-cells",&cells)<0||cells!=0)
		return EINVAL;
	qmp->pipe_clk_name=of_read_string(&qmp->provider_node,"clock-output-names",NULL);
	if(!qmp->pipe_clk_name)return ENOENT;
	qmp->pipe_clk_hw=clk_fixed_rate_init(&qmp->pipe_clk_fixed,qmp->pipe_clk_name,125000000U);
	if(!qmp->pipe_clk_hw)return errno?:EINVAL;
	if((r=clk_hw_register(qmp->pipe_clk_hw))!=0)return r;
	qmp->pipe_clk_hw_registered=true;
	qmp->pipe_clk_hws[0]=qmp->pipe_clk_hw;
	qmp->pipe_clk_provider=(clk_provider){
		.dev=qmp->dev,
		.of_fdt=tree,
		.of_node=qmp->provider_node.node,
		.clocks=qmp->pipe_clk_hws,
		.num_clocks=1,
		.clock_cells=0,
		.of_node_valid=true,
	};
	if((r=clk_provider_register(&qmp->pipe_clk_provider))!=0){
		qmp_usb_unregister_pipe_clock(qmp);
		return r;
	}
	qmp->pipe_clk_provider_registered=true;
	return 0;
}

static int qmp_usb_register_phy(qcom_qmp_usb*qmp){
	uint32_t cells;
	int r;
	if(!qmp->downstream&&(of_read_u32(&qmp->provider_node,"#phy-cells",&cells)<0||cells!=0))
		return EINVAL;
	qmp->lane=(phy){
		.dev=qmp->dev,
		.ops=&qmp_usb_phy_ops,
		.private=qmp,
	};
	if(qmp->legacy){
		qmp->lane.of_node=qmp->provider_node.node;
		qmp->lane.of_node_valid=true;
	}
	qmp->lanes[0]=&qmp->lane;
	qmp->provider=(phy_provider){
		.dev=qmp->dev,
		.phys=qmp->lanes,
		.count=1,
		.cells=0,
	};
	if((r=phy_provider_register(&qmp->provider))!=0)return r;
	return 0;
}

static int qmp_usb_probe(device*dev){
	qcom_qmp_usb*qmp;
	int r;
	if(unlikely(!dev||!(qmp=dev->data)||!dev->of.match||!(qmp->cfg=dev->of.match->data)||!dev->res))return EINVAL;
	qmp->dev=dev;
	qmp->downstream=of_is_compatible(&dev->of,"qcom,usb-ssphy-qmp-v2");
	if((r=qmp_usb_find_legacy_child(qmp))!=0)return r;
	if(qmp->legacy)r=qmp_usb_parse_legacy(qmp);
	else r=qmp_usb_parse_consolidated(qmp);
	if(r||(r=qmp_usb_validate_layout(qmp))!=0)return r;
	if((r=qmp_usb_get_clocks(qmp))!=0)goto fail_resources;
	if((r=qmp_usb_get_resets(qmp))!=0)goto fail_resources;
	if((r=qmp_usb_get_regulators(qmp))!=0)goto fail_resources;
	if((r=qmp_usb_register_pipe_clock(qmp))!=0)goto fail_resources;
	if((r=qmp_usb_register_phy(qmp))!=0)goto fail_clock;
	dev_info(dev,"Qualcomm QMP USB3 PHY registered%s",qmp->legacy||qmp->downstream?" (legacy DT)":"");
	return 0;
fail_clock:
	qmp_usb_unregister_pipe_clock(qmp);
fail_resources:
	qmp_usb_put_resources(qmp);
	return r;
}

static const of_match qmp_usb_of_match_table[]={
	{"qcom,glymur-qmp-usb3-uni-phy",&glymur_usb3_uniphy_cfg},
	{"qcom,ipq5424-qmp-usb3-phy",&ipq9574_usb3phy_cfg},
	{"qcom,ipq6018-qmp-usb3-phy",&ipq6018_usb3phy_cfg},
	{"qcom,ipq8074-qmp-usb3-phy",&ipq8074_usb3phy_cfg},
	{"qcom,ipq9574-qmp-usb3-phy",&ipq9574_usb3phy_cfg},
	{"qcom,msm8996-qmp-usb3-phy",&msm8996_usb3phy_cfg},
	{"qcom,qcs8300-qmp-usb3-uni-phy",&qcs8300_usb3_uniphy_cfg},
	{"qcom,qdu1000-qmp-usb3-uni-phy",&qdu1000_usb3_uniphy_cfg},
	{"qcom,sa8775p-qmp-usb3-uni-phy",&sa8775p_usb3_uniphy_cfg},
	{"qcom,sc8180x-qmp-usb3-uni-phy",&sm8150_usb3_uniphy_cfg},
	{"qcom,sc8280xp-qmp-usb3-uni-phy",&sc8280xp_usb3_uniphy_cfg},
	{"qcom,sdm845-qmp-usb3-uni-phy",&qmp_v3_usb3_uniphy_cfg},
	{"qcom,usb-ssphy-qmp-v2",&qmp_v3_usb3_uniphy_cfg},
	{"qcom,sdx55-qmp-usb3-uni-phy",&sdx55_usb3_uniphy_cfg},
	{"qcom,sdx65-qmp-usb3-uni-phy",&sdx65_usb3_uniphy_cfg},
	{"qcom,sdx75-qmp-usb3-uni-phy",&sdx75_usb3_uniphy_cfg},
	{"qcom,sm8150-qmp-usb3-uni-phy",&sm8150_usb3_uniphy_cfg},
	{"qcom,sm8250-qmp-usb3-uni-phy",&sm8250_usb3_uniphy_cfg},
	{"qcom,sm8350-qmp-usb3-uni-phy",&sm8350_usb3_uniphy_cfg},
	{"qcom,x1e80100-qmp-usb3-uni-phy",&x1e80100_usb3_uniphy_cfg},
	{NULL,NULL},
};

static driver qmp_usb_driver={
	.id="qcom-qmp-usb-phy",
	.name="Qualcomm QMP USB3 PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_qmp_usb),
	.probe=qmp_usb_probe,
	.of=(of_match*)qmp_usb_of_match_table,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qmp_usb_driver);
