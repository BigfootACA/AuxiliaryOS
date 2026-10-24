/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"llcc-internal.h"
#include"../llcc-data.h"

static const of_match llcc_matches[]={
	{"qcom,glymur-llcc",&glymur_cfgs},
	{"qcom,ipq5424-llcc",&ipq5424_cfgs},
	{"qcom,kaanapali-llcc",&kaanapali_cfgs},
	{"qcom,qcs615-llcc",&qcs615_cfgs},
	{"qcom,qcs8300-llcc",&qcs8300_cfgs},
	{"qcom,qdu1000-llcc",&qdu1000_cfgs},
	{"qcom,sa8775p-llcc",&sa8775p_cfgs},
	{"qcom,sar1130p-llcc",&sar1130p_cfgs},
	{"qcom,sar2130p-llcc",&sar2130p_cfgs},
	{"qcom,sc7180-llcc",&sc7180_cfgs},
	{"qcom,sc7280-llcc",&sc7280_cfgs},
	{"qcom,sc8180x-llcc",&sc8180x_cfgs},
	{"qcom,sc8280xp-llcc",&sc8280xp_cfgs},
	{"qcom,sdm670-llcc",&sdm670_cfgs},
	{"qcom,sdm845-llcc",&sdm845_cfgs},
	{"qcom,sm6350-llcc",&sm6350_cfgs},
	{"qcom,sm7150-llcc",&sm7150_cfgs},
	{"qcom,sm8150-llcc",&sm8150_cfgs},
	{"qcom,sm8250-llcc",&sm8250_cfgs},
	{"qcom,sm8350-llcc",&sm8350_cfgs},
	{"qcom,sm8450-llcc",&sm8450_cfgs},
	{"qcom,sm8550-llcc",&sm8550_cfgs},
	{"qcom,sm8650-llcc",&sm8650_cfgs},
	{"qcom,sm8750-llcc",&sm8750_cfgs},
	{"qcom,sun-llcc",&sm8750_cfgs},
	{"qcom,x1e80100-llcc",&x1e80100_cfgs},
	{NULL,NULL},
};

static driver llcc_driver={
	.id="qcom-llcc",
	.name="Qualcomm Last Level Cache Controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_llcc),
	.probe=llcc_probe,
	.remove=llcc_remove,
	.of=(of_match*)llcc_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(llcc_driver);
