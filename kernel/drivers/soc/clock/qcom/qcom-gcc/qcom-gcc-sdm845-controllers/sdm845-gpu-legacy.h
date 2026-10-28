/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SOC_CLOCK_QCOM_SDM845_GPU_LEGACY_H
#define KERNEL_DRIVERS_SOC_CLOCK_QCOM_SDM845_GPU_LEGACY_H

static const qcom_gcc_profile sdm845_gpu_legacy_profile={
	.compatible="qcom,gpucc-sdm845-v2",
	.clocks=sdm845_gpu_clocks,.num_clocks=ARRAY_SIZE(sdm845_gpu_clocks),
	.parents=sdm845_gpu_parents,.num_parents=ARRAY_SIZE(sdm845_gpu_parents),
	.rates=sdm845_gpu_rates,.num_rates=ARRAY_SIZE(sdm845_gpu_rates),
	.dividers=sdm845_gpu_dividers,.num_dividers=ARRAY_SIZE(sdm845_gpu_dividers),
	.pll_configs=sdm845_gpu_pll_configs,.num_pll_configs=ARRAY_SIZE(sdm845_gpu_pll_configs),
	.inits=sdm845_gpu_inits,.num_inits=ARRAY_SIZE(sdm845_gpu_inits),.num_banks=1U,
};
/* Downstream GPUCC IDs; GDSCs remain regulator providers. */
static const uint16_t sdm845_gpu_legacy_ids[]={
	UINT16_MAX,UINT16_MAX,UINT16_MAX,UINT16_MAX,0U,UINT16_MAX,UINT16_MAX,
	UINT16_MAX,UINT16_MAX,UINT16_MAX,1U,UINT16_MAX,UINT16_MAX,UINT16_MAX,
	UINT16_MAX,UINT16_MAX,UINT16_MAX,3U,UINT16_MAX,UINT16_MAX,UINT16_MAX,
	UINT16_MAX,UINT16_MAX,UINT16_MAX,2U,UINT16_MAX,UINT16_MAX,UINT16_MAX,
};
static const qcom_gcc_binding sdm845_gpu_legacy_bindings[]={
	{.compatible="qcom,gpucc-sdm845-v2",.profile=&sdm845_gpu_legacy_profile,
		.clock_ids=sdm845_gpu_legacy_ids,.num_clock_ids=ARRAY_SIZE(sdm845_gpu_legacy_ids)},
};
static const qcom_gcc_profile*const sdm845_gpu_legacy_profiles[]={&sdm845_gpu_legacy_profile};
static const qcom_gcc_supply sdm845_gpu_legacy_supplies[]={
	{"vdd_cx",129U},{"vdd_mx",49U},
};
#endif
