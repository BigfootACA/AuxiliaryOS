/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "arm-pmu"
#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <libfdt.h>
#include <kernel/fdt.h>
#include <kernel/of.h>
#include <kernel/log.h>
#include <kernel/pmu.h>
#include <kernel/perf.h>
#include <kernel/irq.h>
#include <kernel/timer.h>
#include <kernel/task.h>
#include <kernel/sections.h>
#include <kernel/initdata.h>
#include <kernel/driver.h>
#include <kernel/driver/cpu.h>
#include <platform.h>

#if defined(__aarch64__)

#define ARMV8_PMU_MAX_GENERAL 31
#define ARMV8_PMU_CYCLE_INDEX 32
#define ARMV8_PMCR_E          BIT(0)
#define ARMV8_PMCR_P          BIT(1)
#define ARMV8_PMCR_C          BIT(2)
#define ARMV8_PMCR_LC         BIT(6)
#define ARMV8_PMCR_N_SHIFT    11
#define ARMV8_PMCR_N_MASK     0x1f
#define ARMV8_PMCNTEN_CYCLE   BIT(31)
#define ARMV8_PMU_EVENT_MASK  0xffff
#define ARMV8_PMU_EXCLUDE_EL1 BIT(31)
#define ARMV8_PMU_EXCLUDE_EL0 BIT(30)
#define ARMV8_PMU_INCLUDE_EL2 BIT(27)
#define ARMV8_PMU_EXCLUDE_EL3 BIT(26)
#define ARMV8_PMU_CYCLE_EVENT 0x11
#define ARMV8_PMU_INST_EVENT  0x08
#define ARMV8_PMU_L1D_ACCESS  0x04
#define ARMV8_PMU_L1D_MISS    0x03
#define ARMV8_PMU_BR_MISS     0x10
#define ARMV8_PMU_BR_PRED     0x12
#define ARMV8_PMU_BR_RETIRED  0x21
#define ARMV8_PMU_BUS_CYCLES  0x1d
#define ARMV8_PMU_STALL_FRONT 0x23
#define ARMV8_PMU_STALL_BACK  0x24
#define ARMV8_PMU_L1I_ACCESS  0x14
#define ARMV8_PMU_L1I_MISS    0x01
#define ARMV8_PMU_L1D_TLB     0x25
#define ARMV8_PMU_L1D_TLB_MISS 0x05
#define ARMV8_PMU_L1I_TLB     0x26
#define ARMV8_PMU_L1I_TLB_MISS 0x02
#define ARMV8_PMU_LL_ACCESS   0x16
#define ARMV8_PMU_LL_MISS    0x17
#define ARMV8_PMU_MAX_IRQS   8
#define ARMV8_A53_PREF_LINEFILL 0xc2
#define ARMV8_IMP_L1D_RD     0x40
#define ARMV8_IMP_L1D_WR     0x41
#define ARMV8_IMP_L1D_REFILL_RD 0x42
#define ARMV8_IMP_L1D_REFILL_WR 0x43
#define ARMV8_IMP_L1D_TLB_REFILL_RD 0x4c
#define ARMV8_IMP_L1D_TLB_REFILL_WR 0x4d
#define ARMV8_IMP_L1D_TLB_RD  0x4e
#define ARMV8_IMP_L1D_TLB_WR  0x4f
#define ARMV8_IMP_BUS_ACCESS_RD 0x60
#define ARMV8_IMP_BUS_ACCESS_WR 0x61

enum armv8_pmu_model{
	ARMV8_PMU_GENERIC,
	ARMV8_PMU_A53,
	ARMV8_PMU_A57,
	ARMV8_PMU_A73,
};

static bool arm_pmu_present;
static unsigned arm_pmu_counters;
static unsigned arm_pmu_cycle_width=32;
static enum armv8_pmu_model arm_pmu_model=ARMV8_PMU_GENERIC;
static uint64_t arm_pmu_supported_events;
static perf_pmu arm_pmu_perf;
static volatile uint64_t arm_pmu_overflows;
static volatile bool arm_pmu_cpu_ready[PAGE_SIZE/sizeof(cpu*)];
static perf_event *arm_pmu_events[PAGE_SIZE/sizeof(cpu*)][ARMV8_PMU_CYCLE_INDEX+1];
static uint64_t arm_pmu_used[PAGE_SIZE/sizeof(cpu*)];

struct arm_pmu_cpu_state{
	unsigned counters;
	unsigned cycle_width;
	uint64_t supported_events;
	bool ready;
};

static struct arm_pmu_cpu_state arm_pmu_cpu[PAGE_SIZE/sizeof(cpu*)];

struct arm_pmu_irq_entry{
	unsigned irq;
	bool registered;
};

static struct arm_pmu_irq_entry arm_pmu_irqs[ARMV8_PMU_MAX_IRQS];
static unsigned arm_pmu_irq_count;

