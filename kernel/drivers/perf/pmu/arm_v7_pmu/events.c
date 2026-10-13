/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <kernel/perf/perf.h>
#include <kernel/task/task.h>
#include <kernel/soc/cpu.h>
#include "armv7-pmu.h"

#define ARMV7_CYCLE_MASK          BIT(31)
#define ARMV7_EVENT_L1I_MISS      0x01
#define ARMV7_EVENT_ITLB_MISS     0x02
#define ARMV7_EVENT_L1D_MISS      0x03
#define ARMV7_EVENT_L1D_ACCESS    0x04
#define ARMV7_EVENT_DTLB_MISS     0x05
#define ARMV7_EVENT_INSTRUCTIONS  0x08
#define ARMV7_EVENT_BRANCH        0x0c
#define ARMV7_EVENT_BRANCH_MISS   0x10
#define ARMV7_EVENT_BRANCH_PRED   0x12
#define ARMV7_EVENT_L1I_ACCESS    0x14
#define ARMV7_EVENT_L2_ACCESS     0x16
#define ARMV7_EVENT_L2_MISS       0x17
#define ARMV7_EVENT_BUS_CYCLES    0x1d
#define ARMV7_EVENT_CPU_CYCLES    0xff

static perf_event *armv7_events[PAGE_SIZE/sizeof(cpu*)][ARMV7_PMU_CYCLE_INDEX+1];
static uint32_t armv7_used[PAGE_SIZE/sizeof(cpu*)];
static volatile uint64_t armv7_overflows;

static uint32_t armv7_hw_event(unsigned id){
	if(armv7_vendor_model())return armv7_vendor_hw_event(id);
	switch(id){
		case PERF_COUNT_HW_CPU_CYCLES:return ARMV7_EVENT_CPU_CYCLES;
		case PERF_COUNT_HW_INSTRUCTIONS:return armv7_model==ARMV7_PMU_A9?0x68:ARMV7_EVENT_INSTRUCTIONS;
		case PERF_COUNT_HW_CACHE_REFERENCES:return ARMV7_EVENT_L1D_ACCESS;
		case PERF_COUNT_HW_CACHE_MISSES:return ARMV7_EVENT_L1D_MISS;
		case PERF_COUNT_HW_BRANCH_INSTRUCTIONS:
			return armv7_model==ARMV7_PMU_A12||armv7_model==ARMV7_PMU_A15||armv7_model==ARMV7_PMU_A17?0x76:ARMV7_EVENT_BRANCH;
		case PERF_COUNT_HW_BRANCH_MISSES:return ARMV7_EVENT_BRANCH_MISS;
		case PERF_COUNT_HW_BUS_CYCLES:
			return armv7_model==ARMV7_PMU_A5||armv7_model==ARMV7_PMU_A8||armv7_model==ARMV7_PMU_A9?0:ARMV7_EVENT_BUS_CYCLES;
		case PERF_COUNT_HW_STALLED_CYCLES_FRONTEND:
			if(armv7_model==ARMV7_PMU_A8)return 0x56;
			if(armv7_model==ARMV7_PMU_A9)return 0x60;
			return 0;
		case PERF_COUNT_HW_STALLED_CYCLES_BACKEND:return armv7_model==ARMV7_PMU_A9?0x66:0;
		default:return 0;
	}
}

static uint32_t armv7_cache_event(unsigned cache,unsigned op,unsigned result){
	if(cache>=PERF_COUNT_HW_CACHE_MAX||op>=PERF_COUNT_HW_CACHE_OP_MAX||result>=PERF_COUNT_HW_CACHE_RESULT_MAX)return 0;
	if(armv7_vendor_model())return armv7_vendor_cache_event(cache,op,result);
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
			return op==PERF_COUNT_HW_CACHE_OP_PREFETCH?0:(result?ARMV7_EVENT_BRANCH_MISS:ARMV7_EVENT_BRANCH_PRED);
		default:return 0;
	}
}

