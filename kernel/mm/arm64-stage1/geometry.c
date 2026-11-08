/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"stage1-private.h"

int stage1_fault(arm64_stage1_translation*translation,arm64_stage1_fault_class fault,unsigned level,bool walk){
	translation->fault_status=(uint8_t)(fault+level);
	translation->level=(uint8_t)level;
	translation->table_walk_fault=walk;
	translation->span=0;
	return EFAULT;
}

static bool granule(uint64_t tcr,bool upper,unsigned*shift,unsigned*bits){
	unsigned value=(unsigned)((tcr>>(upper?30U:14U))&3U);
	if(upper){
		if(value==1)*shift=14,*bits=11;
		else if(value==2)*shift=12,*bits=9;
		else if(value==3)*shift=16,*bits=13;
		else return false;
	}else{
		if(value==0)*shift=12,*bits=9;
		else if(value==1)*shift=16,*bits=13;
		else if(value==2)*shift=14,*bits=11;
		else return false;
	}
	return true;
}

int stage1_geometry_prepare(
	const arm64_stage1_state*state,uint64_t address,arm64_stage1_access access,
	stage1_geometry*geometry,arm64_stage1_translation*translation
){
	static const unsigned physical_bits[]={32,36,40,42,44,48};
	uint64_t tcr=state->registers[ARM64_STAGE1_TCR];
	bool el2=state->regime==ARM64_STAGE1_REGIME_EL2;
	unsigned low_bits=64U-(unsigned)(tcr&63U),high_bits=64U-(unsigned)((tcr>>16)&63U);
	uint64_t low=address,high=address;
	bool instruction=(access&ARM64_STAGE1_EXECUTE)!=0,upper;
	uint64_t tbi=el2?ARM64_STAGE1_TCR_EL2_TBI:ARM64_STAGE1_TCR_TBI0;
	uint64_t tbid=el2?ARM64_STAGE1_TCR_EL2_TBID:ARM64_STAGE1_TCR_TBID0;
	if((tcr&tbi)&&(!instruction||!(tcr&tbid)))low&=UINT64_C(0x00ffffffffffffff);
	if(!el2&&(tcr&ARM64_STAGE1_TCR_TBI1)&&(!instruction||!(tcr&ARM64_STAGE1_TCR_TBID1)))high|=UINT64_C(0xff00000000000000);
	if(low_bits>=25&&low_bits<=48&&low<(UINT64_C(1)<<low_bits))upper=false,address=low;
	else if(!el2&&high_bits>=25&&high_bits<=48&&high>=UINT64_MAX-((UINT64_C(1)<<high_bits)-1))upper=true,address=high;
	else return stage1_fault(translation,ARM64_STAGE1_ADDRESS_SIZE,0,false);
	uint64_t epd=el2?ARM64_STAGE1_TCR_EPD0:
		(upper?ARM64_STAGE1_TCR_EPD1:ARM64_STAGE1_TCR_EPD0);
	if(tcr&epd)
		return stage1_fault(translation,ARM64_STAGE1_TRANSLATION,0,false);
	unsigned width=upper?high_bits:low_bits;
	if(!granule(tcr,upper,&geometry->page_shift,&geometry->index_bits))return ENOTSUP;
	if(geometry->page_shift==14&&width>47)return ENOTSUP;
	unsigned levels=(width-geometry->page_shift+geometry->index_bits-1)/geometry->index_bits;
	if(!levels||levels>4)return ENOTSUP;
	unsigned ips=(unsigned)((tcr>>(el2?ARM64_STAGE1_TCR_EL2_PS_SHIFT:32U))&7U);
	uint64_t ds=el2?ARM64_STAGE1_TCR_EL2_DS:ARM64_STAGE1_TCR_DS;
	if(ips>=sizeof(physical_bits)/sizeof(*physical_bits)||(tcr&ds))return ENOTSUP;
	geometry->pa_mask=(UINT64_C(1)<<physical_bits[ips])-1;
	geometry->first_level=4U-levels;
	geometry->root_bits=width-geometry->page_shift-geometry->index_bits*(levels-1U);
	uint64_t ttbr=state->registers[upper?ARM64_STAGE1_TTBR1:ARM64_STAGE1_TTBR0];
	uint64_t table=ttbr&ARM64_STAGE1_PA_MASK&~UINT64_C(1);
	if(table&~geometry->pa_mask)return stage1_fault(translation,ARM64_STAGE1_ADDRESS_SIZE,geometry->first_level,false);
	uint64_t alignment=UINT64_C(8)<<geometry->root_bits;
	geometry->table=table&~(alignment-1);
	geometry->address=address;
	geometry->upper=upper;
	uint64_t hpd=el2?ARM64_STAGE1_TCR_EL2_HPD:(upper?ARM64_STAGE1_TCR_HPD1:ARM64_STAGE1_TCR_HPD0);
	geometry->hierarchical_disabled=!!(tcr&hpd);
	return 0;
}
