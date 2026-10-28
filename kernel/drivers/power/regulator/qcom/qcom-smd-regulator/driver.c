/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm RPM-SMD regulator driver registration.
 */

#include<defines.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include"smd-regulator.h"
#include"pm8916.h"
#include"pm8998.h"
#include"pm660.h"

static int smd_regulator_probe(device*dev){
	return qcom_smd_regulator_core_probe(dev);
}

static int smd_regulator_remove(device*dev){
	return qcom_smd_regulator_core_remove(dev);
}

static of_match smd_regulator_of_match[]={
	{"qcom,rpm-pm8916-regulators",(void*)&pm8916_regulator_table},
	{"qcom,rpm-pm8998-regulators",(void*)&pm8998_regulator_table},
	{"qcom,rpm-pmi8998-regulators",(void*)&pmi8998_regulator_table},
	{"qcom,rpm-pm660-regulators",(void*)&pm660_regulator_table},
	{"qcom,rpm-pm660l-regulators",(void*)&pm660l_regulator_table},
	{NULL,NULL},
};

driver qcom_smd_regulator_driver={
	.id="qcom-smd-regulator",
	.name="Qualcomm RPM-SMD regulators",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(smd_regulator_data),
	.probe=smd_regulator_probe,
	.remove=smd_regulator_remove,
	.of=smd_regulator_of_match,
};

REGISTER_DRIVER(qcom_smd_regulator_driver);
