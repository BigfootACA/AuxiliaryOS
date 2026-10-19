/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "stage1-nv-test"
#include<kernel/mm/arm64-stage1.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<errno.h>
#include<string.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
}

static arm64_stage1_state fixture(void){
	arm64_stage1_state state={.regime=ARM64_STAGE1_REGIME_EL2,.generation=17};
	state.registers[ARM64_STAGE1_SCTLR]=ARM64_STAGE1_SCTLR_EL2_RES1|ARM64_STAGE1_SCTLR_M|
		ARM64_STAGE1_SCTLR_A|ARM64_STAGE1_SCTLR_C|ARM64_STAGE1_SCTLR_SA|ARM64_STAGE1_SCTLR_I|ARM64_STAGE1_SCTLR_WXN;
	state.registers[ARM64_STAGE1_TCR]=ARM64_STAGE1_TCR_EL2_RES1|16|UINT64_C(0x3500)|(UINT64_C(5)<<16);
	state.registers[ARM64_STAGE1_TTBR0]=UINT64_C(0x1234567000);
	state.registers[ARM64_STAGE1_MAIR]=UINT64_C(0x44332211ff008800);
	return state;
}

static void conversion_tests(void){
	const unsigned granules[]={0,2,1};
	for(unsigned index=0;index<ARRAY_SIZE(granules);index++)for(unsigned options=0;options<8;options++){
		arm64_stage1_state state=fixture();
		state.registers[ARM64_STAGE1_TCR]|=(uint64_t)granules[index]<<14;
		if(granules[index]==2)state.registers[ARM64_STAGE1_TCR]++;
		if(options&1)state.registers[ARM64_STAGE1_TCR]|=ARM64_STAGE1_TCR_EL2_TBI;
		if(options&2)state.registers[ARM64_STAGE1_TCR]|=ARM64_STAGE1_TCR_EL2_HPD;
		if(options&4)state.registers[ARM64_STAGE1_TCR]|=ARM64_STAGE1_TCR_EL2_TBID;
		arm64_stage1_state original=state;
		arm64_stage1_nv_registers actual={0};
		check(!arm64_stage1_export_nv(&state,&actual),"export ordinary EL2 controls for every granule and tag/hierarchy combination");
		uint64_t expected=(state.registers[ARM64_STAGE1_TCR]&UINT64_C(0xff3f))|(UINT64_C(16)<<16)|
			ARM64_STAGE1_TCR_EPD1|(UINT64_C(2)<<30)|(UINT64_C(5)<<32);
		if(options&1)expected|=ARM64_STAGE1_TCR_TBI0;
		if(options&2)expected|=ARM64_STAGE1_TCR_HPD0;
		if(options&4)expected|=ARM64_STAGE1_TCR_TBID0;
		check(actual.tcr==expected&&!actual.ttbr1,"map PS/TBI/HPD/TBID and disable the unused physical upper range");
		check(
			actual.sctlr==(ARM64_STAGE1_SCTLR_RES1|ARM64_STAGE1_SCTLR_NO_AA32_EL0_RES1|UINT64_C(0x8100f))&&
			actual.ttbr0==state.registers[ARM64_STAGE1_TTBR0]&&actual.mair==state.registers[ARM64_STAGE1_MAIR],
			"preserve MMU/cache/alignment/WXN controls, physical root and memory attributes"
		);
		check(!memcmp(&state,&original,sizeof(state)),"native conversion never rewrites canonical registers or generation");
	}
	arm64_stage1_state state=fixture();
	state.registers[ARM64_STAGE1_SCTLR]=ARM64_STAGE1_SCTLR_EL2_RES1;
	state.registers[ARM64_STAGE1_TTBR0]|=UINT64_C(0xabcd)<<48;
	arm64_stage1_nv_registers actual={0};
	check(!arm64_stage1_export_nv(&state,&actual),"export MMU-off and cache-off state");
	check(
		!(actual.sctlr&(ARM64_STAGE1_SCTLR_M|ARM64_STAGE1_SCTLR_C|ARM64_STAGE1_SCTLR_I))&&actual.ttbr0==UINT64_C(0x1234567000),
		"retain disabled controls and discard ordinary EL2 TTBR reserved ASID bits"
	);
}

static void rejection_tests(void){
	const struct{
		arm64_stage1_register reg;
		uint64_t bit;
	}unsupported[]={
		{ARM64_STAGE1_TCR,ARM64_STAGE1_TCR_EL2_HA},
		{ARM64_STAGE1_TCR,ARM64_STAGE1_TCR_EL2_HD},
		{ARM64_STAGE1_TCR,ARM64_STAGE1_TCR_EL2_DS},
		{ARM64_STAGE1_TCR,UINT64_C(1)<<25},
		{ARM64_STAGE1_TCR,UINT64_C(1)<<30},
		{ARM64_STAGE1_SCTLR,UINT64_C(1)<<25},
		{ARM64_STAGE1_SCTLR,UINT64_C(1)<<43},
		{ARM64_STAGE1_SCTLR,UINT64_C(1)<<31},
	};
	arm64_stage1_nv_registers sentinel;
	memset(&sentinel,0xa5,sizeof(sentinel));
	for(unsigned index=0;index<ARRAY_SIZE(unsupported);index++){
		arm64_stage1_state state=fixture();
		state.registers[unsupported[index].reg]|=unsupported[index].bit;
		arm64_stage1_nv_registers actual=sentinel;
		check(arm64_stage1_export_nv(&state,&actual)==ENOTSUP,"reject enabled controls without a native semantic mapping");
		check(!memcmp(&actual,&sentinel,sizeof(actual)),"failed conversion preserves the complete destination");
	}
	const uint64_t invalid[]={0,15,40,16|(UINT64_C(3)<<14),16|(UINT64_C(6)<<16),16|(UINT64_C(2)<<14)};
	for(unsigned index=0;index<ARRAY_SIZE(invalid);index++){
		arm64_stage1_state state=fixture();
		state.registers[ARM64_STAGE1_TCR]=invalid[index];
		arm64_stage1_nv_registers actual=sentinel;
		check(arm64_stage1_export_nv(&state,&actual)==ENOTSUP&&!memcmp(&actual,&sentinel,sizeof(actual)),"reject unsupported geometry transactionally");
	}
	arm64_stage1_state state=fixture();
	arm64_stage1_nv_registers actual=sentinel;
	state.regime=ARM64_STAGE1_REGIME_EL1_EL0;
	check(arm64_stage1_export_nv(&state,&actual)==EINVAL&&!memcmp(&actual,&sentinel,sizeof(actual)),"never mistake an EL1 register bank for ordinary EL2");
	check(arm64_stage1_export_nv(NULL,&actual)==EINVAL&&arm64_stage1_export_nv(&state,NULL)==EINVAL,"validate both conversion pointers");
}

static int stage1_nv_selftest(void){
	passed=failed=0;
	conversion_tests();
	rejection_tests();
	log_info("ARM64 Stage1 NV registers self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(stage1_nv,"arm64-stage1-nv","ordinary EL2 effective native controls",stage1_nv_selftest,0);
