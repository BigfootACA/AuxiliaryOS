/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <defines.h>
#include <stdbool.h>
#include <stdint.h>
#include <kernel/perf/perf.h>
#include "armv7-pmu.h"

#define ARMV7_EVENT_L1I_MISS     0x01
#define ARMV7_EVENT_L1D_MISS     0x03
#define ARMV7_EVENT_L1D_ACCESS   0x04
#define ARMV7_EVENT_INSTRUCTIONS 0x08
#define ARMV7_EVENT_BRANCH       0x0c
#define ARMV7_EVENT_BRANCH_MISS  0x10
#define ARMV7_EVENT_CLOCKS       0x11
#define ARMV7_EVENT_BRANCH_PRED  0x12
#define ARMV7_EVENT_CPU_CYCLES   0xff

#define KRAIT_L1I_MISS   0x10010
#define KRAIT_L1I_ACCESS 0x10011
#define KRAIT_DTLB_ACCESS 0x12210
#define KRAIT_ITLB_ACCESS 0x12222

#define SCORPION_L1I_MISS    0x10052
#define SCORPION_L1I_ACCESS  0x10053
#define SCORPION_DTLB_MISS   0x12012
#define SCORPION_DTLB_ACCESS 0x12013
#define SCORPION_ITLB_MISS   0x12021

bool armv7_vendor_model(void){
	return armv7_model==ARMV7_PMU_KRAIT||armv7_model==ARMV7_PMU_SCORPION||armv7_model==ARMV7_PMU_SCORPION_MP;
}

static bool armv7_scorpion_model(void){
	return armv7_model==ARMV7_PMU_SCORPION||armv7_model==ARMV7_PMU_SCORPION_MP;
}

uint32_t armv7_vendor_hw_event(unsigned id){
	switch(id){
		case PERF_COUNT_HW_CPU_CYCLES:return ARMV7_EVENT_CPU_CYCLES;
		case PERF_COUNT_HW_INSTRUCTIONS:return ARMV7_EVENT_INSTRUCTIONS;
		case PERF_COUNT_HW_BRANCH_INSTRUCTIONS:return armv7_model==ARMV7_PMU_KRAIT&&armv7_krait_no_pc_write?0:ARMV7_EVENT_BRANCH;
		case PERF_COUNT_HW_BRANCH_MISSES:return ARMV7_EVENT_BRANCH_MISS;
		case PERF_COUNT_HW_BUS_CYCLES:return ARMV7_EVENT_CLOCKS;
		default:return 0;
	}
}

static uint32_t armv7_krait_cache_event(unsigned cache,unsigned op,unsigned result){
	switch(cache){
		case PERF_COUNT_HW_CACHE_L1D:
			if(op!=PERF_COUNT_HW_CACHE_OP_READ&&op!=PERF_COUNT_HW_CACHE_OP_WRITE)return 0;
			return result?ARMV7_EVENT_L1D_MISS:ARMV7_EVENT_L1D_ACCESS;
		case PERF_COUNT_HW_CACHE_L1I:
			if(op!=PERF_COUNT_HW_CACHE_OP_READ)return 0;
			return result?KRAIT_L1I_MISS:KRAIT_L1I_ACCESS;
		case PERF_COUNT_HW_CACHE_DTLB:
			if(result||op==PERF_COUNT_HW_CACHE_OP_PREFETCH)return 0;
			return KRAIT_DTLB_ACCESS;
		case PERF_COUNT_HW_CACHE_ITLB:
			if(result||op==PERF_COUNT_HW_CACHE_OP_PREFETCH)return 0;
			return KRAIT_ITLB_ACCESS;
		case PERF_COUNT_HW_CACHE_BPU:
			if(op==PERF_COUNT_HW_CACHE_OP_PREFETCH)return 0;
			return result?ARMV7_EVENT_BRANCH_MISS:ARMV7_EVENT_BRANCH_PRED;
		default:return 0;
	}
}

static uint32_t armv7_scorpion_cache_event(unsigned cache,unsigned op,unsigned result){
	switch(cache){
		case PERF_COUNT_HW_CACHE_L1D:
			if(op!=PERF_COUNT_HW_CACHE_OP_READ&&op!=PERF_COUNT_HW_CACHE_OP_WRITE)return 0;
			return result?ARMV7_EVENT_L1D_MISS:ARMV7_EVENT_L1D_ACCESS;
		case PERF_COUNT_HW_CACHE_L1I:
			if(op!=PERF_COUNT_HW_CACHE_OP_READ)return 0;
			return result?SCORPION_L1I_MISS:SCORPION_L1I_ACCESS;
		case PERF_COUNT_HW_CACHE_DTLB:
			if(op==PERF_COUNT_HW_CACHE_OP_PREFETCH)return 0;
			return result?SCORPION_DTLB_MISS:SCORPION_DTLB_ACCESS;
		case PERF_COUNT_HW_CACHE_ITLB:
			if(!result||op==PERF_COUNT_HW_CACHE_OP_PREFETCH)return 0;
			return SCORPION_ITLB_MISS;
		case PERF_COUNT_HW_CACHE_BPU:
			if(op==PERF_COUNT_HW_CACHE_OP_PREFETCH)return 0;
			return result?ARMV7_EVENT_BRANCH_MISS:ARMV7_EVENT_BRANCH_PRED;
		default:return 0;
	}
}

uint32_t armv7_vendor_cache_event(unsigned cache,unsigned op,unsigned result){
	if(cache>=PERF_COUNT_HW_CACHE_MAX||op>=PERF_COUNT_HW_CACHE_OP_MAX||result>=PERF_COUNT_HW_CACHE_RESULT_MAX)return 0;
	if(armv7_model==ARMV7_PMU_KRAIT)return armv7_krait_cache_event(cache,op,result);
	if(armv7_scorpion_model())return armv7_scorpion_cache_event(cache,op,result);
	return 0;
}
