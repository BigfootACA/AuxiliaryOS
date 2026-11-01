
/* SPDX-License-Identifier: GPL-2.0 */
#define TAG "qcom-qmp-ufs-phy"
#include"qcom-qmp-ufs.h"
#include"hardware-data.h"

static int qmp_ufs_unregister_symbol_clocks(qcom_qmp_ufs*qmp){
	int r;
	if(qmp->symbol_provider_registered){
		if((r=clk_provider_unregister(&qmp->symbol_provider))!=0)return r;
		qmp->symbol_provider_registered=false;
	}
	while(qmp->symbol_registered){
		unsigned index=qmp->symbol_registered-1;
		if((r=clk_hw_unregister(qmp->symbol_hws[index]))!=0)return r;
		qmp->symbol_registered=index;
	}
	return 0;
}

static int qmp_ufs_register_symbol_clocks(qcom_qmp_ufs*qmp){
	static const char*const suffix[QMP_UFS_SYMBOL_CLOCKS]={
		"rx_symbol_0","rx_symbol_1","tx_symbol_0",
	};
	uint32_t cells;
	int r=of_read_u32(&qmp->provider_node,"#clock-cells",&cells);
	if(r<0)return r==-FDT_ERR_NOTFOUND?0:EINVAL;
	if(cells!=1)return EINVAL;
	for(unsigned i=0;i<QMP_UFS_SYMBOL_CLOCKS;i++){
		snprintf(qmp->symbol_names[i],sizeof(qmp->symbol_names[i]),"%s::%s",qmp->dev->id,suffix[i]);
		qmp->symbol_hws[i]=clk_fixed_rate_init(&qmp->symbol_fixed[i],qmp->symbol_names[i],0);
		if(!qmp->symbol_hws[i]){
			r=errno?:EINVAL;
			goto fail;
		}
		if((r=clk_hw_register(qmp->symbol_hws[i]))!=0)goto fail;
		qmp->symbol_registered++;
	}
	qmp->symbol_provider=(clk_provider){
		.dev=qmp->dev,
		.of_fdt=of_node_get_fdt(&qmp->provider_node),
		.of_node=qmp->provider_node.node,
		.clocks=qmp->symbol_hws,
		.num_clocks=QMP_UFS_SYMBOL_CLOCKS,
		.clock_cells=1,
		.xlate=clk_provider_simple_xlate,
		.of_node_valid=true,
	};
	if((r=clk_provider_register(&qmp->symbol_provider))!=0)goto fail;
	qmp->symbol_provider_registered=true;
	return 0;
fail:
	(void)qmp_ufs_unregister_symbol_clocks(qmp);
	return r;
}

static int qmp_ufs_register_phy(qcom_qmp_ufs*qmp){
	uint32_t cells;
	int r;
	if(of_read_u32(&qmp->provider_node,"#phy-cells",&cells)<0||cells!=0)
		return EINVAL;
	qmp->lane=(phy){.dev=qmp->dev,.ops=&qmp_ufs_phy_ops,.private=qmp};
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
	qmp->phy_registered=true;
	return 0;
}

static int qmp_ufs_validate(qcom_qmp_ufs*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	if (unlikely(!cfg))
		return EINVAL;
	if (cfg->unsupported) {
		dev_error(qmp->dev,
			  "QMP UFS PHY tables are not available for this compatible");
		return ENOTSUP;
	}
	if (unlikely(!qmp_ufs_cfg_supported(cfg)))
		return EINVAL;
	if(
		!qmp_ufs_range_valid(&qmp->pcs,cfg->regs[QPHY_START_CTRL])||
		!qmp_ufs_range_valid(&qmp->pcs,cfg->regs[QPHY_PCS_READY_STATUS])||
		!qmp_ufs_range_valid(&qmp->pcs,cfg->regs[QPHY_PCS_POWER_DOWN_CONTROL])||
		(!cfg->no_pcs_sw_reset&&!qmp_ufs_range_valid(&qmp->pcs,cfg->regs[QPHY_SW_RESET]))||
		(cfg->has_rx_linecfg&&!qmp_ufs_range_valid(&qmp->pcs,cfg->rx_linecfg_disable))
	)return ERANGE;
	return 0;
}

bool qmp_ufs_cfg_supported(const struct qmp_phy_cfg *cfg)
{
	return cfg && !cfg->unsupported && cfg->regs && cfg->lanes >= 1 &&
		cfg->lanes <= 2 && cfg->max_supported_gear;
}

static int qmp_ufs_release(qcom_qmp_ufs*qmp){
	int r;
	if(!qmp)return 0;
	if(qmp->phy_registered){
		if((r=phy_provider_unregister(&qmp->provider))!=0)return r;
		qmp->phy_registered=false;
	}
	if(qmp->powered)qmp_ufs_phy_power_off(&qmp->lane);
	if(qmp->ufs_reset)qmp_ufs_phy_exit(&qmp->lane);
	if(qmp->domain_enabled)(void)regulator_disable(qmp->vregs[2]),qmp->domain_enabled=false;
	if((r=qmp_ufs_unregister_symbol_clocks(qmp))!=0)return r;
	qmp_ufs_put_resources(qmp);
	qmp->mode=PHY_MODE_INVALID,qmp->gear=0;
	return 0;
}

