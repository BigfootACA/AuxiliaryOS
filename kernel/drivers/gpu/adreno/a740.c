/* SPDX-License-Identifier: GPL-2.0-only */
#include"exec.h"

static const adreno_binding_info binding={
	.gmu="qcom,adreno-gmu-740.1",.downstream_gmu="qcom,gen7-gmu",
	.downstream_gpu="qcom,adreno-gpu-gen7-2-1",
	.gpu_size=0x40000U,.gmu_size=0x35000U,.rscc_size=0x2500U,
	.separate_rscc=true,.downstream_rscc=true,.pdc=true,.pdc_in_aop=true,
};
static const adreno_block_layout block={
	.retention=0x27839U,.chipid=0x1f9cfU,.log=0x1f9cdU,
	.fence=BIT(31)|(0x32U<<18)|0x8a0U,.sequence=0x154U,.hidden=0x80000021U,
	.tcs_offset=4U,.tcs_count=10U,
};
static const adreno_reg init[]={
	{0x16U,0U},{0x11U,0x2120212U},{0x50bU,UINT32_MAX},
	{0xe3aU,0x10240e0U},{0xe17U,BIT(23)},{0xe19U,0x81U},
	{0xe3cU,0x6690eU},{0x98dU,1U},{0x500U,1U},{0x8d0U,0U},
	{0x1fU,BIT(30)|0xcfffffU},{0x844U,0x6fU},{0xad0U,15U},{0xb31U,15U},
	{0x8e28U,BIT(11)},{0x84fU,BIT(0)|BIT(1)|BIT(3)},
	{0x8e08U,0x816U},{0xb604U,6U},{0xae02U,0x26U},{0xe01U,0x600000U},
	{0x534U,1U},
};
static const adreno_reg gbif[]={
	{0x3c03U,0x71620U},{0x3c04U,0x71620U},
	{0x3c05U,0x71620U},{0x3c06U,0x71620U},
};
#define RO(r,n) (((n)<<18)|(r))
#define NO(r,n) (BIT(31)|RO(r,n))
static const uint32_t protect[]={
	RO(0U,0x4ffU),RO(0x50bU,0x58U),NO(0x50eU,0U),NO(0x510U,0U),
	NO(0x534U,0U),RO(0x5fbU,0x9dU),NO(0x699U,0x1e9U),NO(0x8a0U,8U),
	NO(0x8abU,0x24U),NO(0x8deU,1U),RO(0x8e7U,0x14bU),NO(0x900U,0x4dU),
	NO(0x98dU,0xb2U),NO(0xa41U,0x1beU),NO(0xdf0U,1U),NO(0xe01U,0U),
	NO(0xe07U,8U),NO(0x3c00U,0xc3U),RO(0x3cc4U,0x1fffU),NO(0x8630U,0x1cfU),
	NO(0x8e00U,0U),NO(0x8e08U,0U),NO(0x8e50U,0x1fU),NO(0x8e80U,0x280U),
	NO(0x9624U,0x1dbU),NO(0x9e40U,0U),NO(0x9e64U,0xdU),NO(0x9e78U,0x187U),
	NO(0xa630U,0x1cfU),NO(0xae02U,0U),NO(0xae50U,0xfU),NO(0xae66U,3U),
	NO(0xae6fU,3U),NO(0xb604U,3U),NO(0xec00U,0xfffU),RO(0xfc00U,0x1fffU),
	NO(0x18400U,0x53U),RO(0x18454U,4U),NO(0x18459U,0x1fffU),NO(0x1a459U,0x1fffU),
	NO(0x1c459U,0x1fffU),NO(0x1f400U,0x443U),RO(0x1f844U,0x7bU),
	NO(0x1f860U,0U),NO(0x1f878U,0x2aU),0U,0U,NO(0x1f8c0U,0U),
};
static const adreno_info a740={
	.compatible="qcom,adreno-43050a01",.chipid=0x43050a01U,.gmu_chipid=0x07020100U,
	.family=ADRENO_7XX_GEN2,.gmu=ADRENO_GMU_BLOCK,.hfi_version=2U,
	.apriv=true,.gmem=0x300000U,.gmem_base=0x1000000U,
	.highest_bank_bit=16U,.ubwc_version=4U,
	.init=init,.init_count=ARRAY_SIZE(init),
	.protect=protect,.protect_count=ARRAY_SIZE(protect),.protect_slots=48U,
	.gbif=gbif,.gbif_count=ARRAY_SIZE(gbif),.gmu_cgc=0x20202U,
	.iova_min=0x2000000U,.iova_max=UINT64_MAX,
	.firmware={[ADRENO_FW_GMU]="gmu_gen70200.bin",[ADRENO_FW_SQE]="a740_sqe.fw",
		[ADRENO_FW_ZAP]="a740_zap.mdt"},
	.backend=&adreno_gen7_backend,.binding=&binding,.block=&block,
};
INITDATA(adreno_a740,INITDATA_ADRENO_GPU,&a740);