static int armv7_event_init(perf_event*event){
	uint64_t config=event->attr.config;
	uint32_t mapped;
	int r;
	event->hw_flags=0;
	if(event->attr.flags&PERF_ATTR_EXCLUDE_IDLE)RET(EOPNOTSUPP);
	if(event->attr.type==PERF_TYPE_RAW){
		if(config>(armv7_vendor_model()?ARMV7_VENDOR_EVENT_MASK:ARMV7_EVENT_MASK))RET(EINVAL);
		mapped=(uint32_t)config;
	}else if(event->attr.type==PERF_TYPE_HARDWARE){
		if(config>=PERF_COUNT_HW_MAX||!(mapped=armv7_hw_event((unsigned)config)))RET(EOPNOTSUPP);
		if(config==PERF_COUNT_HW_CPU_CYCLES)event->hw_flags|=PERF_EVENT_HW_CYCLE;
	}else if(event->attr.type==PERF_TYPE_HW_CACHE){
		mapped=armv7_cache_event((unsigned)(config&0xff),(unsigned)((config>>8)&0xff),(unsigned)((config>>16)&0xff));
		if(!mapped)RET(EOPNOTSUPP);
	}else RET(EOPNOTSUPP);
	if((r=armv7_vendor_validate(mapped))!=0)return r;
	if(!armv7_vendor_special(mapped)&&(mapped&ARMV7_EVENT_MASK)==ARMV7_EVENT_MASK)event->hw_flags|=PERF_EVENT_HW_CYCLE;
	if((event->attr.flags&(PERF_ATTR_EXCLUDE_KERNEL|PERF_ATTR_EXCLUDE_USER|PERF_ATTR_EXCLUDE_HV))&&!armv7_has_filter)RET(EOPNOTSUPP);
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
	int r;
	(void)flags;
	if(!c||c->index>=ARRAYLEN(armv7_events))RET(ENODEV);
	irq_flags=spinlock_lock_irqsave(&armv7_perf.lock);
	if((r=armv7_vendor_reserve((uint32_t)event->config,c->index))!=0){
		spinlock_unlock_irqrestore(&armv7_perf.lock,irq_flags);
		return r;
	}
	if(event->hw_flags&PERF_EVENT_HW_CYCLE){
		if(armv7_used[c->index]&ARMV7_CYCLE_MASK){
			armv7_vendor_release((uint32_t)event->config,c->index);
			spinlock_unlock_irqrestore(&armv7_perf.lock,irq_flags);
			RET(EBUSY);
		}
		i=ARMV7_PMU_CYCLE_INDEX;
	}else{
		for(i=0;i<counters;i++)if(!(armv7_used[c->index]&BIT(i)))break;
		if(i==counters){
			armv7_vendor_release((uint32_t)event->config,c->index);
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
	if(!armv7_vendor_special((uint32_t)event->config))armv7_write_type(i,(uint32_t)event->config);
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
	armv7_vendor_clear((uint32_t)event->config);
	armv7_events[c->index][event->index]=NULL;
	armv7_used[c->index]&=~BIT((unsigned)event->index);
	armv7_vendor_release((uint32_t)event->config,c->index);
	if(event->index==ARMV7_PMU_CYCLE_INDEX)armv7_enable_counter(ARMV7_PMU_CYCLE_INDEX);
	spinlock_unlock_irqrestore(&armv7_perf.lock,irq_flags);
}

static void armv7_event_start(perf_event*event,unsigned flags){
	uintn_t irq_flags=spinlock_lock_irqsave(&armv7_perf.lock);
	(void)flags;
	if(armv7_vendor_special((uint32_t)event->config))armv7_vendor_configure((unsigned)event->index,(uint32_t)event->config);
	else if(event->index==ARMV7_PMU_CYCLE_INDEX)armv7_write_cycle_filter((uint32_t)event->config);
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
	armv7_vendor_clear((uint32_t)event->config);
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
	perf_event *pending[ARMV7_PMU_CYCLE_INDEX+1];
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

const perf_pmu_ops armv7_perf_ops={
	.event_init=armv7_event_init,
	.add=armv7_event_add,
	.del=armv7_event_del,
	.start=armv7_event_start,
	.stop=armv7_event_stop,
	.read=armv7_event_read,
	.reset=armv7_event_reset,
	.handle_irq=armv7_perf_handle_irq,
};

void armv7_reset_events(void){
	memzero(armv7_events,sizeof(armv7_events));
	memzero(armv7_used,sizeof(armv7_used));
	armv7_overflows=0;
	armv7_vendor_reset_reservations();
}
