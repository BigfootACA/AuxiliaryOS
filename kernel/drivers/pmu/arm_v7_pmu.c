/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARMv7 PMUv1/PMUv2 support adapted from Linux drivers/perf/arm_v7_pmu.c.
 */

#define TAG "armv7-pmu"
#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/kernel.h>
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

#if defined(__arm__)

#define ARMV7_PMU_MAX_GENERAL 31
#define ARMV7_PMU_CYCLE_INDEX 31
#define ARMV7_PMU_MAX_IRQS    8
#define ARMV7_PMCR_E          BIT(0)
#define ARMV7_PMCR_P          BIT(1)
#define ARMV7_PMCR_C          BIT(2)
#define ARMV7_PMCR_N_SHIFT    11
#define ARMV7_PMCR_N_MASK     0x1f
#define ARMV7_PMCR_WRITE_MASK 0x3f
#define ARMV7_CYCLE_MASK      BIT(31)
#define ARMV7_EVENT_MASK      0xff
#define ARMV7_EXCLUDE_PL1     BIT(31)
#define ARMV7_EXCLUDE_USER    BIT(30)
#define ARMV7_INCLUDE_HYP     BIT(27)

#define ARMV7_EVENT_L1I_MISS        0x01
#define ARMV7_EVENT_ITLB_MISS       0x02
#define ARMV7_EVENT_L1D_MISS        0x03
#define ARMV7_EVENT_L1D_ACCESS      0x04
#define ARMV7_EVENT_DTLB_MISS       0x05
#define ARMV7_EVENT_INSTRUCTIONS    0x08
#define ARMV7_EVENT_BRANCH          0x0c
#define ARMV7_EVENT_BRANCH_MISS     0x10
#define ARMV7_EVENT_CLOCKS          0x11
#define ARMV7_EVENT_BRANCH_PRED     0x12
#define ARMV7_EVENT_L1I_ACCESS      0x14
#define ARMV7_EVENT_L2_ACCESS       0x16
#define ARMV7_EVENT_L2_MISS         0x17
#define ARMV7_EVENT_BUS_CYCLES      0x1d
#define ARMV7_EVENT_CPU_CYCLES      0xff

enum armv7_pmu_model {
	ARMV7_PMU_A5,
	ARMV7_PMU_A7,
	ARMV7_PMU_A8,
	ARMV7_PMU_A9,
	ARMV7_PMU_A12,
	ARMV7_PMU_A15,
	ARMV7_PMU_A17,
};

struct armv7_irq_entry {
	unsigned irq;
	unsigned cpu;
	bool registered;
};

static bool armv7_present;
static bool armv7_has_filter;
static unsigned armv7_counters;
static enum armv7_pmu_model armv7_model;
static perf_pmu armv7_perf;
static struct armv7_irq_entry armv7_irqs[ARMV7_PMU_MAX_IRQS];
static unsigned armv7_irq_count;
static volatile bool armv7_cpu_ready[PAGE_SIZE/sizeof(cpu*)];
static volatile uint64_t armv7_overflows;
static perf_event *armv7_events[PAGE_SIZE/sizeof(cpu*)][ARMV7_PMU_CYCLE_INDEX+1];
static uint32_t armv7_used[PAGE_SIZE/sizeof(cpu*)];
static unsigned armv7_cpu_counters[PAGE_SIZE/sizeof(cpu*)];

static unsigned armv7_current_counters(void){
	cpu*c=cpu_get_current();
	if(c&&c->index<ARRAYLEN(armv7_cpu_counters)&&armv7_cpu_counters[c->index])
		return armv7_cpu_counters[c->index];
	return armv7_counters;
}

static inline uint32_t armv7_read_pmcr(void){
	uint32_t value;
	__asm__ volatile("mrc p15, 0, %0, c9, c12, 0":"=r"(value));
	return value;
}