static struct arm_pmu_cpu_state*arm_pmu_current_state(void){
	cpu*c=cpu_get_current();
	if(!c||c->index>=ARRAYLEN(arm_pmu_cpu))return NULL;
	return &arm_pmu_cpu[c->index];
}

static unsigned arm_pmu_current_counters(void){
	struct arm_pmu_cpu_state*state=arm_pmu_current_state();
	return state&&state->ready?state->counters:arm_pmu_counters;
}

static unsigned arm_pmu_current_cycle_width(void){
	struct arm_pmu_cpu_state*state=arm_pmu_current_state();
	return state&&state->ready?state->cycle_width:arm_pmu_cycle_width;
}

static uint64_t arm_pmu_current_events(void){
	struct arm_pmu_cpu_state*state=arm_pmu_current_state();
	return state&&state->ready?state->supported_events:arm_pmu_supported_events;
}

static uint16_t armv8_model_cache_event(unsigned cache,unsigned op,
	unsigned result){
	if(arm_pmu_model==ARMV8_PMU_A53){
		if(cache==PERF_COUNT_HW_CACHE_L1D&&
			op==PERF_COUNT_HW_CACHE_OP_PREFETCH&&result==
			PERF_COUNT_HW_CACHE_RESULT_MISS)return ARMV8_A53_PREF_LINEFILL;
		if(cache==PERF_COUNT_HW_CACHE_NODE&&
			result==PERF_COUNT_HW_CACHE_RESULT_ACCESS&&
			(op==PERF_COUNT_HW_CACHE_OP_READ||
			op==PERF_COUNT_HW_CACHE_OP_WRITE))
			return op==PERF_COUNT_HW_CACHE_OP_WRITE?
				ARMV8_IMP_BUS_ACCESS_WR:ARMV8_IMP_BUS_ACCESS_RD;
	}
	if(arm_pmu_model==ARMV8_PMU_A57){
		if(cache==PERF_COUNT_HW_CACHE_L1D){
			if(op==PERF_COUNT_HW_CACHE_OP_READ)
				return result?ARMV8_IMP_L1D_REFILL_RD:ARMV8_IMP_L1D_RD;
			if(op==PERF_COUNT_HW_CACHE_OP_WRITE)
				return result?ARMV8_IMP_L1D_REFILL_WR:ARMV8_IMP_L1D_WR;
		}
		if(cache==PERF_COUNT_HW_CACHE_DTLB&&
			(result==PERF_COUNT_HW_CACHE_RESULT_MISS||
			result==PERF_COUNT_HW_CACHE_RESULT_ACCESS)){
			if(op==PERF_COUNT_HW_CACHE_OP_READ)
				return result?ARMV8_IMP_L1D_TLB_REFILL_RD:ARMV8_IMP_L1D_TLB_RD;
			if(op==PERF_COUNT_HW_CACHE_OP_WRITE)
				return result?ARMV8_IMP_L1D_TLB_REFILL_WR:ARMV8_IMP_L1D_TLB_WR;
		}
		if(cache==PERF_COUNT_HW_CACHE_NODE&&
			result==PERF_COUNT_HW_CACHE_RESULT_ACCESS&&
			(op==PERF_COUNT_HW_CACHE_OP_READ||
			op==PERF_COUNT_HW_CACHE_OP_WRITE))
			return op==PERF_COUNT_HW_CACHE_OP_WRITE?
				ARMV8_IMP_BUS_ACCESS_WR:ARMV8_IMP_BUS_ACCESS_RD;
	}
	if(arm_pmu_model==ARMV8_PMU_A73){
		if(cache==PERF_COUNT_HW_CACHE_L1D&&
			result==PERF_COUNT_HW_CACHE_RESULT_ACCESS&&
			(op==PERF_COUNT_HW_CACHE_OP_READ||
			op==PERF_COUNT_HW_CACHE_OP_WRITE))
			return op==PERF_COUNT_HW_CACHE_OP_WRITE?
				ARMV8_IMP_L1D_WR:ARMV8_IMP_L1D_RD;
	}
	return 0;
}

static inline uint64_t pmu_read_pmcr(void){
	uint64_t value;
	__asm__ volatile("mrs %0, pmcr_el0":"=r"(value));
	return value;
}

static inline void pmu_write_pmcr(uint64_t value){
	__asm__ volatile("msr pmcr_el0, %0\nisb"::"r"(value):"memory");
}

static inline uint64_t pmu_read_cycle(void){
	uint64_t value;
	__asm__ volatile("mrs %0, pmccntr_el0":"=r"(value));
	return value;
}

static inline void pmu_write_cycle(uint64_t value){
	unsigned width=arm_pmu_current_cycle_width();
	if(width<64)value&=BIT(width)-1;
	__asm__ volatile("msr pmccntr_el0, %0\nisb"::"r"(value):"memory");
}

