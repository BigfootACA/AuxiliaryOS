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

static bool arm_pmu_present;
static unsigned arm_pmu_counters;
static int arm_pmu_irq=-1;
static uint64_t arm_pmu_supported_events;
static perf_pmu arm_pmu_perf;
static volatile uint64_t arm_pmu_overflows;
static volatile bool arm_pmu_cpu_ready[PAGE_SIZE/sizeof(cpu*)];
static perf_event *arm_pmu_events[PAGE_SIZE/sizeof(cpu*)][ARMV8_PMU_CYCLE_INDEX+1];
static uint64_t arm_pmu_used[PAGE_SIZE/sizeof(cpu*)];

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
	__asm__ volatile("msr pmccntr_el0, %0\nisb"::"r"(value):"memory");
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
	if(index>=arm_pmu_counters)return 0;
	switch(index){ARMV8_PMU_REG_CASES(ARMV8_READ_COUNTER_CASE,uint64_t)default:break;}
	return value;
}

static void pmu_write_counter(unsigned index,uint64_t value){
	if(index==ARMV8_PMU_CYCLE_INDEX){pmu_write_cycle(value);return;}
	if(index>=arm_pmu_counters)return;
	switch(index){ARMV8_PMU_REG_CASES(ARMV8_WRITE_COUNTER_CASE,uint64_t)default:break;}
}

static void pmu_write_type(unsigned index,uint64_t value){
	if(index>=arm_pmu_counters)return;
	value&=ARMV8_PMU_EVENT_MASK|ARMV8_PMU_EXCLUDE_EL1|
		ARMV8_PMU_EXCLUDE_EL0|ARMV8_PMU_INCLUDE_EL2|ARMV8_PMU_EXCLUDE_EL3;
	switch(index){ARMV8_PMU_REG_CASES(ARMV8_WRITE_TYPE_CASE,uint64_t)default:break;}
}

bool pmu_available(void){return arm_pmu_present;}
unsigned pmu_counter_count(void){return arm_pmu_present?arm_pmu_counters:0;}
uint64_t pmu_cycle_read(void){return arm_pmu_present?pmu_read_cycle():0;}

void pmu_init_cpu(void){
	uint64_t pmcr;
	if(unlikely(!arm_pmu_present))return;
	pmcr=pmu_read_pmcr();
	pmu_disable_mask(~0ULL);
	pmu_disable_irq_mask(~0ULL);
	pmu_clear_overflow(~0ULL);
	pmu_write_pmcr(pmcr|ARMV8_PMCR_E|ARMV8_PMCR_LC);
	pmu_enable_cycle();
	if(arm_pmu_irq>=0){
		irq_enable((unsigned)arm_pmu_irq);
	}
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
		c->todo=arm_pmu_init_cpu_work;
	}
	arm_pmu_init_cpu_work(current);
	cpu_send();
	deadline=timer_read_milliseconds()+1000;
	for(i=0;i<ARRAYLEN(cpus_virt_map);i++){
		c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING||c==current)continue;
		while(!arm_pmu_cpu_ready[i]){
			if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
			cpu_relax();
		}
	}
	return 0;
}

static int armv8_map_event(perf_event*event){
	uint64_t config=event->attr.config;
	unsigned id;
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
		if(config==PERF_COUNT_HW_BRANCH_INSTRUCTIONS&&
			!(arm_pmu_supported_events&BIT(event->config))){
			if(arm_pmu_supported_events&BIT(0x0c))event->config=0x0c;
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
	}
	if(!event->config)RET(EOPNOTSUPP);
	filters:
	if((event->config&ARMV8_PMU_EVENT_MASK)<64&&
		(event->config&ARMV8_PMU_EVENT_MASK)!=0&&
		!(arm_pmu_supported_events&BIT(event->config&ARMV8_PMU_EVENT_MASK)))
		RET(EOPNOTSUPP);
	if(event->attr.flags&PERF_ATTR_EXCLUDE_KERNEL)event->config|=ARMV8_PMU_EXCLUDE_EL1;
	if(event->attr.flags&PERF_ATTR_EXCLUDE_USER)event->config|=ARMV8_PMU_EXCLUDE_EL0;
	if(!(event->attr.flags&PERF_ATTR_EXCLUDE_HV))event->config|=ARMV8_PMU_INCLUDE_EL2;
	return 0;
}

static uint64_t armv8_counter_mask(unsigned index){
	return index==ARMV8_PMU_CYCLE_INDEX?ARMV8_PMCNTEN_CYCLE:BIT(index);
}