static inline void armv7_write_pmcr(uint32_t value){
	value&=ARMV7_PMCR_WRITE_MASK;
	__asm__ volatile("isb\nmcr p15, 0, %0, c9, c12, 0"::"r"(value):"memory");
}

static inline void armv7_select_counter(unsigned index){
	__asm__ volatile("mcr p15, 0, %0, c9, c12, 5\nisb"::"r"(index):"memory");
}

static inline uint32_t armv7_read_counter(unsigned index){
	uint32_t value;
	if(index==ARMV7_PMU_CYCLE_INDEX)
		__asm__ volatile("mrc p15, 0, %0, c9, c13, 0":"=r"(value));
	else{
		armv7_select_counter(index);
		__asm__ volatile("mrc p15, 0, %0, c9, c13, 2":"=r"(value));
	}
	return value;
}

static inline void armv7_write_counter(unsigned index,uint32_t value){
	if(index==ARMV7_PMU_CYCLE_INDEX)
		__asm__ volatile("mcr p15, 0, %0, c9, c13, 0"::"r"(value):"memory");
	else{
		armv7_select_counter(index);
		__asm__ volatile("mcr p15, 0, %0, c9, c13, 2"::"r"(value):"memory");
	}
}

static inline void armv7_write_type(unsigned index,uint32_t value){
	if(index==ARMV7_PMU_CYCLE_INDEX)return;
	armv7_select_counter(index);
	value&=ARMV7_EVENT_MASK|ARMV7_EXCLUDE_PL1|ARMV7_EXCLUDE_USER|ARMV7_INCLUDE_HYP;
	__asm__ volatile("mcr p15, 0, %0, c9, c13, 1"::"r"(value):"memory");
}

static inline void armv7_write_cycle_filter(uint32_t value){
	if(!armv7_has_filter)return;
	value&=ARMV7_EXCLUDE_PL1|ARMV7_EXCLUDE_USER|ARMV7_INCLUDE_HYP;
	__asm__ volatile("mcr p15, 0, %0, c14, c15, 7\nisb"::"r"(value):"memory");
}

static inline void armv7_enable_counter(unsigned index){
	uint32_t mask=BIT(index);
	__asm__ volatile("mcr p15, 0, %0, c9, c12, 1"::"r"(mask):"memory");
}

static inline void armv7_disable_counter(unsigned index){
	uint32_t mask=BIT(index);
	__asm__ volatile("mcr p15, 0, %0, c9, c12, 2\nisb"::"r"(mask):"memory");
}

static inline void armv7_enable_irq_counter(unsigned index){
	uint32_t mask=BIT(index);
	__asm__ volatile("mcr p15, 0, %0, c9, c14, 1"::"r"(mask):"memory");
}

static inline void armv7_disable_irq_counter(unsigned index){
	uint32_t mask=BIT(index);
	__asm__ volatile("mcr p15, 0, %0, c9, c14, 2\nisb"::"r"(mask):"memory");
}

static inline uint32_t armv7_getreset_overflow(void){
	uint32_t value;
	__asm__ volatile("mrc p15, 0, %0, c9, c12, 3":"=r"(value));
	__asm__ volatile("mcr p15, 0, %0, c9, c12, 3"::"r"(value):"memory");
	return value;
}

static inline void armv7_clear_overflow(unsigned index){
	uint32_t mask=BIT(index);
	__asm__ volatile("mcr p15, 0, %0, c9, c12, 3\nisb"::"r"(mask):"memory");
}

bool pmu_available(void){return armv7_present;}
unsigned pmu_counter_count(void){return armv7_present?armv7_current_counters():0;}
uint64_t pmu_cycle_read(void){return armv7_present?armv7_read_counter(ARMV7_PMU_CYCLE_INDEX):0;}

