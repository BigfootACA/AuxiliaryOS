/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"stage1-private.h"

#define NV_TCR_LOWER_FIELDS UINT64_C(0xff3f)
#define NV_TCR_PHYSICAL_SIZE (UINT64_C(7)<<ARM64_STAGE1_TCR_EL2_PS_SHIFT)
#define NV_TCR_UPPER_DISABLED (ARM64_STAGE1_TCR_EPD1|(UINT64_C(16)<<16)|(UINT64_C(2)<<30))
#define NV_SCTLR_COMMON (ARM64_STAGE1_SCTLR_M|ARM64_STAGE1_SCTLR_A|ARM64_STAGE1_SCTLR_C| \
	ARM64_STAGE1_SCTLR_SA|ARM64_STAGE1_SCTLR_I|ARM64_STAGE1_SCTLR_WXN)

int arm64_stage1_export_nv(const arm64_stage1_state*state,arm64_stage1_nv_registers*registers){
	if(!state||!registers||state->regime!=ARM64_STAGE1_REGIME_EL2)return EINVAL;
	uint64_t tcr=state->registers[ARM64_STAGE1_TCR],sctlr=state->registers[ARM64_STAGE1_SCTLR];
	uint64_t supported=NV_TCR_LOWER_FIELDS|NV_TCR_PHYSICAL_SIZE|ARM64_STAGE1_TCR_EL2_RES1|
		ARM64_STAGE1_TCR_EL2_TBI|ARM64_STAGE1_TCR_EL2_HPD|ARM64_STAGE1_TCR_EL2_TBID;
	/* HA/HD, LPA2, MTE and hardware-use descriptor extensions require a
	 * matching native implementation. Never discard an enabled semantic. */
	if((tcr&~supported)||(sctlr&~(NV_SCTLR_COMMON|ARM64_STAGE1_SCTLR_EL2_RES1)))return ENOTSUP;
	arm64_stage1_state checked={.regime=ARM64_STAGE1_REGIME_EL2};
	int error=arm64_stage1_register_write(&checked,ARM64_STAGE1_TCR,tcr);
	if(error)return error;
	arm64_stage1_nv_registers result={
		.sctlr=(sctlr&NV_SCTLR_COMMON)|ARM64_STAGE1_SCTLR_RES1|ARM64_STAGE1_SCTLR_NO_AA32_EL0_RES1,
		.ttbr0=state->registers[ARM64_STAGE1_TTBR0]&(ARM64_STAGE1_PA_MASK|UINT64_C(1)),
		.ttbr1=0,
		.tcr=(tcr&NV_TCR_LOWER_FIELDS)|NV_TCR_UPPER_DISABLED|((tcr&NV_TCR_PHYSICAL_SIZE)<<16),
		.mair=state->registers[ARM64_STAGE1_MAIR],
	};
	if(tcr&ARM64_STAGE1_TCR_EL2_TBI)result.tcr|=ARM64_STAGE1_TCR_TBI0;
	if(tcr&ARM64_STAGE1_TCR_EL2_HPD)result.tcr|=ARM64_STAGE1_TCR_HPD0;
	if(tcr&ARM64_STAGE1_TCR_EL2_TBID)result.tcr|=ARM64_STAGE1_TCR_TBID0;
	*registers=result;
	return 0;
}
