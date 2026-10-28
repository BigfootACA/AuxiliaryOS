/* SPDX-License-Identifier: GPL-2.0 */
#define TAG "qcom-qmp-pcie-phy"
#include"qcom-qmp-pcie.h"
#include"hardware-data.h"

static const of_match qmp_pcie_of_match_table[]={
	{"qcom,glymur-qmp-gen4x2-pcie-phy",&glymur_qmp_gen4x2_pciephy_cfg},
	{"qcom,glymur-qmp-gen5x4-pcie-phy",&glymur_qmp_gen5x4_pciephy_cfg},
	{"qcom,hawi-qmp-gen3x2-pcie-phy",&hawi_qmp_gen3x2_pciephy_cfg},
	{"qcom,hawi-qmp-gen4x1-pcie-phy",&hawi_qmp_gen4x1_pciephy_cfg},
	{"qcom,ipq6018-qmp-pcie-phy",&ipq6018_pciephy_cfg},
	{"qcom,ipq8074-qmp-gen3-pcie-phy",&ipq8074_pciephy_gen3_cfg},
	{"qcom,ipq8074-qmp-pcie-phy",&ipq8074_pciephy_cfg},
	{"qcom,ipq9574-qmp-gen3x1-pcie-phy",&ipq9574_gen3x1_pciephy_cfg},
	{"qcom,ipq9574-qmp-gen3x2-pcie-phy",&ipq9574_gen3x2_pciephy_cfg},
	{"qcom,kaanapali-qmp-gen3x2-pcie-phy",&qmp_v8_gen3x2_pciephy_cfg},
	{"qcom,msm8998-qmp-pcie-phy",&msm8998_pciephy_cfg},
	{"qcom,qcs615-qmp-gen3x1-pcie-phy",&qcs615_pciephy_cfg},
	{"qcom,qcs8300-qmp-gen4x2-pcie-phy",&qcs8300_qmp_gen4x2_pciephy_cfg},
	{"qcom,sa8775p-qmp-gen4x2-pcie-phy",&sa8775p_qmp_gen4x2_pciephy_cfg},
	{"qcom,sa8775p-qmp-gen4x4-pcie-phy",&sa8775p_qmp_gen4x4_pciephy_cfg},
	{"qcom,sar2130p-qmp-gen3x2-pcie-phy",&sar2130p_qmp_gen3x2_pciephy_cfg},
	{"qcom,sc8180x-qmp-pcie-phy",&sc8180x_pciephy_cfg},
	{"qcom,sc8280xp-qmp-gen3x1-pcie-phy",&sc8280xp_qmp_gen3x1_pciephy_cfg},
	{"qcom,sc8280xp-qmp-gen3x2-pcie-phy",&sc8280xp_qmp_gen3x2_pciephy_cfg},
	{"qcom,sc8280xp-qmp-gen3x4-pcie-phy",&sc8280xp_qmp_gen3x4_pciephy_cfg},
	{"qcom,sdm845-qhp-pcie-phy",&sdm845_qhp_pciephy_cfg},
	{"qcom,sdm845-qmp-pcie-phy",&sdm845_qmp_pciephy_cfg},
	{"qcom,sdx55-qmp-pcie-phy",&sdx55_qmp_pciephy_cfg},
	{"qcom,sdx65-qmp-gen4x2-pcie-phy",&sdx65_qmp_pciephy_cfg},
	{"qcom,sm8150-qmp-gen3x1-pcie-phy",&sm8250_qmp_gen3x1_pciephy_cfg},
	{"qcom,sm8150-qmp-gen3x2-pcie-phy",&sm8250_qmp_gen3x2_pciephy_cfg},
	{"qcom,sm8250-qmp-gen3x1-pcie-phy",&sm8250_qmp_gen3x1_pciephy_cfg},
	{"qcom,sm8250-qmp-gen3x2-pcie-phy",&sm8250_qmp_gen3x2_pciephy_cfg},
	{"qcom,sm8250-qmp-modem-pcie-phy",&sm8250_qmp_gen3x2_pciephy_cfg},
	{"qcom,sm8350-qmp-gen3x1-pcie-phy",&sm8350_qmp_gen3x1_pciephy_cfg},
	{"qcom,sm8350-qmp-gen3x2-pcie-phy",&sm8350_qmp_gen3x2_pciephy_cfg},
	{"qcom,sm8450-qmp-gen3x1-pcie-phy",&sm8450_qmp_gen3x1_pciephy_cfg},
	{"qcom,sm8450-qmp-gen4x2-pcie-phy",&sm8450_qmp_gen4x2_pciephy_cfg},
	{"qcom,sm8550-qmp-gen3x2-pcie-phy",&sm8550_qmp_gen3x2_pciephy_cfg},
	{"qcom,sm8550-qmp-gen4x2-pcie-phy",&sm8550_qmp_gen4x2_pciephy_cfg},
	{"qcom,sm8650-qmp-gen3x2-pcie-phy",&sm8550_qmp_gen3x2_pciephy_cfg},
	{"qcom,sm8650-qmp-gen4x2-pcie-phy",&sm8650_qmp_gen4x2_pciephy_cfg},
	{"qcom,sm8750-qmp-gen3x2-pcie-phy",&sm8750_qmp_gen3x2_pciephy_cfg},
	{"qcom,x1e80100-qmp-gen3x2-pcie-phy",&sm8550_qmp_gen3x2_pciephy_cfg},
	{"qcom,x1e80100-qmp-gen4x2-pcie-phy",&x1e80100_qmp_gen4x2_pciephy_cfg},
	{"qcom,x1e80100-qmp-gen4x4-pcie-phy",&x1e80100_qmp_gen4x4_pciephy_cfg},
	{"qcom,x1e80100-qmp-gen4x8-pcie-phy",&x1e80100_qmp_gen4x8_pciephy_cfg},
	{"qcom,x1p42100-qmp-gen4x4-pcie-phy",&qmp_v6_gen4x4_pciephy_cfg},
	{NULL,NULL},
};

static driver qmp_pcie_driver={
	.id="qcom-qmp-pcie-phy",
	.name="Qualcomm QMP PCIe PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_qmp_pcie),
	.probe=qmp_pcie_probe,
	.of=(of_match*)qmp_pcie_of_match_table,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qmp_pcie_driver);
