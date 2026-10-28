/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"qcom-gcc-types.h"
#include"qcom-gcc-sdm845-controllers/sun-gpu.h"

/* Mainline shares clock/reset IDs, but exposes only the CX domain. */
static const qcom_gcc_profile sm8750_gpu_profile={
	.compatible="qcom,sm8750-gpucc",
	.clocks=sun_gpu_clocks,
	.num_clocks=ARRAY_SIZE(sun_gpu_clocks),
	.parents=sun_gpu_parents,
	.num_parents=ARRAY_SIZE(sun_gpu_parents),
	.rates=sun_gpu_rates,
	.num_rates=ARRAY_SIZE(sun_gpu_rates),
	.dividers=sun_gpu_dividers,
	.num_dividers=ARRAY_SIZE(sun_gpu_dividers),
	.resets=sun_gpu_resets,
	.num_resets=ARRAY_SIZE(sun_gpu_resets),
	.gdscs=sun_gpu_gdscs,
	.num_gdscs=1,
	.pll_configs=sun_gpu_pll_configs,
	.num_pll_configs=ARRAY_SIZE(sun_gpu_pll_configs),
	.inits=sun_gpu_inits,
	.num_inits=ARRAY_SIZE(sun_gpu_inits),
	.num_banks=1,
};

static const qcom_gcc_profile*const profiles[]={
	&sm8750_gpu_profile,
	&sun_gpu_profile,
};

/* ARC levels are exposed as level + 1; cover the highest GMU table rate. */
static const qcom_gcc_supply supplies[]={
	{"vdd_cx",193U},{"vdd_mx",193U},
};

const qcom_gcc_profile_group qcom_gcc_sm8750_gpu_profiles={
	.profiles=profiles,
	.count=ARRAY_SIZE(profiles),
	.supplies=supplies,
	.num_supplies=ARRAY_SIZE(supplies),
};