void pmu_init_cpu(void){
	cpu*c;
	uint32_t pmcr;
	unsigned counters,i;
	if(!armv7_present)return;
	c=cpu_get_current();
	pmcr=armv7_read_pmcr();
	counters=(pmcr>>ARMV7_PMCR_N_SHIFT)&ARMV7_PMCR_N_MASK;
	if(counters>ARMV7_PMU_MAX_GENERAL)counters=ARMV7_PMU_MAX_GENERAL;
	if(c&&c->index<ARRAYLEN(armv7_cpu_counters))
		armv7_cpu_counters[c->index]=counters;
	for(i=0;i<counters;i++){
		armv7_disable_counter(i);
		armv7_disable_irq_counter(i);
		armv7_clear_overflow(i);
	}
	armv7_disable_counter(ARMV7_PMU_CYCLE_INDEX);
	armv7_disable_irq_counter(ARMV7_PMU_CYCLE_INDEX);
	armv7_clear_overflow(ARMV7_PMU_CYCLE_INDEX);
	armv7_write_pmcr(ARMV7_PMCR_P|ARMV7_PMCR_C);
	armv7_write_cycle_filter(0);
	armv7_write_pmcr(ARMV7_PMCR_E);
	armv7_enable_counter(ARMV7_PMU_CYCLE_INDEX);
	for(i=0;i<armv7_irq_count;i++)if(armv7_irqs[i].registered)
		irq_enable(armv7_irqs[i].irq);
}

static int armv7_init_cpu_work(void*arg){
	cpu*c=arg;
	if(!c||c->index>=ARRAYLEN(armv7_cpu_ready))return EINVAL;
	pmu_init_cpu();
	mem_barrier();
	armv7_cpu_ready[c->index]=true;
	return 0;
}

static int armv7_init_all_cpus(void){
	cpu*c,*current=cpu_get_current();
	uint64_t deadline;
	unsigned i;
	if(!current)return ENODEV;
	memzero((void*)armv7_cpu_ready,sizeof(armv7_cpu_ready));
	for(i=0;i<ARRAYLEN(cpus_virt_map);i++){
		c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING||c==current)continue;
		if(c->todo)return EBUSY;
	}
	for(i=0;i<ARRAYLEN(cpus_virt_map);i++){
		c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING||c==current)continue;
		c->todo=armv7_init_cpu_work;
	}
	armv7_init_cpu_work(current);
	cpu_send();
	deadline=timer_read_milliseconds()+1000;
	for(i=0;i<ARRAYLEN(cpus_virt_map);i++){
		c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING)continue;
		while(!armv7_cpu_ready[i]){
			if(timer_read_milliseconds()>=deadline){
				for(unsigned j=0;j<ARRAYLEN(cpus_virt_map);j++){
					c=cpus_virt_map[j];
					if(c&&c->todo==armv7_init_cpu_work)c->todo=NULL;
				}
				return ETIMEDOUT;
			}
			cpu_relax();
		}
	}
	return 0;
}

static bool armv7_model_filtered(void){
	return armv7_model==ARMV7_PMU_A7||armv7_model==ARMV7_PMU_A12||
		armv7_model==ARMV7_PMU_A15||armv7_model==ARMV7_PMU_A17;
}

