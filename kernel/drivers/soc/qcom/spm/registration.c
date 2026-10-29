// SPDX-License-Identifier: LGPL-3.0-or-later
/* Qualcomm SPM/SAW driver registration. */

#define TAG "qcom-spm"
#include"spm.h"
#include<errno.h>
#include"data-msm8916.h"

int qcom_spm_probe(device*dev);
int qcom_spm_remove(device*dev);

static const of_match qcom_spm_matches[]={
	{"qcom,msm8916-saw2-v3.0-cpu",&qcom_spm_msm8916_cpu},
	{NULL,NULL},
};

static driver qcom_spm_driver={
	.id="qcom-spm",
	.name="Qualcomm SPM/SAW",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_spm),
	.probe=qcom_spm_probe,
	.remove=qcom_spm_remove,
	.of=(of_match*)qcom_spm_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_spm_driver);