static inline void pmu_write_cycle_filter(uint64_t value){
	value&=ARMV8_PMU_EXCLUDE_EL1|ARMV8_PMU_EXCLUDE_EL0|
		ARMV8_PMU_INCLUDE_EL2|ARMV8_PMU_EXCLUDE_EL3;
	__asm__ volatile("msr pmccfiltr_el0, %0\nisb"::"r"(value):"memory");
}

static inline void pmu_enable_cycle(void){
	uint64_t value=ARMV8_PMCNTEN_CYCLE;
	__asm__ volatile("msr pmcntenset_el0, %0"::"r"(value):"memory");
}

static inline uint64_t pmu_read_overflow(void){
	uint64_t value;
	__asm__ volatile("mrs %0, pmovsclr_el0":"=r"(value));
	return value;
}

static inline void pmu_clear_overflow(uint64_t value){
	__asm__ volatile("msr pmovsclr_el0, %0"::"r"(value):"memory");
}

static inline void pmu_enable_mask(uint64_t mask){
	__asm__ volatile("msr pmcntenset_el0, %0"::"r"(mask):"memory");
}

static inline void pmu_disable_mask(uint64_t mask){
	__asm__ volatile("msr pmcntenclr_el0, %0\nisb"::"r"(mask):"memory");
}

static inline void pmu_enable_irq_mask(uint64_t mask){
	__asm__ volatile("msr pmintenset_el1, %0"::"r"(mask):"memory");
}

