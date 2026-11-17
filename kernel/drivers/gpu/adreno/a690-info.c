/* SPDX-License-Identifier: GPL-2.0-only */
#include"exec.h"
#include"a690-data.h"
#include<kernel/core/sections.h>
extern const adreno_backend adreno_gen6_block_backend;

static const adreno_binding_info binding={
	.gmu="qcom,adreno-gmu-690.0",.downstream_gmu="qcom,gmu",
	.gpu_size=0x40000U,.gmu_size=0x34000U,.rscc_size=0x1500U,
	.separate_rscc=true,.pdc=true,.pdc_in_aop=true,
};
static const adreno_block_layout block={
	.retention=0x1f9ccU,.chipid=0x1f982U,.log=0x1f900U,
	.fence=BIT(31)|(0xaU<<18)|0xa0U,.sequence=0x180U,.hidden=0x80000000U,
	.tcs_count=4U,
};
static const adreno_info info={
	.compatible="qcom,adreno-690.0",.chipid=0x06090000U,.gmu_chipid=0x06090000U,
	.family=ADRENO_6XX_GEN4,.gmu=ADRENO_GMU_BLOCK,.hfi_version=2U,.apriv=true,
	.has_lpac=true,.gmem=0x400000U,.highest_bank_bit=16U,.ubwc_version=4U,
	.init=a690_init,.init_count=ARRAY_SIZE(a690_init),
	.protect=a690_protect,.protect_count=ARRAY_SIZE(a690_protect),.protect_slots=48U,
	.hwcg=a690_hwcg,.hwcg_count=ARRAY_SIZE(a690_hwcg),.gmu_cgc=0x20200U,
	.gbif=a690_gbif,.gbif_count=ARRAY_SIZE(a690_gbif),.bw_table=a690_bw,
	.ccu_cntl=0x40000000U,.iova_min=0x2000000U,.iova_max=UINT64_MAX,
	.firmware={[ADRENO_FW_GMU]="a660_gmu.bin",[ADRENO_FW_SQE]="a660_sqe.fw",
		[ADRENO_FW_ZAP]="a690_zap.mdt"},
	.backend=&adreno_gen6_block_backend,.binding=&binding,.block=&block,
};
INITDATA(adreno_a690,INITDATA_ADRENO_GPU,&info);
