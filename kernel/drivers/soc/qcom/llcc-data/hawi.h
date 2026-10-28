/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_SOC_QCOM_LLCC_DATA_HAWI_H
#define KERNEL_DRIVERS_SOC_QCOM_LLCC_DATA_HAWI_H

#include"../llcc/llcc-internal.h"
#include"register-layouts.h"

/*
 * Hawi and Maili receive their slice table from firmware through the
 * memory-region property. The empty static table only selects that source.
 */
static const struct qcom_llcc_config hawi_cfg[] = {
	{
		.firmware_sct = true,
		.reg_offset = llcc_v6_reg_offset,
		.edac_reg_offset = &llcc_v6_edac_reg_offset,
	},
};

static const struct qcom_sct_config hawi_cfgs = {
	.llcc_config = hawi_cfg,
	.num_config = ARRAY_SIZE(hawi_cfg),
};

#endif
