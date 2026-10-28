// SPDX-License-Identifier: GPL-2.0-only

#include"arm-smmu.h"

static const arm_smmu_qcom_config qcom_v2_config={0};
static const arm_smmu_qcom_config qcom_500_config={0};
static const arm_smmu_qcom_config sdm845_500_config={0};
static const arm_smmu_qcom_config qsmmuv500_config={0};

const arm_smmu_profile arm_smmu_profile_qcom_v2={
	.version=ARM_SMMU_V2,.config=&qcom_v2_config,.qcom=true,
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
