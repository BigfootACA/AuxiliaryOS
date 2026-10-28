// SPDX-License-Identifier: GPL-2.0-only

#include"arm-smmu.h"

static const arm_smmu_qcom_config qcom_v2_config={0};
static const arm_smmu_context_count msm8998_context_counts[]={
	{13U,12U},
};
static const arm_smmu_context_count sdm630_context_counts[]={
	{21U,7U},{14U,13U},{5U,2U},
};
#define QCOM_ACTLR_GPU (SMMU_QCOM_ACTLR_PREFETCH_DEEP|SMMU_MMU500_ACTLR_CPRE|SMMU_MMU500_ACTLR_CMTLB)
#define QCOM_ACTLR_SHALLOW ((1U<<8)|SMMU_MMU500_ACTLR_CPRE|SMMU_MMU500_ACTLR_CMTLB)
#define QCOM_ACTLR_CMTLB SMMU_MMU500_ACTLR_CMTLB
static const arm_smmu_client_actlr qcom_500_actlrs[]={
	{"qcom,adreno",QCOM_ACTLR_GPU},
	{"qcom,adreno-gmu",QCOM_ACTLR_GPU},
	{"qcom,adreno-gmu-830.1",QCOM_ACTLR_GPU},
	{"qcom,adreno-smmu",QCOM_ACTLR_GPU},
	{"qcom,fastrpc-compute-cb",QCOM_ACTLR_GPU},
	{"qcom,glymur-mdss",QCOM_ACTLR_CMTLB},
	{"qcom,qcm2290-mdss",QCOM_ACTLR_SHALLOW},
	{"qcom,sa8775p-mdss",QCOM_ACTLR_CMTLB},
	{"qcom,sc7280-mdss",QCOM_ACTLR_SHALLOW},
	{"qcom,sc7280-venus",QCOM_ACTLR_SHALLOW},
	{"qcom,sc8180x-mdss",QCOM_ACTLR_SHALLOW},
	{"qcom,sc8280xp-iris",QCOM_ACTLR_SHALLOW},
	{"qcom,sc8280xp-mdss",QCOM_ACTLR_SHALLOW},
	{"qcom,sm6115-mdss",QCOM_ACTLR_SHALLOW},
	{"qcom,sm6125-mdss",QCOM_ACTLR_SHALLOW},
	{"qcom,sm6350-mdss",QCOM_ACTLR_SHALLOW},
	{"qcom,sm8150-mdss",QCOM_ACTLR_SHALLOW},
	{"qcom,sm8250-mdss",QCOM_ACTLR_SHALLOW},
	{"qcom,sm8350-mdss",QCOM_ACTLR_SHALLOW},
	{"qcom,sm8450-mdss",QCOM_ACTLR_CMTLB},
	{"qcom,sm8550-mdss",QCOM_ACTLR_CMTLB},
	{"qcom,sm8650-mdss",QCOM_ACTLR_CMTLB},
	{"qcom,sm8750-mdss",QCOM_ACTLR_CMTLB},
	{"qcom,x1e80100-mdss",QCOM_ACTLR_CMTLB},
	{"qcom,kgsl-3d0",QCOM_ACTLR_GPU},
	{"qcom,gen8-gmu",QCOM_ACTLR_GPU},
};
static const arm_smmu_qcom_config msm8998_v2_config={
	.context_counts=msm8998_context_counts,.context_count_count=ARRAY_SIZE(msm8998_context_counts),
};
static const arm_smmu_qcom_config sdm630_v2_config={
	.context_counts=sdm630_context_counts,.context_count_count=ARRAY_SIZE(sdm630_context_counts),
};
static const arm_smmu_qcom_config qcom_500_config={
	.client_actlrs=qcom_500_actlrs,.client_actlr_count=ARRAY_SIZE(qcom_500_actlrs),
};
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
