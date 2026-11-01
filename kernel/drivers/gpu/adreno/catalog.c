/* SPDX-License-Identifier: GPL-2.0-only */
#include"exec.h"
#include"a6xx-data.h"
#include"a690-data.h"
extern const adreno_backend adreno_gen6_backend;
extern const adreno_backend adreno_gen6_block_backend;

static const adreno_binding_info gen6_binding={
	.gmu="qcom,adreno-gmu",.downstream_gmu="qcom,gmu",
	.legacy_gmu="qcom,gpu-gmu",.legacy_pdc_offset=0x80000U,.legacy_pdc_seq_offset=0x280000U,
	.gpu_size=0x40000U,.gmu_size=0x30000U,.rscc_offset=0x23000U,.pdc=true,
};

static const adreno_binding_info gen6_block_binding={
	.gmu="qcom,adreno-gmu-690.0",.downstream_gmu="qcom,gmu",
	.gpu_size=0x40000U,.gmu_size=0x34000U,.rscc_size=0x1500U,
	.separate_rscc=true,.pdc=true,.pdc_in_aop=true,
};

static const adreno_binding_info gen8_binding={
	.gmu="qcom,adreno-gmu-830.1",.downstream_gmu="qcom,gen8-gmu",
	.gpu_size=0x40000U,.gmu_size=0x68000U,.rscc_offset=0x19000U,.downstream_rscc=true,
};
static const adreno_block_layout a690_block={
	.retention=0x1f9ccU,.chipid=0x1f982U,.log=0x1f900U,
	.fence=BIT(31)|(0xaU<<18)|0xa0U,.sequence=0x180U,.hidden=0x80000000U,
	.tcs_count=4U,
};
static const adreno_info catalog[]={
	{
		.compatible="qcom,adreno-630.1",.chipid=0x06030001U,.gmu_chipid=0x06030100U,
		.hwcg_data=&adreno_a630_hwcg_data,
		.family=ADRENO_6XX_GEN1,.gmu=ADRENO_GMU_LEGACY,.hfi_version=1U,.zap_resume=true,
		.gmem=0x100000U,.gmem_base=0x100000U,.highest_bank_bit=15U,.iova_reserved_low=0x1000000U,
		.init=a630_init,.init_count=ARRAY_SIZE(a630_init),
		.protect=a630_protect,.protect_count=ARRAY_SIZE(a630_protect),.protect_slots=32U,
		.ccu_cntl=0x10000000U,.blit_eco=BIT(24),
		.iova_min=0x2000000U,.iova_max=UINT32_MAX,
		.legacy_gx=&a630_gx_opp,.legacy_cx=&a630_cx_opp,
		.firmware={[ADRENO_FW_GMU]="a630_gmu.bin",[ADRENO_FW_SQE]="a630_sqe.fw",
			[ADRENO_FW_ZAP]="a630_zap.mdt"},
		.backend=&adreno_gen6_backend,.binding=&gen6_binding,
	},
	{
		.compatible="qcom,adreno-630.2",.chipid=0x06030002U,.gmu_chipid=0x06030200U,
		.hwcg_data=&adreno_a630_hwcg_data,
		.family=ADRENO_6XX_GEN1,.gmu=ADRENO_GMU_LEGACY,.hfi_version=1U,.zap_resume=true,
		.gmem=0x100000U,.gmem_base=0x100000U,.highest_bank_bit=15U,.iova_reserved_low=0x1000000U,
		.init=a630_init,.init_count=ARRAY_SIZE(a630_init),
		.protect=a630_protect,.protect_count=ARRAY_SIZE(a630_protect),.protect_slots=32U,
		.ccu_cntl=0x10000000U,.blit_eco=BIT(24),
		.iova_min=0x2000000U,.iova_max=UINT32_MAX,
		.legacy_gx=&a630_gx_opp,.legacy_cx=&a630_cx_opp,
		.firmware={[ADRENO_FW_GMU]="a630_gmu.bin",[ADRENO_FW_SQE]="a630_sqe.fw",
			[ADRENO_FW_ZAP]="a630_zap.mdt"},
		.backend=&adreno_gen6_backend,.binding=&gen6_binding,
	},
	{
		.compatible="qcom,adreno-690.0",.chipid=0x06090000U,.gmu_chipid=0x06090000U,
		.family=ADRENO_6XX_GEN4,.gmu=ADRENO_GMU_BLOCK,.hfi_version=2U,.apriv=true,
		.has_lpac=true,
		.gmem=0x400000U,.highest_bank_bit=16U,.ubwc_version=4U,
		.init=a690_init,.init_count=ARRAY_SIZE(a690_init),
		.protect=a690_protect,.protect_count=ARRAY_SIZE(a690_protect),.protect_slots=48U,
		.hwcg=a690_hwcg,.hwcg_count=ARRAY_SIZE(a690_hwcg),.gmu_cgc=0x20200U,
		.gbif=a690_gbif,.gbif_count=ARRAY_SIZE(a690_gbif),.bw_table=a690_bw,
		.ccu_cntl=0x40000000U,.iova_min=0x2000000U,.iova_max=UINT64_MAX,
		.firmware={[ADRENO_FW_GMU]="a660_gmu.bin",[ADRENO_FW_SQE]="a660_sqe.fw",
			[ADRENO_FW_ZAP]="a690_zap.mdt"},
		.backend=&adreno_gen6_block_backend,.binding=&gen6_block_binding,
		.block=&a690_block,
	},
	{
		.compatible="qcom,adreno-44050001",.chipid=0x44050001U,.gmu_chipid=0x8000100U,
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
	FOREACH_INITDATA(INITDATA_ADRENO_GPU,item){
		const adreno_info*info=item.data->value;
		if(info->chipid==chipid)return info;
	}
	for(unsigned i=0;i<ARRAY_SIZE(catalog);i++)
		if(catalog[i].chipid==chipid)return &catalog[i];
	return NULL;
}
const adreno_info*adreno_info_match(const char*compatible){
	if(!compatible)return NULL;
	FOREACH_INITDATA(INITDATA_ADRENO_GPU,item){
		const adreno_info*info=item.data->value;
		if(!strcmp(info->compatible,compatible))return info;
	}
	for(unsigned i=0;i<ARRAY_SIZE(catalog);i++)
		if(!strcmp(catalog[i].compatible,compatible))return &catalog[i];
	return NULL;
}
