/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"stage1-private.h"

void arm64_stage1_init(arm64_stage1_state*state){
	if(!state)return;
	memset(state,0,sizeof(*state));
	state->generation=1;
}

void arm64_stage1_invalidate(arm64_stage1_state*state){
	if(state&&++state->generation==0)state->generation=1;
}

int arm64_stage1_register_read(const arm64_stage1_state*state,arm64_stage1_register reg,uint64_t*value){
	if(!state||!value||(unsigned)reg>=ARM64_STAGE1_REGISTER_COUNT)return EINVAL;
	if((unsigned)state->regime>ARM64_STAGE1_REGIME_EL2)return EINVAL;
	if(state->regime==ARM64_STAGE1_REGIME_EL2&&reg==ARM64_STAGE1_TTBR1)return EINVAL;
	*value=state->registers[reg];
	return 0;
}

int arm64_stage1_register_write(arm64_stage1_state*state,arm64_stage1_register reg,uint64_t value){
	if(!state||(unsigned)reg>=ARM64_STAGE1_REGISTER_COUNT)return EINVAL;
	if((unsigned)state->regime>ARM64_STAGE1_REGIME_EL2)return EINVAL;
	bool el2=state->regime==ARM64_STAGE1_REGIME_EL2;
	if(el2&&reg==ARM64_STAGE1_TTBR1)return EINVAL;
	/* The implemented descriptor format is VMSAv8-64 with at most48-bit PA.
	 * HA/HD need atomic descriptor updates; LPA2 needs a different OA encoding. */
	if(reg==ARM64_STAGE1_TCR&&el2){
		uint64_t unsupported=ARM64_STAGE1_TCR_EL2_HA|ARM64_STAGE1_TCR_EL2_HD|ARM64_STAGE1_TCR_EL2_DS;
		if((value&unsupported)||((value>>ARM64_STAGE1_TCR_EL2_PS_SHIFT)&7U)>5U)return ENOTSUP;
		unsigned lower=(unsigned)(value&63U),granule=(unsigned)((value>>14)&3U);
		if(lower<16||lower>39||granule==3U||(granule==2U&&lower<17))return ENOTSUP;
	}else if(reg==ARM64_STAGE1_TCR){
		uint64_t unsupported=ARM64_STAGE1_TCR_HA|ARM64_STAGE1_TCR_HD|ARM64_STAGE1_TCR_DS;
		if((value&unsupported)||((value>>32)&7U)>5U)return ENOTSUP;
		unsigned lower=(unsigned)(value&63U),upper=(unsigned)((value>>16)&63U);
		if(!(value&ARM64_STAGE1_TCR_EPD0)&&(lower<16||lower>39||((value>>14)&3U)==3U))return ENOTSUP;
		if(!(value&ARM64_STAGE1_TCR_EPD1)&&(upper<16||upper>39||!((value>>30)&3U)))return ENOTSUP;
		if(!(value&ARM64_STAGE1_TCR_EPD0)&&((value>>14)&3U)==2U&&lower<17)return ENOTSUP;
		if(!(value&ARM64_STAGE1_TCR_EPD1)&&((value>>30)&3U)==1U&&upper<17)return ENOTSUP;
	}
	uint64_t endian=UINT64_C(1)<<25;
	if(!el2)endian|=UINT64_C(1)<<24;
	if(reg==ARM64_STAGE1_SCTLR&&(value&endian))return ENOTSUP;
	if(state->registers[reg]==value)return 0;
	state->registers[reg]=value;
	if(reg!=ARM64_STAGE1_PAR)arm64_stage1_invalidate(state);
	return 0;
}