static uint32_t armv7_hw_event(unsigned id){
	switch(id){
		case PERF_COUNT_HW_CPU_CYCLES:return ARMV7_EVENT_CPU_CYCLES;
		case PERF_COUNT_HW_INSTRUCTIONS:
			return armv7_model==ARMV7_PMU_A9?0x68:ARMV7_EVENT_INSTRUCTIONS;
		case PERF_COUNT_HW_CACHE_REFERENCES:return ARMV7_EVENT_L1D_ACCESS;
		case PERF_COUNT_HW_CACHE_MISSES:return ARMV7_EVENT_L1D_MISS;
		case PERF_COUNT_HW_BRANCH_INSTRUCTIONS:
			return armv7_model==ARMV7_PMU_A12||armv7_model==ARMV7_PMU_A15||
				armv7_model==ARMV7_PMU_A17?0x76:ARMV7_EVENT_BRANCH;
		case PERF_COUNT_HW_BRANCH_MISSES:return ARMV7_EVENT_BRANCH_MISS;
		case PERF_COUNT_HW_BUS_CYCLES:
			return armv7_model==ARMV7_PMU_A5||armv7_model==ARMV7_PMU_A8||
				armv7_model==ARMV7_PMU_A9?0:ARMV7_EVENT_BUS_CYCLES;
		case PERF_COUNT_HW_STALLED_CYCLES_FRONTEND:
			if(armv7_model==ARMV7_PMU_A8)return 0x56;
			if(armv7_model==ARMV7_PMU_A9)return 0x60;
			return 0;
		case PERF_COUNT_HW_STALLED_CYCLES_BACKEND:
			return armv7_model==ARMV7_PMU_A9?0x66:0;
		default:return 0;
	}
}

static uint32_t armv7_cache_event(unsigned cache,unsigned op,unsigned result){
	if(cache>=PERF_COUNT_HW_CACHE_MAX||op>=PERF_COUNT_HW_CACHE_OP_MAX||
		result>=PERF_COUNT_HW_CACHE_RESULT_MAX)return 0;
	switch(cache){
		case PERF_COUNT_HW_CACHE_L1D:
			if(op==PERF_COUNT_HW_CACHE_OP_PREFETCH){
				if(armv7_model!=ARMV7_PMU_A5)return 0;
				return result?0xc3:0xc2;
			}
			if(armv7_model==ARMV7_PMU_A12){
				if(result)return ARMV7_EVENT_L1D_MISS;
				return op==PERF_COUNT_HW_CACHE_OP_WRITE?0x41:0x40;
			}
			if(armv7_model==ARMV7_PMU_A15){
				if(result)return op==PERF_COUNT_HW_CACHE_OP_WRITE?0x43:0x42;
				return op==PERF_COUNT_HW_CACHE_OP_WRITE?0x41:0x40;
			}
			return result?ARMV7_EVENT_L1D_MISS:ARMV7_EVENT_L1D_ACCESS;
		case PERF_COUNT_HW_CACHE_L1I:
			if(op==PERF_COUNT_HW_CACHE_OP_PREFETCH){
				if(armv7_model!=ARMV7_PMU_A5)return 0;
				return result?0xc3:0xc2;
			}
			if(op!=PERF_COUNT_HW_CACHE_OP_READ)return 0;
			if(result)return ARMV7_EVENT_L1I_MISS;
			if(armv7_model==ARMV7_PMU_A9)return 0;
			return armv7_model==ARMV7_PMU_A8?0x50:ARMV7_EVENT_L1I_ACCESS;
		case PERF_COUNT_HW_CACHE_LL:
			if(op==PERF_COUNT_HW_CACHE_OP_PREFETCH)return 0;
			if(armv7_model==ARMV7_PMU_A8)return result?0x44:0x43;
			if(armv7_model==ARMV7_PMU_A9||armv7_model==ARMV7_PMU_A5)return 0;
			if(armv7_model==ARMV7_PMU_A12){
				if(result)return ARMV7_EVENT_L2_MISS;
				return op==PERF_COUNT_HW_CACHE_OP_WRITE?0x51:0x50;
			}
			if(armv7_model==ARMV7_PMU_A15||armv7_model==ARMV7_PMU_A17){
				if(result)return op==PERF_COUNT_HW_CACHE_OP_WRITE?0x53:0x52;
				return op==PERF_COUNT_HW_CACHE_OP_WRITE?0x51:0x50;
			}
			return result?ARMV7_EVENT_L2_MISS:ARMV7_EVENT_L2_ACCESS;
		case PERF_COUNT_HW_CACHE_DTLB:
			return result&&op!=PERF_COUNT_HW_CACHE_OP_PREFETCH?ARMV7_EVENT_DTLB_MISS:0;
		case PERF_COUNT_HW_CACHE_ITLB:
			return result&&op!=PERF_COUNT_HW_CACHE_OP_PREFETCH?ARMV7_EVENT_ITLB_MISS:0;
		case PERF_COUNT_HW_CACHE_BPU:
			return op==PERF_COUNT_HW_CACHE_OP_PREFETCH?0:
				(result?ARMV7_EVENT_BRANCH_MISS:ARMV7_EVENT_BRANCH_PRED);
		default:return 0;
	}
}

