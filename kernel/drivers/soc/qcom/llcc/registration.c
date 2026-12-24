/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include"llcc-internal.h"
#include"../llcc-data.h"

#endif
static const of_match llcc_matches[]={
	OF_MATCH("qcom,eliza-llcc",&eliza_cfgs),
	OF_MATCH("qcom,glymur-llcc",&glymur_cfgs),
	OF_MATCH("qcom,hawi-llcc", &hawi_cfgs),
	OF_MATCH("qcom,ipq5424-llcc",&ipq5424_cfgs),
	OF_MATCH("qcom,kaanapali-llcc",&kaanapali_cfgs),
	OF_MATCH("qcom,qcs615-llcc",&qcs615_cfgs),
	OF_MATCH("qcom,qcs8300-llcc",&qcs8300_cfgs),
	OF_MATCH("qcom,qdu1000-llcc",&qdu1000_cfgs),
	OF_MATCH("qcom,sa8775p-llcc",&sa8775p_cfgs),
	OF_MATCH("qcom,sar1130p-llcc",&sar1130p_cfgs),
	OF_MATCH("qcom,sar2130p-llcc",&sar2130p_cfgs),
	OF_MATCH("qcom,sc7180-llcc",&sc7180_cfgs),
	OF_MATCH("qcom,sc7280-llcc",&sc7280_cfgs),
	OF_MATCH("qcom,sc8180x-llcc",&sc8180x_cfgs),
	OF_MATCH("qcom,sc8280xp-llcc",&sc8280xp_cfgs),
	OF_MATCH("qcom,sdm670-llcc",&sdm670_cfgs),
	OF_MATCH("qcom,sdm845-llcc",&sdm845_cfgs),
	OF_MATCH("qcom,sm6350-llcc",&sm6350_cfgs),
	OF_MATCH("qcom,sm7150-llcc",&sm7150_cfgs),
	OF_MATCH("qcom,sm8150-llcc",&sm8150_cfgs),
	OF_MATCH("qcom,sm8250-llcc",&sm8250_cfgs),
	OF_MATCH("qcom,sm8350-llcc",&sm8350_cfgs),
	OF_MATCH("qcom,sm8450-llcc",&sm8450_cfgs),
	OF_MATCH("qcom,sm8550-llcc",&sm8550_cfgs),
	OF_MATCH("qcom,sm8650-llcc",&sm8650_cfgs),
	OF_MATCH("qcom,sm8750-llcc",&sm8750_cfgs),
	OF_MATCH("qcom,sun-llcc",&sm8750_cfgs),
	OF_MATCH("qcom,x1e80100-llcc",&x1e80100_cfgs),
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_llcc_acpi,llcc_matches,false);
#else
extern const struct driver_acpi_ops qcom_llcc_acpi;

static driver llcc_driver={
	.acpi=&qcom_llcc_acpi,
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
#endif
