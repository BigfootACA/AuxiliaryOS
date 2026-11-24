/* SPDX-License-Identifier: GPL-2.0 */
#define TAG "qcom-qmp-combo-phy"
#include"qcom-qmp-combo.h"
#include"hardware-data.h"

#define QMP_COMBO_MATCH(_cfg,_downstream) \
	&(const qmp_combo_match){.cfg=_cfg,.downstream=_downstream}

static const of_match qmp_combo_of_match_table[]={
	{"qcom,hawi-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&hawi_usb3dpphy_cfg,false)},
	{"qcom,glymur-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&glymur_usb3dpphy_cfg,false)},
	{"qcom,kaanapali-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&sm8750_usb3dpphy_cfg,false)},
	{"qcom,canoe-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&sm8750_usb3dpphy_cfg,true)},
	{"qcom,sar2130p-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&sar2130p_usb3dpphy_cfg,false)},
	{"qcom,sc7180-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&sc7180_usb3dpphy_cfg,false)},
	{"qcom,sc7280-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&sm8250_usb3dpphy_cfg,false)},
	{"qcom,sc8180x-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&sc8180x_usb3dpphy_cfg,false)},
	{"qcom,sc8280xp-qmp-usb43dp-phy",QMP_COMBO_MATCH(&sc8280xp_usb43dpphy_cfg,false)},
	{"qcom,sdm845-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&sdm845_usb3dpphy_cfg,false)},
	{"qcom,usb-ssphy-qmp-dp-combo",QMP_COMBO_MATCH(&sdm845_usb3dpphy_cfg,true)},
	{"qcom,sm6350-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&sm6350_usb3dpphy_cfg,false)},
	{"qcom,sm8150-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&sc8180x_usb3dpphy_cfg,false)},
	{"qcom,sm8250-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&sm8250_usb3dpphy_cfg,false)},
	{"qcom,sm8350-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&sm8350_usb3dpphy_cfg,false)},
	{"qcom,sm8450-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&sm8350_usb3dpphy_cfg,false)},
	{"qcom,sm8550-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&sm8550_usb3dpphy_cfg,false)},
	{"qcom,sm8650-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&sm8650_usb3dpphy_cfg,false)},
	{"qcom,sm8750-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&sm8750_usb3dpphy_cfg,false)},
	{"qcom,x1e80100-qmp-usb3-dp-phy",QMP_COMBO_MATCH(&x1e80100_usb3dpphy_cfg,false)},
	{NULL,NULL},
};

/* The downstream compatible does not name the SoC; the root node does. */
static const struct{
	const char*soc;
	const struct qmp_phy_cfg*cfg;
}qmp_combo_downstream_socs[]={
	{"qcom,kalama",&sm8550_usb3dpphy_cfg},
	/* Kera runs the SM8550 USB3 tables, as mainline Eliza does through SM8650. */
	{"qcom,kera",&sm8650_usb3dpphy_cfg},
	{"qcom,sun",&sm8750_usb3dpphy_cfg},
	{"qcom,canoe",&sm8750_usb3dpphy_cfg},
};

const struct qmp_phy_cfg*qmp_combo_downstream_tree_cfg(fdt tree,const struct qmp_phy_cfg*fallback){
	if(!tree)return fallback;
	for(unsigned i=0;i<ARRAY_SIZE(qmp_combo_downstream_socs);i++)
		if(fdt_node_check_compatible(tree,0,qmp_combo_downstream_socs[i].soc)==0)return qmp_combo_downstream_socs[i].cfg;
	return fallback;
}

const struct qmp_phy_cfg*qmp_combo_downstream_cfg(device*dev,const struct qmp_phy_cfg*fallback){
	return qmp_combo_downstream_tree_cfg(of_node_get_fdt(&dev->of),fallback);
}

int qmp_combo_select_match(device*dev,struct qmp_combo*qmp){
	const qmp_combo_match*match;
	if(unlikely(!dev||!qmp||!dev->of.match||!(match=dev->of.match->data)||!match->cfg))return EINVAL;
	qmp->cfg=match->cfg;
	qmp->downstream=match->downstream;
	if(qmp->downstream)qmp->cfg=qmp_combo_downstream_cfg(dev,qmp->cfg);
	return 0;
}

static driver qmp_combo_driver={
	.id="qcom-qmp-combo-phy",
	.name="Qualcomm QMP USB3/DP combo PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(struct qmp_combo),
	.probe=qmp_combo_probe,
	.remove=qmp_combo_remove,
	.of=(of_match*)qmp_combo_of_match_table,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qmp_combo_driver);
