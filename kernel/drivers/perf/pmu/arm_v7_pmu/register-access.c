/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <defines.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <kernel/perf/pmu.h>
#include <kernel/task/task.h>
#include <kernel/soc/cpu.h>
#include "armv7-pmu.h"

static unsigned armv7_cpu_counters[PAGE_SIZE/sizeof(cpu*)];

unsigned armv7_current_counters(void){
	cpu*c=cpu_get_current();
	if(c&&c->index<ARRAYLEN(armv7_cpu_counters)&&armv7_cpu_counters[c->index])return armv7_cpu_counters[c->index];
	return armv7_counters;
}

void armv7_reset_cpu_counters(void){
	memzero(armv7_cpu_counters,sizeof(armv7_cpu_counters));
}

uint32_t armv7_read_pmcr(void){
	uint32_t value;
	__asm__ volatile("mrc p15, 0, %0, c9, c12, 0":"=r"(value));
	return value;
}

void armv7_write_pmcr(uint32_t value){
	value&=ARMV7_PMCR_WRITE_MASK;
	__asm__ volatile("isb\nmcr p15, 0, %0, c9, c12, 0"::"r"(value):"memory");
}

void armv7_select_counter(unsigned index){
	__asm__ volatile("mcr p15, 0, %0, c9, c12, 5\nisb"::"r"(index):"memory");
}

uint32_t armv7_read_counter(unsigned index){
	uint32_t value;
	if(index==ARMV7_PMU_CYCLE_INDEX)
		__asm__ volatile("mrc p15, 0, %0, c9, c13, 0":"=r"(value));
	else{
		armv7_select_counter(index);
		__asm__ volatile("mrc p15, 0, %0, c9, c13, 2":"=r"(value));
	}
	return value;
}

void armv7_write_counter(unsigned index,uint32_t value){
	if(index==ARMV7_PMU_CYCLE_INDEX)
		__asm__ volatile("mcr p15, 0, %0, c9, c13, 0"::"r"(value):"memory");
	else{
		armv7_select_counter(index);
		__asm__ volatile("mcr p15, 0, %0, c9, c13, 2"::"r"(value):"memory");
	}
}

void armv7_write_type(unsigned index,uint32_t value){
	if(index==ARMV7_PMU_CYCLE_INDEX)return;
	armv7_select_counter(index);
	value&=ARMV7_EVENT_MASK|ARMV7_EXCLUDE_PL1|ARMV7_EXCLUDE_USER|ARMV7_INCLUDE_HYP;
	__asm__ volatile("mcr p15, 0, %0, c9, c13, 1"::"r"(value):"memory");
}

void armv7_write_cycle_filter(uint32_t value){
	if(!armv7_has_filter)return;
	value&=ARMV7_EXCLUDE_PL1|ARMV7_EXCLUDE_USER|ARMV7_INCLUDE_HYP;
	__asm__ volatile("mcr p15, 0, %0, c14, c15, 7\nisb"::"r"(value):"memory");
}

void armv7_enable_counter(unsigned index){
	uint32_t mask=BIT(index);
	__asm__ volatile("mcr p15, 0, %0, c9, c12, 1"::"r"(mask):"memory");
}

void armv7_disable_counter(unsigned index){
	uint32_t mask=BIT(index);
	__asm__ volatile("mcr p15, 0, %0, c9, c12, 2\nisb"::"r"(mask):"memory");
}

void armv7_enable_irq_counter(unsigned index){
	uint32_t mask=BIT(index);
	__asm__ volatile("mcr p15, 0, %0, c9, c14, 1"::"r"(mask):"memory");
}

void armv7_disable_irq_counter(unsigned index){
	uint32_t mask=BIT(index);
	__asm__ volatile("mcr p15, 0, %0, c9, c14, 2\nisb"::"r"(mask):"memory");
}

uint32_t armv7_getreset_overflow(void){
	uint32_t value;
	__asm__ volatile("mrc p15, 0, %0, c9, c12, 3":"=r"(value));
	__asm__ volatile("mcr p15, 0, %0, c9, c12, 3"::"r"(value):"memory");
	return value;
}

void armv7_clear_overflow(unsigned index){
	uint32_t mask=BIT(index);
	__asm__ volatile("mcr p15, 0, %0, c9, c12, 3\nisb"::"r"(mask):"memory");
}

bool pmu_available(void){
	return armv7_present;
}

unsigned pmu_counter_count(void){
	if(armv7_present)return armv7_current_counters();
	return 0;
}

uint64_t pmu_cycle_read(void){
	if(armv7_present)return armv7_read_counter(ARMV7_PMU_CYCLE_INDEX);
	return 0;
}

void pmu_init_cpu(void){
	cpu*c;
	uint32_t pmcr;
	unsigned counters,i;
	if(!armv7_present)return;
	c=cpu_get_current();
	pmcr=armv7_read_pmcr();
	counters=(pmcr>>ARMV7_PMCR_N_SHIFT)&ARMV7_PMCR_N_MASK;
	if(counters>ARMV7_PMU_MAX_GENERAL)counters=ARMV7_PMU_MAX_GENERAL;
	if(c&&c->index<ARRAYLEN(armv7_cpu_counters))armv7_cpu_counters[c->index]=counters;
	for(i=0;i<counters;i++){
		armv7_disable_counter(i);
		armv7_disable_irq_counter(i);
		armv7_clear_overflow(i);
	}
	armv7_disable_counter(ARMV7_PMU_CYCLE_INDEX);
	armv7_disable_irq_counter(ARMV7_PMU_CYCLE_INDEX);
	armv7_clear_overflow(ARMV7_PMU_CYCLE_INDEX);
	armv7_write_pmcr(ARMV7_PMCR_P|ARMV7_PMCR_C);
	armv7_vendor_reset_hardware();
	armv7_write_cycle_filter(0);
	armv7_write_pmcr(ARMV7_PMCR_E);
	armv7_enable_counter(ARMV7_PMU_CYCLE_INDEX);
	armv7_enable_irqs();
}
