/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<arch/arm64/emulated-pmu.h>
#include<arch/arm64/virt-cpu.h>
#include<errno.h>
#include<string.h>

bool arm64_emulated_pmu_decode(uint16_t encoding,arm64_emulated_pmu_register*reg){
	switch(encoding){
		case ARM64_CPU_SYSREG(3,3,9,12,0):*reg=ARM64_EMULATED_PMCR;return true;
		case ARM64_CPU_SYSREG(3,3,9,13,0):*reg=ARM64_EMULATED_PMCCNTR;return true;
		case ARM64_CPU_SYSREG(3,3,9,12,1):*reg=ARM64_EMULATED_PMCNTENSET;return true;
		case ARM64_CPU_SYSREG(3,3,9,12,2):*reg=ARM64_EMULATED_PMCNTENCLR;return true;
		case ARM64_CPU_SYSREG(3,3,14,15,7):*reg=ARM64_EMULATED_PMCCFILTR;return true;
		case ARM64_CPU_SYSREG(3,3,9,12,3):*reg=ARM64_EMULATED_PMOVSCLR;return true;
		case ARM64_CPU_SYSREG(3,3,9,14,3):*reg=ARM64_EMULATED_PMOVSSET;return true;
		case ARM64_CPU_SYSREG(3,0,9,14,1):*reg=ARM64_EMULATED_PMINTENSET;return true;
		case ARM64_CPU_SYSREG(3,0,9,14,2):*reg=ARM64_EMULATED_PMINTENCLR;return true;
		case ARM64_CPU_SYSREG(3,3,9,14,0):*reg=ARM64_EMULATED_PMUSERENR;return true;
		case ARM64_CPU_SYSREG(3,3,9,12,6):*reg=ARM64_EMULATED_PMCEID0;return true;
		case ARM64_CPU_SYSREG(3,3,9,12,7):*reg=ARM64_EMULATED_PMCEID1;return true;
		case ARM64_CPU_SYSREG(3,3,9,12,5):*reg=ARM64_EMULATED_PMSELR;return true;
		case ARM64_CPU_SYSREG(3,3,9,13,1):*reg=ARM64_EMULATED_PMXEVTYPER;return true;
		default:return false;
	}
}

int arm64_emulated_pmu_init(
	arm64_emulated_pmu*pmu,uint64_t now,uint32_t source_hz,uint32_t cycle_hz
){
	if(!pmu||!source_hz||!cycle_hz)return EINVAL;
	memset(pmu,0,sizeof(*pmu));
	pmu->source_hz=source_hz;
	pmu->cycle_hz=cycle_hz;
	pmu->last_tick=now;
	pmu->control=ARM64_EMULATED_PMCR_LONG_CYCLE;
	pmu->level=ARM64_EMULATED_PMU_EL1;
	pmu->initialized=true;
	return 0;
}

static void advance(arm64_emulated_pmu*pmu,uint64_t now){
	uint64_t elapsed=now-pmu->last_tick;
	pmu->last_tick=now;
	uint64_t seconds=elapsed/pmu->source_hz,part=elapsed%pmu->source_hz;
	/* Both frequencies are architectural32-bit values. This product plus the
	 * remainder fits64 bits even at their maximum values; whole seconds are
	 * checked separately so long samples retain correct sticky overflow. */
	uint64_t numerator=part*pmu->cycle_hz+pmu->fraction;
	uint64_t remainder=numerator/pmu->source_hz;
	pmu->fraction=numerator%pmu->source_hz;
	bool enabled=(pmu->control&ARM64_EMULATED_PMCR_ENABLE)&&(pmu->enabled&ARM64_EMULATED_PMU_CYCLE_MASK);
	uint64_t excluded=pmu->level==ARM64_EMULATED_PMU_EL1?ARM64_EMULATED_PMCCFILTR_EL1:ARM64_EMULATED_PMCCFILTR_EL0;
	if(!enabled||(pmu->filter&excluded))return;
	bool overflow=seconds>(UINT64_MAX-remainder)/pmu->cycle_hz;
	uint64_t cycles=seconds*pmu->cycle_hz+remainder;
	if(cycles>UINT64_MAX-pmu->cycle_count)overflow=true;
	pmu->cycle_count+=cycles;
	if(overflow)pmu->overflow|=ARM64_EMULATED_PMU_CYCLE_MASK;
}

