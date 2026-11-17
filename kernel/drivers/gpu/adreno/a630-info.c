/* SPDX-License-Identifier: GPL-2.0-only */
#include"exec.h"
#include"a6xx-data.h"
#include<kernel/core/sections.h>
extern const adreno_backend adreno_gen6_backend;
extern const adreno_hwcg_data adreno_a630_hwcg_data;

static const adreno_binding_info binding={
	.gmu="qcom,adreno-gmu",.downstream_gmu="qcom,gmu",
	.legacy_gmu="qcom,gpu-gmu",.legacy_pdc_offset=0x80000U,.legacy_pdc_seq_offset=0x280000U,
	.gpu_size=0x40000U,.gmu_size=0x30000U,.rscc_offset=0x23000U,.pdc=true,
};
#define INFO(patch) { \
	.compatible="qcom,adreno-630."#patch,.chipid=0x06030000U+patch, \
	.gmu_chipid=0x06030000U+(patch<<8), \
	.hwcg_data=&adreno_a630_hwcg_data, \
	.family=ADRENO_6XX_GEN1,.gmu=ADRENO_GMU_LEGACY,.hfi_version=1U,.zap_resume=true, \
	.gmem=0x100000U,.gmem_base=0x100000U,.highest_bank_bit=15U,.iova_reserved_low=0x1000000U, \
	.init=a630_init,.init_count=ARRAY_SIZE(a630_init), \
	.protect=a630_protect,.protect_count=ARRAY_SIZE(a630_protect),.protect_slots=32U, \
	.ccu_cntl=0x10000000U,.blit_eco=BIT(24), \
	.iova_min=0x2000000U,.iova_max=UINT32_MAX, \
	.legacy_gx=&a630_gx_opp,.legacy_cx=&a630_cx_opp, \
	.firmware={[ADRENO_FW_GMU]="a630_gmu.bin",[ADRENO_FW_SQE]="a630_sqe.fw", \
		[ADRENO_FW_ZAP]="a630_zap.mdt"}, \
	.backend=&adreno_gen6_backend,.binding=&binding, \
}
static const adreno_info a630_1=INFO(1);
static const adreno_info a630_2=INFO(2);
INITDATA(adreno_a630_1,INITDATA_ADRENO_GPU,&a630_1);
INITDATA(adreno_a630_2,INITDATA_ADRENO_GPU,&a630_2);
