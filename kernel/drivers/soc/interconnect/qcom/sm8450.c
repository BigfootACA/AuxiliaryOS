/* SPDX-License-Identifier: GPL-2.0-only */
/* Adapted from Linux drivers/interconnect/qcom/sm8450.c. */
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/soc/qcom/icc-rpmh.h>

#include "sm8450-data.h"

static driver qnoc_sm8450_driver={
	.id="qnoc-sm8450",
	.name="Qualcomm SM8450 RPMh Interconnect",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_icc_provider),
	.of=qnoc_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
	.probe=qcom_icc_rpmh_probe,
	.remove=qcom_icc_rpmh_remove,
};

REGISTER_DRIVER(qnoc_sm8450_driver);
