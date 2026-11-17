/* SPDX-License-Identifier: GPL-2.0-only */
#include"exec.h"
#include<kernel/core/sections.h>
extern const uint8_t _binary_a840_dtb_start[];

static const adreno_binding_info binding={
	.gmu="qcom,adreno-gmu-840.1",.downstream_gmu="qcom,gen8-gmu",
	.downstream_gpu="qcom,adreno-gpu-gen8-2-1",
	.gpu_size=0x40000U,.gmu_size=0x68000U,.rscc_offset=0x19000U,.downstream_rscc=true,
};
static const adreno_info info={
	.compatible="qcom,adreno-44050a01",.chipid=0x44050a01U,.gmu_chipid=0x8020100U,
	.family=ADRENO_8XX_GEN2,.gmu=ADRENO_GMU_BLOCK,.hfi_version=2U,
	.gmem=18U*1024U*1024U,.highest_bank_bit=16U,.ubwc_version=6U,
	.iova_min=UINT64_C(0x100000000),.iova_max=UINT64_MAX,
	.firmware={[ADRENO_FW_GMU]="gen80200_gmu.bin",[ADRENO_FW_SQE]="gen80200_sqe.fw",
		[ADRENO_FW_AQE]="gen80200_aqe.fw"},
	.backend=&adreno_gen8_backend,.binding=&binding,
	.registers=_binary_a840_dtb_start,.rscc_sleep=BIT(30),
};
INITDATA(adreno_a840,INITDATA_ADRENO_GPU,&info);
