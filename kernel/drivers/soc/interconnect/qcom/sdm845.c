/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/soc/qcom/icc-rpmh.h>

#include "sdm845-data.h"

static driver qnoc_sdm845_driver={
	.id="qnoc-sdm845",
	.name="Qualcomm SDM845 RPMh Interconnect",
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

REGISTER_DRIVER(qnoc_sdm845_driver);
