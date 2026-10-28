/* SPDX-License-Identifier: GPL-2.0-only */
/* Adapted from Linux drivers/interconnect/qcom/maili.c. */
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/soc/qcom/icc-rpmh.h>

#include "maili-data.h"

static driver qnoc_maili_driver={
	.id="qnoc-maili",
	.name="Qualcomm MAILI RPMh Interconnect",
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

REGISTER_DRIVER(qnoc_maili_driver);
