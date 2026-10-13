/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <defines.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <kernel/perf/pmu.h>
#include <kernel/task/task.h>
#include <kernel/soc/cpu.h>
#include "armv8-pmu.h"

typedef struct arm_pmu_cpu_state{
	unsigned counters;
	unsigned cycle_width;
	uint64_t supported_events;
	bool ready;
}arm_pmu_cpu_state;

static arm_pmu_cpu_state arm_pmu_cpu[PAGE_SIZE/sizeof(cpu*)];

static arm_pmu_cpu_state*arm_pmu_current_state(void){
	cpu*c=cpu_get_current();
	if(!c||c->index>=ARRAYLEN(arm_pmu_cpu))return NULL;
	return &arm_pmu_cpu[c->index];
}

unsigned arm_pmu_current_counters(void){
	arm_pmu_cpu_state*state=arm_pmu_current_state();
	return state&&state->ready?state->counters:arm_pmu_counters;
}

unsigned arm_pmu_current_cycle_width(void){
	arm_pmu_cpu_state*state=arm_pmu_current_state();
	return state&&state->ready?state->cycle_width:arm_pmu_cycle_width;
}

uint64_t arm_pmu_current_events(void){
	arm_pmu_cpu_state*state=arm_pmu_current_state();
	return state&&state->ready?state->supported_events:arm_pmu_supported_events;
}

void arm_pmu_reset_cpu_states(void){
	memzero(arm_pmu_cpu,sizeof(arm_pmu_cpu));
}

uint64_t pmu_read_pmcr(void){
	uint64_t value;
	__asm__ volatile("mrs %0, pmcr_el0":"=r"(value));
	return value;
}

void pmu_write_pmcr(uint64_t value){
	__asm__ volatile("msr pmcr_el0, %0\nisb"::"r"(value):"memory");
}

static uint64_t pmu_read_cycle(void){
	uint64_t value;
	__asm__ volatile("mrs %0, pmccntr_el0":"=r"(value));
	return value;
}

static void pmu_write_cycle(uint64_t value){
	unsigned width=arm_pmu_current_cycle_width();
	if(width<64)value&=BIT(width)-1;
	__asm__ volatile("msr pmccntr_el0, %0\nisb"::"r"(value):"memory");
}

void pmu_write_cycle_filter(uint64_t value){
	value&=ARMV8_PMU_EXCLUDE_EL1|ARMV8_PMU_EXCLUDE_EL0|ARMV8_PMU_INCLUDE_EL2|ARMV8_PMU_EXCLUDE_EL3;
	__asm__ volatile("msr pmccfiltr_el0, %0\nisb"::"r"(value):"memory");
}

void pmu_enable_cycle(void){
	uint64_t value=ARMV8_PMCNTEN_CYCLE;
	__asm__ volatile("msr pmcntenset_el0, %0"::"r"(value):"memory");
}

uint64_t pmu_read_overflow(void){
	uint64_t value;
	__asm__ volatile("mrs %0, pmovsclr_el0":"=r"(value));
	return value;
}

void pmu_clear_overflow(uint64_t value){
	__asm__ volatile("msr pmovsclr_el0, %0"::"r"(value):"memory");
}

void pmu_enable_mask(uint64_t mask){
	__asm__ volatile("msr pmcntenset_el0, %0"::"r"(mask):"memory");
}

void pmu_disable_mask(uint64_t mask){
	__asm__ volatile("msr pmcntenclr_el0, %0\nisb"::"r"(mask):"memory");
}

void pmu_enable_irq_mask(uint64_t mask){
	__asm__ volatile("msr pmintenset_el1, %0"::"r"(mask):"memory");
}

void pmu_disable_irq_mask(uint64_t mask){
	__asm__ volatile("msr pmintenclr_el1, %0\nisb"::"r"(mask):"memory");
}