static inline void pmu_disable_irq_mask(uint64_t mask){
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
	case _n: __asm__ volatile("mrs %0, pmevcntr" #_n "_el0":"=r"(value));break;
#define ARMV8_WRITE_COUNTER_CASE(_n,_type) \
	case _n: __asm__ volatile("msr pmevcntr" #_n "_el0, %0\nisb"::"r"(value):"memory");break;
#define ARMV8_WRITE_TYPE_CASE(_n,_type) \
	case _n: __asm__ volatile("msr pmevtyper" #_n "_el0, %0\nisb"::"r"(value):"memory");break;

static uint64_t pmu_read_counter(unsigned index){
	uint64_t value=0;
	if(index==ARMV8_PMU_CYCLE_INDEX)return pmu_read_cycle();
	if(index>=arm_pmu_current_counters())return 0;
	switch(index){ARMV8_PMU_REG_CASES(ARMV8_READ_COUNTER_CASE,uint64_t)default:break;}
	return value;
}

static void pmu_write_counter(unsigned index,uint64_t value){
	if(index==ARMV8_PMU_CYCLE_INDEX){pmu_write_cycle(value);return;}
	if(index>=arm_pmu_current_counters())return;
	switch(index){ARMV8_PMU_REG_CASES(ARMV8_WRITE_COUNTER_CASE,uint64_t)default:break;}
}

static void pmu_write_type(unsigned index,uint64_t value){
	if(index>=arm_pmu_current_counters())return;
	value&=ARMV8_PMU_EVENT_MASK|ARMV8_PMU_EXCLUDE_EL1|
		ARMV8_PMU_EXCLUDE_EL0|ARMV8_PMU_INCLUDE_EL2|ARMV8_PMU_EXCLUDE_EL3;
	switch(index){ARMV8_PMU_REG_CASES(ARMV8_WRITE_TYPE_CASE,uint64_t)default:break;}
}

bool pmu_available(void){return arm_pmu_present;}
unsigned pmu_counter_count(void){return arm_pmu_present?arm_pmu_current_counters():0;}
uint64_t pmu_cycle_read(void){return arm_pmu_present?pmu_read_cycle():0;}

void pmu_init_cpu(void){
	struct arm_pmu_cpu_state*state;
	uint64_t pmcr,pmceid0,pmceid1;
	unsigned i;
	if(unlikely(!arm_pmu_present))return;
	if(unlikely(!(state=arm_pmu_current_state())))return;
	pmcr=pmu_read_pmcr();
	pmu_disable_mask(~0ULL);
	pmu_disable_irq_mask(~0ULL);
	pmu_clear_overflow(~0ULL);
	pmu_write_cycle_filter(0);
	pmu_write_pmcr((pmcr|ARMV8_PMCR_P|ARMV8_PMCR_C|ARMV8_PMCR_LC)&
		~ARMV8_PMCR_E);
	pmcr=pmu_read_pmcr();
	__asm__ volatile("mrs %0, pmceid0_el0":"=r"(pmceid0));
	__asm__ volatile("mrs %0, pmceid1_el0":"=r"(pmceid1));
	state->counters=MIN((unsigned)((pmcr>>ARMV8_PMCR_N_SHIFT)&
		ARMV8_PMCR_N_MASK),ARMV8_PMU_MAX_GENERAL);
	state->cycle_width=(pmcr&ARMV8_PMCR_LC)?64:32;
	state->supported_events=(pmceid0&0xffffffff)|((pmceid1&0xffffffff)<<32);
	state->ready=true;
	pmu_write_pmcr(pmcr|ARMV8_PMCR_E|ARMV8_PMCR_LC);
	pmu_enable_cycle();
	for(i=0;i<arm_pmu_irq_count;i++)if(arm_pmu_irqs[i].registered)
		irq_enable(arm_pmu_irqs[i].irq);
}

static int arm_pmu_init_cpu_work(void*arg){
	cpu*c=arg;
	if(unlikely(!c||c->index>=ARRAYLEN(cpus_virt_map)))return EINVAL;
	pmu_init_cpu();
	mem_barrier();
	arm_pmu_cpu_ready[c->index]=true;
	return 0;
}

static int arm_pmu_init_all_cpus(void){
	cpu*c,*current=cpu_get_current();
	uint64_t deadline;
	size_t i;
	if(unlikely(!current))return ENODEV;
	memzero((void*)arm_pmu_cpu_ready,sizeof(arm_pmu_cpu_ready));
	for(i=0;i<ARRAYLEN(cpus_virt_map);i++){
		c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING||c==current)continue;
		if(unlikely(c->todo))return EBUSY;
	}
	for(i=0;i<ARRAYLEN(cpus_virt_map);i++){
		c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING||c==current)continue;
		c->todo=arm_pmu_init_cpu_work;
	}
	arm_pmu_init_cpu_work(current);
	cpu_send();
	deadline=timer_read_milliseconds()+1000;
	for(i=0;i<ARRAYLEN(cpus_virt_map);i++){
		c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING||c==current)continue;
		while(!arm_pmu_cpu_ready[i]){
			if(timer_read_milliseconds()>=deadline){
				for(size_t j=0;j<ARRAYLEN(cpus_virt_map);j++){
					c=cpus_virt_map[j];
					if(c&&c->todo==arm_pmu_init_cpu_work)c->todo=NULL;
				}
				return ETIMEDOUT;
			}
			cpu_relax();
		}
	}
	return 0;
}

static int armv8_map_event(perf_event*event){
	uint64_t config=event->attr.config;
	uint64_t supported=arm_pmu_current_events();
	unsigned cycle_width=arm_pmu_current_cycle_width();
	unsigned id;
	event->hw_flags=0;
	static const uint16_t map[PERF_COUNT_HW_MAX]={
		[PERF_COUNT_HW_CPU_CYCLES]=ARMV8_PMU_CYCLE_EVENT,
		[PERF_COUNT_HW_INSTRUCTIONS]=ARMV8_PMU_INST_EVENT,
		[PERF_COUNT_HW_CACHE_REFERENCES]=ARMV8_PMU_L1D_ACCESS,
		[PERF_COUNT_HW_CACHE_MISSES]=ARMV8_PMU_L1D_MISS,
		[PERF_COUNT_HW_BRANCH_INSTRUCTIONS]=ARMV8_PMU_BR_RETIRED,
		[PERF_COUNT_HW_BRANCH_MISSES]=ARMV8_PMU_BR_MISS,
		[PERF_COUNT_HW_BUS_CYCLES]=ARMV8_PMU_BUS_CYCLES,
		[PERF_COUNT_HW_STALLED_CYCLES_FRONTEND]=ARMV8_PMU_STALL_FRONT,
		[PERF_COUNT_HW_STALLED_CYCLES_BACKEND]=ARMV8_PMU_STALL_BACK,
	};
	if(event->attr.type==PERF_TYPE_RAW){
		if(config>ARMV8_PMU_EVENT_MASK)RET(EINVAL);
		event->config=config;
		goto filters;
	}
	if(event->attr.type==PERF_TYPE_HARDWARE){
		if(config>=PERF_COUNT_HW_MAX||!map[config])RET(EOPNOTSUPP);
		event->config=map[config];
		if(config==PERF_COUNT_HW_CPU_CYCLES)
			event->hw_flags|=PERF_EVENT_HW_CYCLE|
				(cycle_width>=64?PERF_EVENT_HW_COUNTER_64:0);
		if(config==PERF_COUNT_HW_BRANCH_INSTRUCTIONS&&
			!(supported&BIT(event->config))){
			if(supported&BIT(0x0c))event->config=0x0c;
			else RET(EOPNOTSUPP);
		}
		goto filters;
	}
	if(event->attr.type!=PERF_TYPE_HW_CACHE)RET(EOPNOTSUPP);
	id=(unsigned)(config&0xff);
	if(id>=PERF_COUNT_HW_CACHE_MAX||((config>>8)&0xff)>=PERF_COUNT_HW_CACHE_OP_MAX||
		((config>>16)&0xff)>=PERF_COUNT_HW_CACHE_RESULT_MAX)RET(EINVAL);
	{
		static const uint16_t cache[PERF_COUNT_HW_CACHE_MAX][PERF_COUNT_HW_CACHE_OP_MAX][PERF_COUNT_HW_CACHE_RESULT_MAX]={
			[PERF_COUNT_HW_CACHE_L1D][PERF_COUNT_HW_CACHE_OP_READ][PERF_COUNT_HW_CACHE_RESULT_ACCESS]=ARMV8_PMU_L1D_ACCESS,
			[PERF_COUNT_HW_CACHE_L1D][PERF_COUNT_HW_CACHE_OP_READ][PERF_COUNT_HW_CACHE_RESULT_MISS]=ARMV8_PMU_L1D_MISS,
			[PERF_COUNT_HW_CACHE_L1I][PERF_COUNT_HW_CACHE_OP_READ][PERF_COUNT_HW_CACHE_RESULT_ACCESS]=ARMV8_PMU_L1I_ACCESS,
			[PERF_COUNT_HW_CACHE_L1I][PERF_COUNT_HW_CACHE_OP_READ][PERF_COUNT_HW_CACHE_RESULT_MISS]=ARMV8_PMU_L1I_MISS,
			[PERF_COUNT_HW_CACHE_LL][PERF_COUNT_HW_CACHE_OP_READ][PERF_COUNT_HW_CACHE_RESULT_ACCESS]=ARMV8_PMU_LL_ACCESS,
			[PERF_COUNT_HW_CACHE_LL][PERF_COUNT_HW_CACHE_OP_READ][PERF_COUNT_HW_CACHE_RESULT_MISS]=ARMV8_PMU_LL_MISS,
			[PERF_COUNT_HW_CACHE_DTLB][PERF_COUNT_HW_CACHE_OP_READ][PERF_COUNT_HW_CACHE_RESULT_ACCESS]=ARMV8_PMU_L1D_TLB,
			[PERF_COUNT_HW_CACHE_DTLB][PERF_COUNT_HW_CACHE_OP_READ][PERF_COUNT_HW_CACHE_RESULT_MISS]=ARMV8_PMU_L1D_TLB_MISS,
			[PERF_COUNT_HW_CACHE_ITLB][PERF_COUNT_HW_CACHE_OP_READ][PERF_COUNT_HW_CACHE_RESULT_ACCESS]=ARMV8_PMU_L1I_TLB,
			[PERF_COUNT_HW_CACHE_ITLB][PERF_COUNT_HW_CACHE_OP_READ][PERF_COUNT_HW_CACHE_RESULT_MISS]=ARMV8_PMU_L1I_TLB_MISS,
			[PERF_COUNT_HW_CACHE_BPU][PERF_COUNT_HW_CACHE_OP_READ][PERF_COUNT_HW_CACHE_RESULT_ACCESS]=ARMV8_PMU_BR_PRED,
			[PERF_COUNT_HW_CACHE_BPU][PERF_COUNT_HW_CACHE_OP_READ][PERF_COUNT_HW_CACHE_RESULT_MISS]=ARMV8_PMU_BR_MISS,
		};
		unsigned op=(config>>8)&0xff,result=(config>>16)&0xff;
		event->config=cache[id][op][result];
		{
			uint16_t model_event=armv8_model_cache_event(id,op,result);
			if(model_event)event->config=model_event;
		}
	}
	if(!event->config)RET(EOPNOTSUPP);
	filters:
	if(!(event->hw_flags&PERF_EVENT_HW_CYCLE)&&
		(event->config&ARMV8_PMU_EVENT_MASK)<64&&
		!(supported&BIT(event->config&ARMV8_PMU_EVENT_MASK)))
		RET(EOPNOTSUPP);
	if(event->attr.flags&PERF_ATTR_EXCLUDE_IDLE)RET(EOPNOTSUPP);
	if(event->attr.flags&PERF_ATTR_EXCLUDE_KERNEL)event->config|=ARMV8_PMU_EXCLUDE_EL1;
	if(event->attr.flags&PERF_ATTR_EXCLUDE_USER)event->config|=ARMV8_PMU_EXCLUDE_EL0;
	if(!(event->attr.flags&PERF_ATTR_EXCLUDE_HV))event->config|=ARMV8_PMU_INCLUDE_EL2;
	if(event->period&&!(event->hw_flags&PERF_EVENT_HW_COUNTER_64)&&
		event->period>UINT32_MAX)RET(ERANGE);
	return 0;
}

static uint64_t armv8_counter_mask(unsigned index){
	return index==ARMV8_PMU_CYCLE_INDEX?ARMV8_PMCNTEN_CYCLE:BIT(index);
}

static uint64_t armv8_event_width_mask(const perf_event*event){
	return event->hw_flags&PERF_EVENT_HW_COUNTER_64?UINT64_MAX:UINT32_MAX;
}

static uint64_t armv8_event_read_locked(perf_event*event){
	cpu*c=cpu_get_current();
	uint64_t now,delta;
	if(!c||c->index>=ARRAYLEN(arm_pmu_events)||event->index<0)return event->count;
	now=pmu_read_counter((unsigned)event->index);
	if(event->index==ARMV8_PMU_CYCLE_INDEX)
		delta=(now-event->last_count)&armv8_event_width_mask(event);
	else delta=(uint32_t)now-(uint32_t)event->last_count;
	event->count+=delta;
	event->last_count=now;
	return event->count;
}

static uint64_t armv8_event_read(perf_event*event){
	uint64_t value;
	uintn_t flags=spinlock_lock_irqsave(&arm_pmu_perf.lock);
	value=armv8_event_read_locked(event);
	spinlock_unlock_irqrestore(&arm_pmu_perf.lock,flags);
	return value;
}

static int armv8_event_init(perf_event*event){
	return armv8_map_event(event);
}

static int armv8_event_add(perf_event*event,unsigned flags){
	cpu*c=cpu_get_current();
	unsigned i,start=0,end=arm_pmu_current_counters();
	uintn_t irq_flags;
	(void)flags;
	if(!c||c->index>=ARRAYLEN(arm_pmu_events))RET(ENODEV);
	irq_flags=spinlock_lock_irqsave(&arm_pmu_perf.lock);
	if(event->hw_flags&PERF_EVENT_HW_CYCLE){
		if(arm_pmu_used[c->index]&BIT(ARMV8_PMU_CYCLE_INDEX)){
			spinlock_unlock_irqrestore(&arm_pmu_perf.lock,irq_flags);
			RET(EBUSY);
		}
		i=ARMV8_PMU_CYCLE_INDEX;
	}else{
		for(i=start;i<end;i++)if(!(arm_pmu_used[c->index]&BIT(i)))break;
		if(i==end){spinlock_unlock_irqrestore(&arm_pmu_perf.lock,irq_flags);RET(EBUSY);}
	}
	arm_pmu_used[c->index]|=BIT(i);
	arm_pmu_events[c->index][i]=event;
	event->index=(int)i;
	event->cpu=c->index;
	pmu_disable_mask(armv8_counter_mask(i));
	pmu_disable_irq_mask(armv8_counter_mask(i));
	pmu_clear_overflow(armv8_counter_mask(i));
	pmu_write_type(i,event->config);
	pmu_write_counter(i,0);
	event->last_count=0;
	spinlock_unlock_irqrestore(&arm_pmu_perf.lock,irq_flags);
	return 0;
}

static void armv8_event_del(perf_event*event,unsigned flags){
	cpu*c=cpu_get_current();
	uintn_t irq_flags;
	(void)flags;
	if(!c||event->index<0||c->index>=ARRAYLEN(arm_pmu_events))return;
	irq_flags=spinlock_lock_irqsave(&arm_pmu_perf.lock);
	pmu_disable_mask(armv8_counter_mask((unsigned)event->index));
	pmu_disable_irq_mask(armv8_counter_mask((unsigned)event->index));
	pmu_clear_overflow(armv8_counter_mask((unsigned)event->index));
	arm_pmu_events[c->index][event->index]=NULL;
	arm_pmu_used[c->index]&=~BIT((unsigned)event->index);
	if(event->index==ARMV8_PMU_CYCLE_INDEX)pmu_enable_cycle();
	spinlock_unlock_irqrestore(&arm_pmu_perf.lock,irq_flags);
}

static void armv8_event_start(perf_event*event,unsigned flags){
	uint64_t mask=armv8_counter_mask((unsigned)event->index);
	uintn_t irq_flags=spinlock_lock_irqsave(&arm_pmu_perf.lock);
	(void)flags;
	if(event->index==ARMV8_PMU_CYCLE_INDEX)
		pmu_write_cycle_filter(event->config);
	else pmu_write_type((unsigned)event->index,event->config);
	if(event->period){
		uint64_t preload=event->index==ARMV8_PMU_CYCLE_INDEX?
				(0-event->period)&armv8_event_width_mask(event):
				0-(uint32_t)event->period;
		pmu_write_counter((unsigned)event->index,preload);
		event->last_count=preload;
		pmu_enable_irq_mask(mask);
	}
	if(event->index==ARMV8_PMU_CYCLE_INDEX)pmu_enable_cycle();
	else pmu_enable_mask(mask);
	spinlock_unlock_irqrestore(&arm_pmu_perf.lock,irq_flags);
}

static void armv8_event_stop(perf_event*event,unsigned flags){
	uint64_t mask=armv8_counter_mask((unsigned)event->index);
	uintn_t irq_flags=spinlock_lock_irqsave(&arm_pmu_perf.lock);
	(void)flags;
	pmu_disable_mask(mask);
	pmu_disable_irq_mask(mask);
	pmu_clear_overflow(mask);
	armv8_event_read_locked(event);
	spinlock_unlock_irqrestore(&arm_pmu_perf.lock,irq_flags);
}

static void armv8_event_reset(perf_event*event){
	uintn_t flags=spinlock_lock_irqsave(&arm_pmu_perf.lock);
	if(event->index>=0)pmu_write_counter((unsigned)event->index,0);
	event->count=0;
	event->last_count=0;
	spinlock_unlock_irqrestore(&arm_pmu_perf.lock,flags);
}

static bool armv8_pmu_irq(unsigned irq,void*arg){
	(void)irq;(void)arg;
	return perf_pmu_handle_irq(&arm_pmu_perf);
}

static bool armv8_perf_irq(perf_pmu*pmu){
	cpu*c=cpu_get_current();
	perf_event *pending[ARMV8_PMU_CYCLE_INDEX+1];
	uint64_t status;
	unsigned i,pending_count=0;
	bool handled=true;
	(void)pmu;
	status=pmu_read_overflow();
	if(!status)return false;
	pmu_clear_overflow(status);
	__atomic_add_fetch(&arm_pmu_overflows,1,__ATOMIC_RELAXED);
	if(!c||c->index>=ARRAYLEN(arm_pmu_events))return true;
	spinlock_lock(&arm_pmu_perf.lock);
	for(i=0;i<=ARMV8_PMU_CYCLE_INDEX;i++){
		perf_event*event=arm_pmu_events[c->index][i];
		if(!event||(status&armv8_counter_mask(i))==0)continue;
		armv8_event_read_locked(event);
		if(event->period){
				uint64_t preload=i==ARMV8_PMU_CYCLE_INDEX?
					(0-event->period)&armv8_event_width_mask(event):
					0-(uint32_t)event->period;
			pmu_write_counter(i,preload);
			event->last_count=preload;
		}
		pending[pending_count++]=event;
	}
	spinlock_unlock(&arm_pmu_perf.lock);
	for(i=0;i<pending_count;i++)perf_event_overflow(pending[i]);
	return handled;
}

static const perf_pmu_ops armv8_perf_ops={
	.event_init=armv8_event_init,
	.add=armv8_event_add,
	.del=armv8_event_del,
	.start=armv8_event_start,
	.stop=armv8_event_stop,
	.read=armv8_event_read,
	.reset=armv8_event_reset,
	.handle_irq=armv8_perf_irq,
};

static int arm_pmu_irq_affinity(device*dev,unsigned index,unsigned irq){
	of_phandle_args target;
	cpu*c;
	unsigned i;
	if(of_parse_phandle_with_fixed_args(
		&dev->of,"interrupt-affinity",0,(int)index,&target)!=0)return 0;
	for(i=0;i<ARRAYLEN(cpus_virt_map);i++){
		c=cpus_virt_map[i];
		if(!c||c->of.node!=target.node.node||
			of_node_get_fdt(&c->of)!=of_node_get_fdt(&target.node))continue;
		return irq<IRQ_SPI_BASE?0:irq_set_affinity(irq,BIT(c->index));
	}
	return ENODEV;
}

static void arm_pmu_unregister_irqs(void){
	unsigned i;
	for(i=0;i<arm_pmu_irq_count;i++)if(arm_pmu_irqs[i].registered){
		irq_unregister_handler(arm_pmu_irqs[i].irq,armv8_pmu_irq,
			&arm_pmu_irqs[i]);
		arm_pmu_irqs[i].registered=false;
	}
	arm_pmu_irq_count=0;
}

static int arm_pmu_register_irqs(device*dev){
	unsigned i,irq;
	irq_type type;
	int r;
	if(!irq_is_ready())return EPROBE_DEFER;
	for(i=0;i<ARRAYLEN(arm_pmu_irqs);i++){
		r=of_irq_get(&dev->of,(int)i,&irq,&type);
		if(r==ENOENT)break;
		if(r)goto fail;
		arm_pmu_irqs[i].irq=irq;
		if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(irq,type))!=0)goto fail;
		if((r=arm_pmu_irq_affinity(dev,i,irq))!=0&&r!=ENOTSUP)goto fail;
		if((r=irq_register(irq,armv8_pmu_irq,&arm_pmu_irqs[i],
			"arm-pmuv3"))!=0)goto fail;
		arm_pmu_irqs[i].registered=true;
		arm_pmu_irq_count=i+1;
	}
	return 0;
	fail:
	arm_pmu_irq_count=i+1;
	arm_pmu_unregister_irqs();
	return r;
}

