// SPDX-License-Identifier: GPL-2.0
#define TAG "qcom-edp-phy"
#include"qcom-edp.h"

static int edp_register_phy(qcom_edp*edp){
	uint32_t cells;
	int r;
	if(of_read_u32(&edp->dev->of,"#phy-cells",&cells)<0||cells!=0)
		return EINVAL;
	edp->lane=(phy){
		.dev=edp->dev,
		.ops=&edp_phy_ops,
		.private=edp,
	};
	edp->lanes[0]=&edp->lane;
	edp->phy_provider=(phy_provider){
		.dev=edp->dev,
		.phys=edp->lanes,
		.count=1,
		.cells=0,
	};
	if((r=phy_provider_register(&edp->phy_provider))!=0)return r;
	edp->phy_registered=true;
	return 0;
}

static int edp_cleanup(qcom_edp*edp){
	int r;
	if(edp->phy_registered){
		if((r=phy_provider_unregister(&edp->phy_provider))!=0)return r;
		edp->phy_registered=false;
	}
	if((r=edp_unregister_clocks(edp))!=0)return r;
	edp_put_resources(edp);
	return 0;
}

static int edp_probe(device*dev){
	qcom_edp*edp;
	int cleanup,r;
	if(unlikely(!dev||!dev->of.match))return EINVAL;
	edp=dev->data;
	if(unlikely(!edp))return EINVAL;
	edp->cfg=dev->of.match->data;
	if(unlikely(!edp->cfg))return EINVAL;
	edp->dev=dev;
	edp->is_edp=edp->cfg->default_edp;
	mutex_init(&edp->lock,"qcom-edp-phy");
	if((r=edp_map_resources(edp))!=0)goto fail;
	if((r=edp_get_resources(edp))!=0)goto fail;
	if((r=edp_register_clocks(edp))!=0)goto fail;
	if((r=edp_register_phy(edp))!=0)goto fail;
	dev_info(
		dev,"Qualcomm %s PHY registered (QMP v%u)",
		edp->is_edp?"eDP":"DP",edp->cfg->generation==QCOM_EDP_V4?4U:edp->cfg->generation==QCOM_EDP_V6?6U:8U
	);
	return 0;
fail:
	cleanup=edp_cleanup(edp);
	if(cleanup){
		dev->remove_pending=true;
		return cleanup;
	}
	return r;
}

static int edp_remove(device*dev){
	qcom_edp*edp=dev?dev->data:NULL;
	if(unlikely(!edp))return EINVAL;
	return edp_cleanup(edp);
}

static const of_match edp_of_match[]={
	{"qcom,glymur-dp-phy",&qcom_edp_glymur_cfg},
	{"qcom,sa8775p-edp-phy",&qcom_edp_sa8775p_cfg},
	{"qcom,sc7280-edp-phy",&qcom_edp_sc7280_cfg},
	{"qcom,sc8180x-edp-phy",&qcom_edp_sc8180x_cfg},
	{"qcom,sc8280xp-dp-phy",&qcom_edp_sc8280xp_dp_cfg},
	{"qcom,sc8280xp-edp-phy",&qcom_edp_sc8280xp_edp_cfg},
	{"qcom,x1e80100-dp-phy",&qcom_edp_x1e80100_cfg},
	{"qcom,qcs8300-edp-phy",&qcom_edp_sa8775p_cfg},
	{NULL,NULL},
};

static driver edp_driver={
	.id="qcom-edp-phy",
	.name="Qualcomm standalone DP/eDP QMP PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_edp),
	.probe=edp_probe,
	.remove=edp_remove,
	.of=(of_match*)edp_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(edp_driver);