#define ARMV8_PMU_REG_CASES(_op,_type) \
	_op(0,_type) _op(1,_type) _op(2,_type) _op(3,_type) \
	_op(4,_type) _op(5,_type) _op(6,_type) _op(7,_type) \
	_op(8,_type) _op(9,_type) _op(10,_type) _op(11,_type) \
	_op(12,_type) _op(13,_type) _op(14,_type) _op(15,_type) \
	_op(16,_type) _op(17,_type) _op(18,_type) _op(19,_type) \
	_op(20,_type) _op(21,_type) _op(22,_type) _op(23,_type) \
	_op(24,_type) _op(25,_type) _op(26,_type) _op(27,_type) \
	_op(28,_type) _op(29,_type) _op(30,_type)

#define ARMV8_READ_COUNTER_CASE(_n,_type) \
	case _n:__asm__ volatile("mrs %0, pmevcntr"#_n"_el0":"=r"(value));break;
#define ARMV8_WRITE_COUNTER_CASE(_n,_type) \
	case _n:__asm__ volatile("msr pmevcntr"#_n"_el0, %0\nisb"::"r"(value):"memory");break;
#define ARMV8_WRITE_TYPE_CASE(_n,_type) \
	case _n:__asm__ volatile("msr pmevtyper"#_n"_el0, %0\nisb"::"r"(value):"memory");break;

uint64_t pmu_read_counter(unsigned index){
	uint64_t value=0;
	if(index==ARMV8_PMU_CYCLE_INDEX)return pmu_read_cycle();
	if(index>=arm_pmu_current_counters())return 0;
	switch(index){
		ARMV8_PMU_REG_CASES(ARMV8_READ_COUNTER_CASE,uint64_t)
		default:
			break;
	}
	return value;
}

void pmu_write_counter(unsigned index,uint64_t value){
	if(index==ARMV8_PMU_CYCLE_INDEX){
		pmu_write_cycle(value);
		return;
	}
	if(index>=arm_pmu_current_counters())return;
	switch(index){
		ARMV8_PMU_REG_CASES(ARMV8_WRITE_COUNTER_CASE,uint64_t)
		default:
			break;
	}
}

void pmu_write_type(unsigned index,uint64_t value){
	if(index>=arm_pmu_current_counters())return;
	value&=ARMV8_PMU_EVENT_MASK|ARMV8_PMU_EXCLUDE_EL1|ARMV8_PMU_EXCLUDE_EL0|ARMV8_PMU_INCLUDE_EL2|ARMV8_PMU_EXCLUDE_EL3;
	switch(index){
		ARMV8_PMU_REG_CASES(ARMV8_WRITE_TYPE_CASE,uint64_t)
		default:
			break;
	}
}

bool pmu_available(void){
	return arm_pmu_present;
}

unsigned pmu_counter_count(void){
	if(arm_pmu_present)return arm_pmu_current_counters();
	return 0;
}

uint64_t pmu_cycle_read(void){
	if(arm_pmu_present)return pmu_read_cycle();
	return 0;
}

void pmu_init_cpu(void){
	arm_pmu_cpu_state*state;
	uint64_t pmcr,pmceid0,pmceid1;
	if(unlikely(!arm_pmu_present))return;
	if(unlikely(!(state=arm_pmu_current_state())))return;
	pmcr=pmu_read_pmcr();
	pmu_disable_mask(~0ULL);
	pmu_disable_irq_mask(~0ULL);
	pmu_clear_overflow(~0ULL);
	pmu_write_cycle_filter(0);
	pmu_write_pmcr((pmcr|ARMV8_PMCR_P|ARMV8_PMCR_C|ARMV8_PMCR_LC)&~ARMV8_PMCR_E);
	pmcr=pmu_read_pmcr();
	__asm__ volatile("mrs %0, pmceid0_el0":"=r"(pmceid0));
	__asm__ volatile("mrs %0, pmceid1_el0":"=r"(pmceid1));
	state->counters=MIN((unsigned)((pmcr>>ARMV8_PMCR_N_SHIFT)&ARMV8_PMCR_N_MASK),ARMV8_PMU_MAX_GENERAL);
	state->cycle_width=(pmcr&ARMV8_PMCR_LC)?64:32;
	state->supported_events=(pmceid0&0xffffffffULL)|((pmceid1&0xffffffffULL)<<32);
	state->ready=true;
	pmu_write_pmcr(pmcr|ARMV8_PMCR_E|ARMV8_PMCR_LC);
	pmu_enable_cycle();
	arm_pmu_enable_irqs();
}