int pmu_selftest(void){
	struct perf_event_attr attr={
		.type=PERF_TYPE_HARDWARE,
		.size=sizeof(attr),
		.config=PERF_COUNT_HW_CPU_CYCLES,
		.flags=PERF_ATTR_DISABLED,
	};
	perf_event event;
	uint64_t before,after;
	unsigned i;
	int r;
	if(!arm_pmu_present)RET(ENODEV);
	if((r=perf_event_init(&event,&attr,&arm_pmu_perf))!=0)return r;
	if((r=perf_event_add(&event,0))!=0)return r;
	if((r=perf_event_start(&event,0))!=0)goto delete;
	before=perf_event_read(&event);
	for(i=0;i<1000;i++)__asm__ volatile("nop");
	after=perf_event_read(&event);
	r=after>before?0:EIO;
	perf_event_stop(&event,0);
	delete:perf_event_del(&event,0);
	return r;
}

static int arm_pmu_probe(device*dev){
	uint64_t dfr0,version,pmcr,pmceid0,pmceid1;
	int r;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	dev_debug(dev,"probing ARM PMUv3");
	arm_pmu_model=dev->of.match&&dev->of.match->data?
		*(const enum armv8_pmu_model*)dev->of.match->data:
		ARMV8_PMU_GENERIC;
	__asm__ volatile("mrs %0, id_aa64dfr0_el1":"=r"(dfr0));
	version=(dfr0>>8)&0xf;
	if(unlikely(version==0xf||version==0))RET(ENODEV);
	pmcr=pmu_read_pmcr();
	__asm__ volatile("mrs %0, pmceid0_el0":"=r"(pmceid0));
	__asm__ volatile("mrs %0, pmceid1_el0":"=r"(pmceid1));
	arm_pmu_supported_events=(pmceid0&0xffffffff)|((pmceid1&0xffffffff)<<32);
	arm_pmu_counters=(unsigned)((pmcr>>ARMV8_PMCR_N_SHIFT)&ARMV8_PMCR_N_MASK);
	if(unlikely(arm_pmu_counters>ARMV8_PMU_MAX_GENERAL))arm_pmu_counters=ARMV8_PMU_MAX_GENERAL;
	if(unlikely(!arm_pmu_counters))RET(ENODEV);
	arm_pmu_present=true;
	pmu_write_pmcr((pmcr|ARMV8_PMCR_P|ARMV8_PMCR_C|ARMV8_PMCR_LC)&
		~ARMV8_PMCR_E);
	arm_pmu_cycle_width=(pmu_read_pmcr()&ARMV8_PMCR_LC)?64:32;
	pmu_disable_mask(~0ULL);
	pmu_disable_irq_mask(~0ULL);
	pmu_clear_overflow(~0ULL);
	memzero(arm_pmu_events,sizeof(arm_pmu_events));
	memzero(arm_pmu_used,sizeof(arm_pmu_used));
	memzero(arm_pmu_cpu,sizeof(arm_pmu_cpu));
	memzero(arm_pmu_irqs,sizeof(arm_pmu_irqs));
	arm_pmu_irq_count=0;
	memzero(&arm_pmu_perf,sizeof(arm_pmu_perf));
	strncpy(arm_pmu_perf.name,"arm-pmuv3",sizeof(arm_pmu_perf.name)-1);
	arm_pmu_perf.counter_count=arm_pmu_counters+1;
	arm_pmu_perf.ops=&armv8_perf_ops;
	if((r=perf_pmu_register(&arm_pmu_perf))!=0){arm_pmu_present=false;return r;}
	if((r=arm_pmu_register_irqs(dev))!=0){
		perf_pmu_unregister(&arm_pmu_perf);
		arm_pmu_present=false;
		return r;
	}
	if(unlikely((r=arm_pmu_init_all_cpus())!=0)){
		arm_pmu_unregister_irqs();
		perf_pmu_unregister(&arm_pmu_perf);
		arm_pmu_present=false;
		return r;
	}
	dev_info(dev,"PMUv%"FMT_U64" with %u event counters%s",version,
		arm_pmu_counters,arm_pmu_irq_count?" and overflow IRQ":"; polling mode");
	return 0;
}