static uint64_t armv8_event_read_locked(perf_event*event){
	cpu*c=cpu_get_current();
	uint64_t now,delta;
	if(!c||c->index>=ARRAYLEN(arm_pmu_events)||event->index<0)return event->count;
	now=pmu_read_counter((unsigned)event->index);
	if(event->index==ARMV8_PMU_CYCLE_INDEX)delta=now-event->last_count;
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
	unsigned i,start=0,end=arm_pmu_counters;
	uintn_t irq_flags;
	(void)flags;
	if(!c||c->index>=ARRAYLEN(arm_pmu_events))RET(ENODEV);
	irq_flags=spinlock_lock_irqsave(&arm_pmu_perf.lock);
	if(event->config==ARMV8_PMU_CYCLE_EVENT&&
		!(arm_pmu_used[c->index]&BIT(ARMV8_PMU_CYCLE_INDEX))){
		i=ARMV8_PMU_CYCLE_INDEX;
	}else{
		for(i=start;i<end;i++)if(!(arm_pmu_used[c->index]&BIT(i)))break;
		if(i==end){spinlock_unlock_irqrestore(&arm_pmu_perf.lock,irq_flags);RET(EBUSY);}
	}
	arm_pmu_used[c->index]|=BIT(i);
	arm_pmu_events[c->index][i]=event;
	event->index=(int)i;
	event->cpu=c->index;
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
	spinlock_unlock_irqrestore(&arm_pmu_perf.lock,irq_flags);
}

static void armv8_event_start(perf_event*event,unsigned flags){
	uint64_t mask=armv8_counter_mask((unsigned)event->index);
	uintn_t irq_flags=spinlock_lock_irqsave(&arm_pmu_perf.lock);
	(void)flags;
	pmu_write_type((unsigned)event->index,event->config);
	if(event->period){
		uint64_t preload=event->index==ARMV8_PMU_CYCLE_INDEX?
			0-event->period:0-(uint32_t)event->period;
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
	arm_pmu_overflows++;
	if(!c||c->index>=ARRAYLEN(arm_pmu_events))return true;
	spinlock_lock(&arm_pmu_perf.lock);
	for(i=0;i<=ARMV8_PMU_CYCLE_INDEX;i++){
		perf_event*event=arm_pmu_events[c->index][i];
		if(!event||(status&armv8_counter_mask(i))==0)continue;
		armv8_event_read_locked(event);
		if(event->period){
			uint64_t preload=i==ARMV8_PMU_CYCLE_INDEX?
				0-event->period:0-(uint32_t)event->period;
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

int pmu_selftest(void){
	uint64_t before,after;
	unsigned i;
	if(!arm_pmu_present)RET(ENODEV);
	before=pmu_cycle_read();
	for(i=0;i<1000;i++)__asm__ volatile("nop");
	after=pmu_cycle_read();
	return after>before?0:EIO;
}

static int arm_pmu_probe(device*dev){
	uint64_t dfr0,version,pmcr,pmceid0,pmceid1;
	unsigned irq;
	irq_type type;
	int r;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	dev_debug(dev,"probing ARM PMUv3");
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
	pmu_write_pmcr((pmcr|ARMV8_PMCR_P|ARMV8_PMCR_C)&~ARMV8_PMCR_E);
	pmu_disable_mask(~0ULL);
	pmu_disable_irq_mask(~0ULL);
	pmu_clear_overflow(~0ULL);
	memzero(arm_pmu_events,sizeof(arm_pmu_events));
	memzero(arm_pmu_used,sizeof(arm_pmu_used));
	memzero(&arm_pmu_perf,sizeof(arm_pmu_perf));
	strncpy(arm_pmu_perf.name,"arm-pmuv3",sizeof(arm_pmu_perf.name)-1);
	arm_pmu_perf.counter_count=arm_pmu_counters+1;
	arm_pmu_perf.ops=&armv8_perf_ops;
	if((r=perf_pmu_register(&arm_pmu_perf))!=0){arm_pmu_present=false;return r;}
	r=of_irq_get(&dev->of,0,&irq,&type);
	if(!r&&irq_is_ready()){
		if(type!=IRQ_TYPE_NONE)irq_set_type(irq,type);
		r=irq_register(irq,armv8_pmu_irq,NULL,"arm-pmuv3");
		if(unlikely(r)){perf_pmu_unregister(&arm_pmu_perf);arm_pmu_present=false;return r;}
		arm_pmu_irq=(int)irq;
	}
	if(unlikely((r=arm_pmu_init_all_cpus())!=0)){
		if(arm_pmu_irq>=0)irq_unregister_handler((unsigned)arm_pmu_irq,armv8_pmu_irq,NULL);
		arm_pmu_irq=-1;
		perf_pmu_unregister(&arm_pmu_perf);
		arm_pmu_present=false;
		return r;
	}
	dev_info(dev,"PMUv%"FMT_U64" with %u event counters%s",version,
		arm_pmu_counters,arm_pmu_irq>=0?" and overflow IRQ":"; polling mode");
	return 0;
}

static of_match arm_pmu_of_match[]={
	{"arm,armv8-pmuv3",NULL},
	{NULL,NULL},
};

static driver arm_pmu_driver={
	.id="arm-pmuv3",
	.name="ARM Performance Monitor Unit v3",
	.type=DRIVER_GENERIC,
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