int arm64_emulated_pmu_set_level(arm64_emulated_pmu*pmu,uint64_t now,arm64_emulated_pmu_level level){
	if(!pmu||!pmu->initialized||(unsigned)level>ARM64_EMULATED_PMU_EL1)return EINVAL;
	advance(pmu,now);
	pmu->level=level;
	return 0;
}

int arm64_emulated_pmu_read(
	arm64_emulated_pmu*pmu,arm64_emulated_pmu_register reg,uint64_t now,uint64_t*value
){
	if(!pmu||!pmu->initialized||!value||(unsigned)reg>=ARM64_EMULATED_PMU_REGISTER_COUNT)return EINVAL;
	if(reg==ARM64_EMULATED_PMXEVTYPER&&pmu->selected!=31)return ENOTSUP;
	advance(pmu,now);
	switch(reg){
		case ARM64_EMULATED_PMCR:*value=pmu->control;break;
		case ARM64_EMULATED_PMCCNTR:*value=pmu->cycle_count;break;
		case ARM64_EMULATED_PMCNTENSET:case ARM64_EMULATED_PMCNTENCLR:*value=pmu->enabled;break;
		case ARM64_EMULATED_PMCCFILTR:case ARM64_EMULATED_PMXEVTYPER:*value=pmu->filter;break;
		case ARM64_EMULATED_PMOVSSET:case ARM64_EMULATED_PMOVSCLR:*value=pmu->overflow;break;
		case ARM64_EMULATED_PMUSERENR:*value=pmu->user_access;break;
		case ARM64_EMULATED_PMSELR:*value=pmu->selected;break;
		case ARM64_EMULATED_PMINTENSET:case ARM64_EMULATED_PMINTENCLR:
		case ARM64_EMULATED_PMCEID0:case ARM64_EMULATED_PMCEID1:*value=0;break;
		default:return EINVAL;
	}
	return 0;
}

int arm64_emulated_pmu_write(
	arm64_emulated_pmu*pmu,arm64_emulated_pmu_register reg,uint64_t now,uint64_t value
){
	if(!pmu||!pmu->initialized||(unsigned)reg>=ARM64_EMULATED_PMU_REGISTER_COUNT)return EINVAL;
	if(reg==ARM64_EMULATED_PMCEID0||reg==ARM64_EMULATED_PMCEID1)return EACCES;
	if(reg==ARM64_EMULATED_PMINTENSET&&(value&ARM64_EMULATED_PMU_CYCLE_MASK))return ENOTSUP;
	if(reg==ARM64_EMULATED_PMXEVTYPER&&pmu->selected!=31)return ENOTSUP;
	advance(pmu,now);
	switch(reg){
		case ARM64_EMULATED_PMCR:
			if(value&ARM64_EMULATED_PMCR_RESET_CYCLE)pmu->cycle_count=0;
			pmu->control=(value&ARM64_EMULATED_PMCR_ENABLE)|ARM64_EMULATED_PMCR_LONG_CYCLE;
			break;
		case ARM64_EMULATED_PMCCNTR:pmu->cycle_count=value;break;
		case ARM64_EMULATED_PMCNTENSET:pmu->enabled|=value&ARM64_EMULATED_PMU_CYCLE_MASK;break;
		case ARM64_EMULATED_PMCNTENCLR:pmu->enabled&=~(value&ARM64_EMULATED_PMU_CYCLE_MASK);break;
		case ARM64_EMULATED_PMOVSSET:pmu->overflow|=value&ARM64_EMULATED_PMU_CYCLE_MASK;break;
		case ARM64_EMULATED_PMOVSCLR:pmu->overflow&=~(value&ARM64_EMULATED_PMU_CYCLE_MASK);break;
		case ARM64_EMULATED_PMCCFILTR:case ARM64_EMULATED_PMXEVTYPER:
			pmu->filter=value&(ARM64_EMULATED_PMCCFILTR_EL0|ARM64_EMULATED_PMCCFILTR_EL1);
			break;
		case ARM64_EMULATED_PMUSERENR:pmu->user_access=(uint32_t)(value&15U);break;
		case ARM64_EMULATED_PMSELR:pmu->selected=(unsigned)(value&31U);break;
		case ARM64_EMULATED_PMINTENSET:case ARM64_EMULATED_PMINTENCLR:break;
		default:return EINVAL;
	}
	return 0;
}
