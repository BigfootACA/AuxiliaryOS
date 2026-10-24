/* SPDX-License-Identifier: GPL-2.0 */
#define TAG "qcom-qmp-combo-phy"
#include"qcom-qmp-combo.h"
#include"hardware-data.h"

static const of_match qmp_combo_of_match_table[]={
	{"qcom,glymur-qmp-usb3-dp-phy",&glymur_usb3dpphy_cfg},
	{"qcom,sar2130p-qmp-usb3-dp-phy",&sar2130p_usb3dpphy_cfg},
	{"qcom,sc7180-qmp-usb3-dp-phy",&sc7180_usb3dpphy_cfg},
	{"qcom,sc7280-qmp-usb3-dp-phy",&sm8250_usb3dpphy_cfg},
	{"qcom,sc8180x-qmp-usb3-dp-phy",&sc8180x_usb3dpphy_cfg},
	{"qcom,sc8280xp-qmp-usb43dp-phy",&sc8280xp_usb43dpphy_cfg},
	{"qcom,sdm845-qmp-usb3-dp-phy",&sdm845_usb3dpphy_cfg},
	{"qcom,usb-ssphy-qmp-dp-combo",&sdm845_usb3dpphy_cfg},
	{"qcom,sm6350-qmp-usb3-dp-phy",&sm6350_usb3dpphy_cfg},
	{"qcom,sm8150-qmp-usb3-dp-phy",&sc8180x_usb3dpphy_cfg},
	{"qcom,sm8250-qmp-usb3-dp-phy",&sm8250_usb3dpphy_cfg},
	{"qcom,sm8350-qmp-usb3-dp-phy",&sm8350_usb3dpphy_cfg},
	{"qcom,sm8450-qmp-usb3-dp-phy",&sm8350_usb3dpphy_cfg},
	{"qcom,sm8550-qmp-usb3-dp-phy",&sm8550_usb3dpphy_cfg},
	{"qcom,sm8650-qmp-usb3-dp-phy",&sm8650_usb3dpphy_cfg},
	{"qcom,sm8750-qmp-usb3-dp-phy",&sm8750_usb3dpphy_cfg},
	{"qcom,x1e80100-qmp-usb3-dp-phy",&x1e80100_usb3dpphy_cfg},
	{NULL,NULL},
};

/* The downstream compatible does not name the SoC; the root node does. */
static const struct{
	const char*soc;
	const struct qmp_phy_cfg*cfg;
}qmp_combo_downstream_socs[]={
	{"qcom,sun",&sm8750_usb3dpphy_cfg},
};

const struct qmp_phy_cfg*qmp_combo_downstream_cfg(device*dev,const struct qmp_phy_cfg*fallback){
	fdt tree=of_node_get_fdt(&dev->of);
	if(!tree)return fallback;
	for(unsigned i=0;i<ARRAY_SIZE(qmp_combo_downstream_socs);i++)
		if(fdt_node_check_compatible(tree,0,qmp_combo_downstream_socs[i].soc)==0)return qmp_combo_downstream_socs[i].cfg;
	return fallback;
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
