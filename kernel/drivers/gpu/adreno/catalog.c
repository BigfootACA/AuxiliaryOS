/* SPDX-License-Identifier: GPL-2.0-only */
#include"exec.h"
#include"a6xx-data.h"
extern const adreno_backend adreno_gen6_backend;

static const adreno_binding_info gen6_binding={
	.gmu="qcom,adreno-gmu",.downstream_gmu="qcom,gmu",
	.legacy_gmu="qcom,gpu-gmu",.legacy_pdc_offset=0x80000U,.legacy_pdc_seq_offset=0x280000U,
	.gpu_size=0x40000U,.gmu_size=0x30000U,.rscc_offset=0x23000U,.pdc=true,
};

static const adreno_binding_info gen8_binding={
	.gmu="qcom,adreno-gmu-830.1",.downstream_gmu="qcom,gen8-gmu",
	.gpu_size=0x40000U,.gmu_size=0x68000U,.rscc_offset=0x19000U,.downstream_rscc=true,
};
static const adreno_info catalog[]={
	{
		.chipid=0x06030001U,.gmu_chipid=0x06030100U,
		.family=ADRENO_6XX_GEN1,.gmu=ADRENO_GMU_LEGACY,.hfi_version=1U,.zap_resume=true,
		.gmem=0x100000U,.highest_bank_bit=15U,
		.init=a630_init,.init_count=ARRAY_SIZE(a630_init),
		.protect=a630_protect,.protect_count=ARRAY_SIZE(a630_protect),
		.ccu_cntl=0x10000000U,.blit_eco=BIT(24),
		.iova_min=0x2000000U,.iova_max=UINT32_MAX,
		.legacy_gx=&a630_gx_opp,.legacy_cx=&a630_cx_opp,
		.firmware={[ADRENO_FW_GMU]="a630_gmu.bin",[ADRENO_FW_SQE]="a630_sqe.fw",
			[ADRENO_FW_ZAP]="a630_zap.mdt"},
		.backend=&adreno_gen6_backend,.binding=&gen6_binding,
	},
	{
		.chipid=0x06030002U,.gmu_chipid=0x06030200U,
		.family=ADRENO_6XX_GEN1,.gmu=ADRENO_GMU_LEGACY,.hfi_version=1U,.zap_resume=true,
		.gmem=0x100000U,.highest_bank_bit=15U,
		.init=a630_init,.init_count=ARRAY_SIZE(a630_init),
		.protect=a630_protect,.protect_count=ARRAY_SIZE(a630_protect),
		.ccu_cntl=0x10000000U,.blit_eco=BIT(24),
		.iova_min=0x2000000U,.iova_max=UINT32_MAX,
		.legacy_gx=&a630_gx_opp,.legacy_cx=&a630_cx_opp,
		.firmware={[ADRENO_FW_GMU]="a630_gmu.bin",[ADRENO_FW_SQE]="a630_sqe.fw",
			[ADRENO_FW_ZAP]="a630_zap.mdt"},
		.backend=&adreno_gen6_backend,.binding=&gen6_binding,
	},
	{
		.chipid=0x44050001U,.gmu_chipid=0x8000100U,
		.family=ADRENO_8XX_GEN1,.gmu=ADRENO_GMU_BLOCK,.hfi_version=2U,
		.iova_min=UINT64_C(0x100000000),.iova_max=UINT64_MAX,
		.firmware={
			[ADRENO_FW_GMU]="gen80000_gmu.bin",
			[ADRENO_FW_SQE]="gen80000_sqe.fw",
			[ADRENO_FW_AQE]="gen80000_aqe.fw",
		},
		.backend=&adreno_gen8_backend,
		.binding=&gen8_binding,
	},
};

const adreno_info*adreno_info_lookup(uint32_t chipid){
	for(unsigned i=0;i<ARRAY_SIZE(catalog);i++)
		if(catalog[i].chipid==chipid)return &catalog[i];
	return NULL;
}