static int armv7_event_init(perf_event*event){
	uint64_t config=event->attr.config;
	uint32_t mapped;
	event->hw_flags=0;
	if(event->attr.flags&PERF_ATTR_EXCLUDE_IDLE)RET(EOPNOTSUPP);
	if(event->attr.type==PERF_TYPE_RAW){
		if(config>ARMV7_EVENT_MASK)RET(EINVAL);
		mapped=(uint32_t)config;
	}else if(event->attr.type==PERF_TYPE_HARDWARE){
		if(config>=PERF_COUNT_HW_MAX||!(mapped=armv7_hw_event((unsigned)config)))
			RET(EOPNOTSUPP);
		if(config==PERF_COUNT_HW_CPU_CYCLES)
			event->hw_flags|=PERF_EVENT_HW_CYCLE;
	}else if(event->attr.type==PERF_TYPE_HW_CACHE){
		mapped=armv7_cache_event((unsigned)(config&0xff),
			(unsigned)((config>>8)&0xff),(unsigned)((config>>16)&0xff));
		if(!mapped)RET(EOPNOTSUPP);
	}else RET(EOPNOTSUPP);
	if((event->attr.flags&(PERF_ATTR_EXCLUDE_KERNEL|PERF_ATTR_EXCLUDE_USER|
		PERF_ATTR_EXCLUDE_HV))&&!armv7_has_filter)RET(EOPNOTSUPP);
	if(event->attr.flags&PERF_ATTR_EXCLUDE_KERNEL)mapped|=ARMV7_EXCLUDE_PL1;
	if(event->attr.flags&PERF_ATTR_EXCLUDE_USER)mapped|=ARMV7_EXCLUDE_USER;
	if(!(event->attr.flags&PERF_ATTR_EXCLUDE_HV))mapped|=ARMV7_INCLUDE_HYP;
	event->config=mapped;
	if(event->period>UINT32_MAX)RET(ERANGE);
	return 0;
}

static uint64_t armv7_event_read_locked(perf_event*event){
	uint32_t now=armv7_read_counter((unsigned)event->index);
	event->count+=(uint32_t)(now-(uint32_t)event->last_count);
	event->last_count=now;
	return event->count;
}

static uint64_t armv7_event_read(perf_event*event){
	uint64_t value;
	uintn_t flags=spinlock_lock_irqsave(&armv7_perf.lock);
	value=armv7_event_read_locked(event);
	spinlock_unlock_irqrestore(&armv7_perf.lock,flags);
	return value;
}

static int armv7_event_add(perf_event*event,unsigned flags){
	cpu*c=cpu_get_current();
	uintn_t irq_flags;
	unsigned i,counters=armv7_current_counters();
	(void)flags;
	if(!c||c->index>=ARRAYLEN(armv7_events))RET(ENODEV);
	irq_flags=spinlock_lock_irqsave(&armv7_perf.lock);
	if(event->hw_flags&PERF_EVENT_HW_CYCLE){
		if(armv7_used[c->index]&ARMV7_CYCLE_MASK){
			spinlock_unlock_irqrestore(&armv7_perf.lock,irq_flags);
			RET(EBUSY);
		}
		i=ARMV7_PMU_CYCLE_INDEX;
	}
	else{
		for(i=0;i<counters;i++)if(!(armv7_used[c->index]&BIT(i)))break;
		if(i==counters){
			spinlock_unlock_irqrestore(&armv7_perf.lock,irq_flags);
			RET(EBUSY);
		}
	}
	armv7_used[c->index]|=BIT(i);
	armv7_events[c->index][i]=event;
	event->index=(int)i;
	event->cpu=c->index;
	armv7_disable_counter(i);
	armv7_disable_irq_counter(i);
	armv7_clear_overflow(i);
	armv7_write_type(i,(uint32_t)event->config);
	armv7_write_counter(i,0);
	event->last_count=0;
	spinlock_unlock_irqrestore(&armv7_perf.lock,irq_flags);
	return 0;
}

