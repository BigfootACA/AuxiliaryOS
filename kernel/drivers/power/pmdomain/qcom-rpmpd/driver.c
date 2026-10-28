/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm RPM power-domain provider registration.
 */

#include<defines.h>
#include<stddef.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include"rpmpd.h"
#include"msm8916.h"
#include"msm8998.h"
#include"sdm660.h"

static int rpmpd_driver_probe(device*dev);
static int rpmpd_driver_remove(device*dev);

static of_match rpmpd_of_match[]={
	{"qcom,msm8909-rpmpd",(void*)&msm8916_rpmpd_desc},
	{"qcom,msm8916-rpmpd",(void*)&msm8916_rpmpd_desc},
	{"qcom,msm8998-rpmpd",(void*)&msm8998_rpmpd_desc},
	{"qcom,sdm660-rpmpd",(void*)&sdm660_rpmpd_desc},
	{NULL,NULL},
};

driver rpmpd_driver={
	.id="qcom-rpmpd",
	.name="Qualcomm RPM power domains",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rpmpd_provider_data),
	.probe=rpmpd_driver_probe,
	.remove=rpmpd_driver_remove,
	.of=rpmpd_of_match,
};

static int rpmpd_driver_probe(device*dev){
	return rpmpd_core_probe(dev);
}

static int rpmpd_driver_remove(device*dev){
	return rpmpd_core_remove(dev);
}

REGISTER_DRIVER(rpmpd_driver);
