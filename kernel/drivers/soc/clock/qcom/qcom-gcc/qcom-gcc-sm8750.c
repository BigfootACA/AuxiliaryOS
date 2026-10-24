/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"qcom-gcc-types.h"
#include"qcom-gcc-sm8750.h"

static const qcom_gcc_profile*const profiles[]={
	&sm8750_profile,
};

static const struct qcom_gcc_observe_reg usb_gdsc_observe_regs[] = {
	{ "CFG2", 0x3900cU, 0U },
	{ "CFG3", 0x39010U, 0U },
	{ "CFG4", 0x39014U, 0U },
	{ "BCR", 0x39000U, 0U },
	{ "CMD", 0x39030U, 0U },
	{ "RCG_CFG", 0x39034U, 0U },
	{ "CBCR", 0x39018U, 0U },
};

static const struct qcom_gcc_gdsc_observation gdsc_observations[] = {
	{
		.profile = &sm8750_profile,
		.domain_id = 4U,
		.regs = usb_gdsc_observe_regs,
		.num_regs = ARRAY_SIZE(usb_gdsc_observe_regs),
		.cache_clock = 157,
	},
};

const qcom_gcc_profile_group qcom_gcc_sm8750_profiles={
	.profiles=profiles,
	.count=ARRAY_SIZE(profiles),
	.observations = gdsc_observations,
	.num_observations = ARRAY_SIZE(gdsc_observations),
	.bindings = sm8750_bindings,
	.num_bindings = ARRAY_SIZE(sm8750_bindings),
};