static const enum armv8_pmu_model model_a53=ARMV8_PMU_A53;
static const enum armv8_pmu_model model_a57=ARMV8_PMU_A57;
static const enum armv8_pmu_model model_a73=ARMV8_PMU_A73;

static of_match arm_pmu_of_match[]={
	{"arm,armv8-pmuv3",NULL},
	{"arm,cortex-a35-pmu",NULL},
	{"arm,cortex-a53-pmu",&model_a53},
	{"arm,cortex-a55-pmu",NULL},
	{"arm,cortex-a57-pmu",&model_a57},
	{"arm,cortex-a72-pmu",&model_a57},
	{"arm,cortex-a73-pmu",&model_a73},
	{"arm,cortex-a75-pmu",&model_a73},
	{"arm,cortex-a76-pmu",NULL},
	{"arm,cortex-a77-pmu",NULL},
	{"arm,cortex-a78-pmu",NULL},
	{NULL,NULL},
};

static driver arm_pmu_driver={
	.id="arm-pmuv3",
	.name="ARM Performance Monitor Unit v3",
	.type=DRIVER_GENERIC,
	.features={.irq=true},
	.probe=arm_pmu_probe,
	.of=arm_pmu_of_match,
};

REGISTER_DRIVER(arm_pmu_driver);

#else
bool pmu_available(void){return false;}
unsigned pmu_counter_count(void){return 0;}
uint64_t pmu_cycle_read(void){return 0;}
void pmu_init_cpu(void){}
int pmu_selftest(void){RET(ENOTSUP);}
#endif
