// SPDX-License-Identifier: LGPL-3.0-or-later
#include"qcom-spmi-mpp.h"

static const of_match pmic_mpp_matches[]={
	{"qcom,pm8019-mpp",(void*)(uintptr_t)6},
	{"qcom,pm8226-mpp",(void*)(uintptr_t)8},
	{"qcom,pm8841-mpp",(void*)(uintptr_t)4},
	{"qcom,pm8916-mpp",(void*)(uintptr_t)4},
	{"qcom,pm8937-mpp",(void*)(uintptr_t)4},
	{"qcom,pm8941-mpp",(void*)(uintptr_t)8},
	{"qcom,pm8950-mpp",(void*)(uintptr_t)4},
	{"qcom,pmi8950-mpp",(void*)(uintptr_t)4},
	{"qcom,pm8994-mpp",(void*)(uintptr_t)8},
	{"qcom,pma8084-mpp",(void*)(uintptr_t)8},
	{"qcom,pmi8994-mpp",(void*)(uintptr_t)4},
	{NULL,NULL},
};

static driver pmic_mpp_driver={
	.id="qcom-spmi-mpp",
	.name="Qualcomm SPMI PMIC MPP/pinctrl",
	.type=DRIVER_PINCTRL,
	.data_size=sizeof(pmic_mpp_state),
	.probe=pmic_mpp_probe,
	.of=(of_match*)pmic_mpp_matches,
};

REGISTER_DRIVER(pmic_mpp_driver);