static void armv7_event_del(perf_event*event,unsigned flags){
	cpu*c=cpu_get_current();
	uintn_t irq_flags;
	(void)flags;
	if(!c||event->index<0||c->index>=ARRAYLEN(armv7_events))return;
	irq_flags=spinlock_lock_irqsave(&armv7_perf.lock);
	armv7_disable_counter((unsigned)event->index);
	armv7_disable_irq_counter((unsigned)event->index);
	armv7_clear_overflow((unsigned)event->index);
	armv7_events[c->index][event->index]=NULL;
	armv7_used[c->index]&=~BIT((unsigned)event->index);
	if(event->index==ARMV7_PMU_CYCLE_INDEX)
		armv7_enable_counter(ARMV7_PMU_CYCLE_INDEX);
	spinlock_unlock_irqrestore(&armv7_perf.lock,irq_flags);
}

static void armv7_event_start(perf_event*event,unsigned flags){
	uintn_t irq_flags=spinlock_lock_irqsave(&armv7_perf.lock);
	(void)flags;
	if(event->index==ARMV7_PMU_CYCLE_INDEX)
		armv7_write_cycle_filter((uint32_t)event->config);
	else armv7_write_type((unsigned)event->index,(uint32_t)event->config);
	if(event->period){
		uint32_t preload=0-(uint32_t)event->period;
		armv7_write_counter((unsigned)event->index,preload);
		event->last_count=preload;
		armv7_enable_irq_counter((unsigned)event->index);
	}
	armv7_enable_counter((unsigned)event->index);
	spinlock_unlock_irqrestore(&armv7_perf.lock,irq_flags);
}

static void armv7_event_stop(perf_event*event,unsigned flags){
	uintn_t irq_flags=spinlock_lock_irqsave(&armv7_perf.lock);
	(void)flags;
	armv7_disable_counter((unsigned)event->index);
	armv7_disable_irq_counter((unsigned)event->index);
	armv7_clear_overflow((unsigned)event->index);
	armv7_event_read_locked(event);
	spinlock_unlock_irqrestore(&armv7_perf.lock,irq_flags);
}

static void armv7_event_reset(perf_event*event){
	uintn_t flags=spinlock_lock_irqsave(&armv7_perf.lock);
	if(event->index>=0)armv7_write_counter((unsigned)event->index,0);
	event->count=0;
	event->last_count=0;
	spinlock_unlock_irqrestore(&armv7_perf.lock,flags);
}

static bool armv7_perf_handle_irq(perf_pmu*pmu){
	cpu*c=cpu_get_current();
	perf_event*pending[ARMV7_PMU_CYCLE_INDEX+1];
	uint32_t status=armv7_getreset_overflow();
	unsigned i,pending_count=0;
	(void)pmu;
	if(!status)return false;
	__atomic_add_fetch(&armv7_overflows,1,__ATOMIC_RELAXED);
	if(!c||c->index>=ARRAYLEN(armv7_events))return true;
	spinlock_lock(&armv7_perf.lock);
	for(i=0;i<=ARMV7_PMU_CYCLE_INDEX;i++){
		perf_event*event=armv7_events[c->index][i];
		if(!event||(status&BIT(i))==0)continue;
		armv7_event_read_locked(event);
		if(event->period){
			uint32_t preload=0-(uint32_t)event->period;
			armv7_write_counter(i,preload);
			event->last_count=preload;
		}
		pending[pending_count++]=event;
	}
	spinlock_unlock(&armv7_perf.lock);
	for(i=0;i<pending_count;i++)perf_event_overflow(pending[i]);
	return true;
}

