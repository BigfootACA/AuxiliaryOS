/* SPDX-License-Identifier: GPL-2.0-only */
#include"exec.h"
#include<kernel/core/sections.h>
extern const uint8_t _binary_a830_dtb_start[];
const adreno_reg adreno_a830_gbif[6]={
	{0x3c03U,0x71e20U},{0x3c04U,0x71e20U},
	{0x3c05U,0x71e20U},{0x3c06U,0x71e20U},
	{AD_GBIF_CONFIG,0x20023000U},{AD_GMU_QOS,0x33U},
};

static const adreno_binding_info binding={
	.gmu="qcom,adreno-gmu-830.1",.downstream_gmu="qcom,gen8-gmu",
	.downstream_gpu="qcom,adreno-gpu-gen8-0-1",
	.gpu_size=0x40000U,.gmu_size=0x68000U,.rscc_offset=0x19000U,.downstream_rscc=true,
};
static const adreno_info info={
	.compatible="qcom,adreno-44050001",.chipid=0x44050001U,.gmu_chipid=0x8000100U,
	.family=ADRENO_8XX_GEN1,.gmu=ADRENO_GMU_BLOCK,.hfi_version=2U,
	.iova_min=UINT64_C(0x100000000),.iova_max=UINT64_MAX,
	.firmware={[ADRENO_FW_GMU]="gen80000_gmu.bin",[ADRENO_FW_SQE]="gen80000_sqe.fw",
		[ADRENO_FW_AQE]="gen80000_aqe.fw"},
	.backend=&adreno_gen8_backend,.binding=&binding,
	.registers=_binary_a830_dtb_start,.rscc_sleep=BIT(16),
};
INITDATA(adreno_a830,INITDATA_ADRENO_GPU,&info);