static int qmp_ufs_probe(device*dev){
	qcom_qmp_ufs*qmp;
	int r;
	if(unlikely(!dev||!(qmp=dev->data)||!dev->of.match||!(qmp->cfg=dev->of.match->data)||!dev->res))return EINVAL;
	qmp->dev=dev;
	if((r=qmp_ufs_find_provider_node(qmp))!=0)goto fail;
	if((r=qmp_ufs_parse_resources(qmp))!=0)goto fail;
	if((r=qmp_ufs_validate(qmp))!=0)goto fail;
	if((r=qmp_ufs_get_resources(qmp))!=0)goto fail;
	/*
	 * vdd-phy-gdsc is the PHY's power domain, which the upstream binding
	 * powers from probe on. The host resets the UFS block before it powers
	 * the PHY on, and a reset does not reach a collapsed domain: state an
	 * earlier kernel left there, such as one handing over by kexec, would
	 * survive. Hold the domain on for the life of the PHY.
	 */
	if(qmp->vregs[2]){
		if((r=regulator_enable(qmp->vregs[2]))!=0)goto fail;
		qmp->domain_enabled=true;
	}
	if((r=qmp_ufs_register_symbol_clocks(qmp))!=0)goto fail;
	if((r=qmp_ufs_register_phy(qmp))!=0)goto fail;
	dev_info(dev,"QMP UFS PHY (%u lane%s, HS-G%u)",qmp->cfg->lanes,qmp->cfg->lanes==1?"":"s",qmp->cfg->max_supported_gear);
	return 0;
fail:
	{
		int cleanup=qmp_ufs_release(qmp);
		if(cleanup){
			dev->remove_pending=true;
			return cleanup;
		}
	}
	return r;
}

static int qmp_ufs_remove(device*dev){
	qcom_qmp_ufs*qmp=dev?dev->data:NULL;
	if(unlikely(!qmp))return EINVAL;
	return qmp_ufs_release(qmp);
}

/*
 * No Maili PHY programming has been published.  Keep the compatible bound
 * to this marker so probe fails instead of silently applying Hawi tables.
 */
static const struct qmp_phy_cfg maili_ufsphy_cfg = {
	.unsupported = true,
};

static const of_match qmp_ufs_of_match[]={
	{"qcom,milos-qmp-ufs-phy",&milos_ufsphy_cfg},
	{"qcom,msm8996-qmp-ufs-phy",&msm8996_ufsphy_cfg},
	{"qcom,msm8998-qmp-ufs-phy",&sdm845_ufsphy_cfg},
	{"qcom,sa8775p-qmp-ufs-phy",&sa8775p_ufsphy_cfg},
	{"qcom,sc7180-qmp-ufs-phy",&sm7150_ufsphy_cfg},
	{"qcom,sc7280-qmp-ufs-phy",&sc7280_ufsphy_cfg},
	{"qcom,sc8180x-qmp-ufs-phy",&sm8150_ufsphy_cfg},
	{"qcom,sc8280xp-qmp-ufs-phy",&sc8280xp_ufsphy_cfg},
	{"qcom,sdm845-qmp-ufs-phy",&sdm845_ufsphy_cfg},
	{"qcom,ufs-phy-qmp-v3",&sdm845_ufsphy_cfg},
	{"qcom,sm6115-qmp-ufs-phy",&sm6115_ufsphy_cfg},
	{"qcom,sm6125-qmp-ufs-phy",&sm6115_ufsphy_cfg},
	{"qcom,sm6350-qmp-ufs-phy",&sdm845_ufsphy_cfg},
	{"qcom,sm7150-qmp-ufs-phy",&sm7150_ufsphy_cfg},
	{"qcom,sm8150-qmp-ufs-phy",&sm8150_ufsphy_cfg},
	{"qcom,sm8250-qmp-ufs-phy",&sm8250_ufsphy_cfg},
	{"qcom,sm8350-qmp-ufs-phy",&sm8350_ufsphy_cfg},
	{"qcom,sm8450-qmp-ufs-phy",&sm8450_ufsphy_cfg},
	{"qcom,sm8475-qmp-ufs-phy",&sm8475_ufsphy_cfg},
	{"qcom,sm8550-qmp-ufs-phy",&sm8550_ufsphy_cfg},
	{"qcom,ufs-phy-qmp-v4-kalama",&sm8550_ufsphy_cfg},
	{"qcom,sm8650-qmp-ufs-phy",&sm8650_ufsphy_cfg},
	{"qcom,ufs-phy-qmp-v4-pineapple",&sm8650_ufsphy_cfg},
	{"qcom,eliza-qmp-ufs-phy",&eliza_ufsphy_cfg},
	{"qcom,ufs-phy-qmp-v4-niobe",&eliza_ufsphy_cfg},
	{"qcom,sm8750-qmp-ufs-phy",&sm8750_ufsphy_cfg},
	{"qcom,ufs-phy-qmp-v4-sun",&sm8750_ufsphy_cfg},
	{"qcom,kaanapali-qmp-ufs-phy",&sm8750_ufsphy_cfg},
	{"qcom,hawi-qmp-ufs-phy",&hawi_ufsphy_cfg},
	{"qcom,maili-qmp-ufs-phy", &maili_ufsphy_cfg},
	{"qcom,ufs-phy-qmp-v4-canoe",&sm8750_ufsphy_cfg},
	{NULL,NULL},
};

static driver qmp_ufs_driver={
	.id="qcom-qmp-ufs-phy",
	.name="Qualcomm QMP UFS PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_qmp_ufs),
	.probe=qmp_ufs_probe,
	.remove=qmp_ufs_remove,
	.of=(of_match*)qmp_ufs_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qmp_ufs_driver);