static bool armv7_irq_handler(unsigned irq,void*arg){
	(void)irq;(void)arg;
	return perf_pmu_handle_irq(&armv7_perf);
}

static const perf_pmu_ops armv7_perf_ops={
	.event_init=armv7_event_init,
	.add=armv7_event_add,
	.del=armv7_event_del,
	.start=armv7_event_start,
	.stop=armv7_event_stop,
	.read=armv7_event_read,
	.reset=armv7_event_reset,
	.handle_irq=armv7_perf_handle_irq,
};

int pmu_selftest(void){
	struct perf_event_attr attr={
		.type=PERF_TYPE_HARDWARE,
		.size=sizeof(attr),
		.config=PERF_COUNT_HW_CPU_CYCLES,
		.flags=PERF_ATTR_DISABLED,
	};
	perf_event event;
	uint64_t before,after;
	int r;
	if(!armv7_present)RET(ENODEV);
	if((r=perf_event_init(&event,&attr,&armv7_perf))!=0)return r;
	if((r=perf_event_add(&event,0))!=0)return r;
	if((r=perf_event_start(&event,0))!=0)goto delete;
	before=perf_event_read(&event);
	for(unsigned i=0;i<1000;i++)__asm__ volatile("nop");
	after=perf_event_read(&event);
	r=after>before?0:EIO;
	perf_event_stop(&event,0);
	delete:perf_event_del(&event,0);
	return r;
}

static int armv7_irq_affinity(device*dev,unsigned index,unsigned irq){
	of_phandle_args target;
	cpu*c;
	unsigned i;
	if(of_parse_phandle_with_fixed_args(
		&dev->of,"interrupt-affinity",0,(int)index,&target)!=0)return 0;
	for(i=0;i<ARRAYLEN(cpus_virt_map);i++){
		c=cpus_virt_map[i];
		if(!c||c->of.node!=target.node.node||
			of_node_get_fdt(&c->of)!=of_node_get_fdt(&target.node))continue;
		armv7_irqs[index].cpu=c->index;
		return irq<IRQ_SPI_BASE?0:irq_set_affinity(irq,BIT(c->index));
	}
	return ENODEV;
}

static void armv7_unregister_irqs(void){
	unsigned i;
	for(i=0;i<armv7_irq_count;i++)if(armv7_irqs[i].registered){
		irq_unregister_handler(armv7_irqs[i].irq,armv7_irq_handler,&armv7_irqs[i]);
		armv7_irqs[i].registered=false;
	}
	armv7_irq_count=0;
}

static int armv7_register_irqs(device*dev){
	unsigned i,irq;
	irq_type type;
	int r;
	if(!irq_is_ready())return 0;
	for(i=0;i<ARRAYLEN(armv7_irqs);i++){
		r=of_irq_get(&dev->of,(int)i,&irq,&type);
		if(r)break;
		armv7_irqs[i].irq=irq;
		armv7_irqs[i].cpu=i;
		if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(irq,type))!=0)goto fail;
		if((r=armv7_irq_affinity(dev,i,irq))!=0&&r!=ENOTSUP)goto fail;
		if((r=irq_register(irq,armv7_irq_handler,&armv7_irqs[i],"armv7-pmu"))!=0)goto fail;
		armv7_irqs[i].registered=true;
		armv7_irq_count=i+1;
	}
	return 0;
	fail:
	armv7_irq_count=i+1;
	armv7_unregister_irqs();
	return r;
}

