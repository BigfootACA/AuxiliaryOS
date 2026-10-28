// SPDX-License-Identifier: GPL-2.0-only

#include"arm-smmu.h"

static const arm_smmu_qcom_config qcom_v2_config={0};
static const arm_smmu_context_count msm8998_context_counts[]={
	{13U,12U},
};
static const arm_smmu_context_count sdm630_context_counts[]={
	{21U,7U},{14U,13U},{5U,2U},
};
static const arm_smmu_qcom_config msm8998_v2_config={
	.context_counts=msm8998_context_counts,.context_count_count=ARRAY_SIZE(msm8998_context_counts),
};
static const arm_smmu_qcom_config sdm630_v2_config={
	.context_counts=sdm630_context_counts,.context_count_count=ARRAY_SIZE(sdm630_context_counts),
};
static const arm_smmu_qcom_config qcom_500_config={0};
static const arm_smmu_qcom_config sdm845_500_config={0};
static const arm_smmu_qcom_config qsmmuv500_config={0};

const arm_smmu_profile arm_smmu_profile_qcom_v2={
	.version=ARM_SMMU_V2,.config=&qcom_v2_config,.qcom=true,
	.preserve_boot_streams=true,
};

const arm_smmu_profile arm_smmu_profile_msm8998_v2={
	.version=ARM_SMMU_V2,.config=&msm8998_v2_config,.qcom=true,
	.preserve_boot_streams=true,
};

const arm_smmu_profile arm_smmu_profile_sdm630_v2={
	.version=ARM_SMMU_V2,.config=&sdm630_v2_config,.qcom=true,
	.preserve_boot_streams=true,
};

const arm_smmu_profile arm_smmu_profile_qcom_500={
	.version=ARM_SMMU_V2,.config=&qcom_500_config,.qcom=true,.mmu500=true,
	.preserve_boot_streams=true,
};

const arm_smmu_profile arm_smmu_profile_sdm845_500={
	.version=ARM_SMMU_V2,.config=&sdm845_500_config,.qcom=true,.mmu500=true,
	.sdm845=true,.preserve_boot_streams=true,
};

const arm_smmu_profile arm_smmu_profile_qsmmuv500={
	.version=ARM_SMMU_V2,.config=&qsmmuv500_config,.qcom=true,.mmu500=true,
	.qsmmuv500=true,.s2cr_shcfg=true,.preserve_boot_streams=true,
};
