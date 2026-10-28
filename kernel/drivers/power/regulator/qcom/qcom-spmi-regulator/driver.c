/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm SPMI regulator driver registration.
 */

#include<defines.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include"spmi-regulator.h"
#include"pm8916.h"
#include"pm8005.h"
#include"pm660.h"

static int spmi_regulator_probe(device*dev){
	return qcom_spmi_regulator_core_probe(dev);
}

static int spmi_regulator_remove(device*dev){
	return qcom_spmi_regulator_core_remove(dev);
}

static of_match spmi_regulator_of_match[]={
	{"qcom,pm8916-regulators",(void*)&pm8916_regulator_table},
	{"qcom,pm8005-regulators",(void*)&pm8005_regulator_table},
	{"qcom,pm660-regulators",(void*)&pm660_regulator_table},
	{"qcom,pm660l-regulators",(void*)&pm660l_regulator_table},
	{NULL,NULL},
};

driver qcom_spmi_regulator_driver={
	.id="qcom-spmi-regulator",
	.name="Qualcomm SPMI regulators",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(spmi_regulator_data),
	.probe=spmi_regulator_probe,
	.remove=spmi_regulator_remove,
	.of=spmi_regulator_of_match,
};

REGISTER_DRIVER(qcom_spmi_regulator_driver);