static const char*armv7_model_name(enum armv7_pmu_model model){
	switch(model){
		case ARMV7_PMU_A5:return "armv7-cortex-a5";
		case ARMV7_PMU_A7:return "armv7-cortex-a7";
		case ARMV7_PMU_A8:return "armv7-cortex-a8";
		case ARMV7_PMU_A9:return "armv7-cortex-a9";
		case ARMV7_PMU_A12:return "armv7-cortex-a12";
		case ARMV7_PMU_A15:return "armv7-cortex-a15";
		case ARMV7_PMU_A17:return "armv7-cortex-a17";
	}
	return "armv7-pmu";
}

static int armv7_probe(device*dev){
	uint32_t dfr0,version,pmcr;
	int r;
	if(!dev||!dev->driver||!dev->of.match||!dev->of.match->data)RET(EINVAL);
	armv7_model=*(const enum armv7_pmu_model*)dev->of.match->data;
	__asm__ volatile("mrc p15, 0, %0, c0, c1, 2":"=r"(dfr0));
	version=(dfr0>>24)&0xf;
	if(!version||version==0xf)RET(ENODEV);
	pmcr=armv7_read_pmcr();
	armv7_counters=(pmcr>>ARMV7_PMCR_N_SHIFT)&ARMV7_PMCR_N_MASK;
	if(!armv7_counters||armv7_counters>ARMV7_PMU_MAX_GENERAL)RET(ENODEV);
	armv7_has_filter=armv7_model_filtered();
	armv7_present=true;
	memzero(armv7_events,sizeof(armv7_events));
	memzero(armv7_used,sizeof(armv7_used));
	memzero(armv7_cpu_counters,sizeof(armv7_cpu_counters));
	memzero(armv7_irqs,sizeof(armv7_irqs));
	memzero(&armv7_perf,sizeof(armv7_perf));
	strncpy(armv7_perf.name,armv7_model_name(armv7_model),sizeof(armv7_perf.name)-1);
	armv7_perf.counter_count=armv7_counters+1;
	armv7_perf.ops=&armv7_perf_ops;
	if((r=perf_pmu_register(&armv7_perf))!=0)goto fail;
	if((r=armv7_register_irqs(dev))!=0)goto unregister_pmu;
	if((r=armv7_init_all_cpus())!=0)goto unregister_irqs;
	dev_info(dev,"PMUv%u %s with %u event counters and %u IRQs",version,
		armv7_perf.name,armv7_counters,armv7_irq_count);
	return 0;
	unregister_irqs:armv7_unregister_irqs();
	unregister_pmu:perf_pmu_unregister(&armv7_perf);
	fail:armv7_present=false;
	return r;
}

static const enum armv7_pmu_model model_a5=ARMV7_PMU_A5;
static const enum armv7_pmu_model model_a7=ARMV7_PMU_A7;
static const enum armv7_pmu_model model_a8=ARMV7_PMU_A8;
static const enum armv7_pmu_model model_a9=ARMV7_PMU_A9;
static const enum armv7_pmu_model model_a12=ARMV7_PMU_A12;
static const enum armv7_pmu_model model_a15=ARMV7_PMU_A15;
static const enum armv7_pmu_model model_a17=ARMV7_PMU_A17;

static of_match armv7_of_match[]={
	{"arm,cortex-a5-pmu",&model_a5},
	{"arm,cortex-a7-pmu",&model_a7},
	{"arm,cortex-a8-pmu",&model_a8},
	{"arm,cortex-a9-pmu",&model_a9},
	{"arm,cortex-a12-pmu",&model_a12},
	{"arm,cortex-a15-pmu",&model_a15},
	{"arm,cortex-a17-pmu",&model_a17},
	{NULL,NULL},
};

static driver armv7_driver={
	.id="armv7-pmu",
	.name="ARMv7 Performance Monitor Unit",
	.type=DRIVER_GENERIC,
	.features={.irq=true},
	.probe=armv7_probe,
	.of=armv7_of_match,
};

REGISTER_DRIVER(armv7_driver);

#endif
