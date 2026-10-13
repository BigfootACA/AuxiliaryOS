/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/soc/iommu/arm-smmu/arm-smmu.h"
#include<kernel/tests/selftest.h>

static int arm_smmu_selftest(void){
	unsigned passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	check(
		smmu_context_mode_valid(SMMU_CBAR_TYPE_S1_TRANS_S2_BYPASS,0,true),
		"accept a direct context with advisory fields implemented as RAZ/WI"
	);
	check(
		smmu_context_mode_valid(SMMU_CBAR_TYPE_S1_TRANS_S2_BYPASS,SMMU_SCTLR_M,false),
		"accept a translated stage-1 context"
	);
	check(!smmu_context_mode_valid(0,0,true),"reject a context with the wrong CBAR translation type");
	check(
		!smmu_context_mode_valid(SMMU_CBAR_TYPE_S1_TRANS_S2_BYPASS,SMMU_SCTLR_M,true),
		"reject an enabled translation context for direct DMA"
	);
	check(
		!smmu_context_mode_valid(SMMU_CBAR_TYPE_S1_TRANS_S2_BYPASS,0,false),
		"reject a disabled translation context for translated DMA"
	);
	check(smmu_limit_iova_bits(48U,false)==48U,"retain a 48-bit IOVA width without the three-level quirk");
	check(smmu_limit_iova_bits(48U,true)==39U,"limit a downstream three-level SMMU to a 39-bit IOVA width");
	check(smmu_limit_iova_bits(36U,true)==36U,"retain a narrower hardware IOVA width in three-level mode");
	check(smmu_fault_status(0x400U)==0,"ignore implementation-defined non-fault FSR bits");
	check(
		smmu_fault_status(0x40000402U)==(SMMU_FSR_SS|SMMU_FSR_TF),
		"retain defined translation and stalled fault status bits"
	);
	log_info("=== ARM SMMU self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm_smmu,"arm-smmu","ARM SMMU context self test",arm_smmu_selftest,SELFTEST_DEFAULT);
