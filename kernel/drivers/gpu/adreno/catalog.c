/* SPDX-License-Identifier: GPL-2.0-only */
#include"exec.h"

static const adreno_info catalog[]={
	{
		.chipid=0x44050001U,.gmu_chipid=0x8000100U,
		.family=ADRENO_8XX_GEN1,.gmu=ADRENO_GMU_BLOCK,.hfi_version=2U,
		.firmware={
			[ADRENO_FW_GMU]="gen80000_gmu.bin",
			[ADRENO_FW_SQE]="gen80000_sqe.fw",
			[ADRENO_FW_AQE]="gen80000_aqe.fw",
		},
		.backend=&adreno_gen8_backend,
	},
};

const adreno_info*adreno_info_lookup(uint32_t chipid){
	for(unsigned i=0;i<ARRAY_SIZE(catalog);i++)
		if(catalog[i].chipid==chipid)return &catalog[i];
	return NULL;
}
