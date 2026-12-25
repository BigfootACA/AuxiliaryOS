/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <arch/arm64/platform.h>
#include <kernel/perf/perf.h>
#include <kernel/task/task.h>
#include <kernel/soc/cpu.h>
#include "armv8-pmu.h"

#define ARMV8_PMU_CYCLE_EVENT       0x11
#define ARMV8_PMU_INST_EVENT        0x08
#define ARMV8_PMU_L1D_ACCESS        0x04
#define ARMV8_PMU_L1D_MISS          0x03
#define ARMV8_PMU_BR_MISS           0x10
#define ARMV8_PMU_BR_PRED           0x12
#define ARMV8_PMU_BR_RETIRED        0x21
#define ARMV8_PMU_BUS_CYCLES        0x1d
#define ARMV8_PMU_STALL_FRONT       0x23
#define ARMV8_PMU_STALL_BACK        0x24
#define ARMV8_PMU_L1I_ACCESS        0x14
#define ARMV8_PMU_L1I_MISS          0x01
#define ARMV8_PMU_L1D_TLB           0x25
#define ARMV8_PMU_L1D_TLB_MISS      0x05
#define ARMV8_PMU_L1I_TLB           0x26
#define ARMV8_PMU_L1I_TLB_MISS      0x02
#define ARMV8_PMU_LL_ACCESS         0x16
#define ARMV8_PMU_LL_MISS           0x17
#define ARMV8_A53_PREF_LINEFILL     0xc2
#define ARMV8_IMP_L1D_RD            0x40
#define ARMV8_IMP_L1D_WR            0x41
#define ARMV8_IMP_L1D_REFILL_RD     0x42
#define ARMV8_IMP_L1D_REFILL_WR     0x43
#define ARMV8_IMP_L1D_TLB_REFILL_RD 0x4c
#define ARMV8_IMP_L1D_TLB_REFILL_WR 0x4d
#define ARMV8_IMP_L1D_TLB_RD        0x4e
#define ARMV8_IMP_L1D_TLB_WR        0x4f
#define ARMV8_IMP_BUS_ACCESS_RD     0x60
#define ARMV8_IMP_BUS_ACCESS_WR     0x61
#define ARMV8_THUNDER_L1D_MISS_ST   0xe9
#define ARMV8_THUNDER_L1D_PREF      0xea
#define ARMV8_THUNDER_L1D_PREF_MISS 0xeb
#define ARMV8_THUNDER_L1I_PREF      0xec
#define ARMV8_THUNDER_L1I_PREF_MISS 0xed
#define CACHE_EVENT(_cache,_op,_result) \
	[PERF_COUNT_HW_CACHE_##_cache][PERF_COUNT_HW_CACHE_OP_##_op][PERF_COUNT_HW_CACHE_RESULT_##_result]

static uint16_t armv8_a53_cache_event(unsigned cache,unsigned op,unsigned result){
	if(cache==PERF_COUNT_HW_CACHE_L1D&&op==PERF_COUNT_HW_CACHE_OP_PREFETCH&&result==PERF_COUNT_HW_CACHE_RESULT_MISS)
		return ARMV8_A53_PREF_LINEFILL;
	if(cache==PERF_COUNT_HW_CACHE_NODE&&result==PERF_COUNT_HW_CACHE_RESULT_ACCESS)
		return op==PERF_COUNT_HW_CACHE_OP_WRITE?ARMV8_IMP_BUS_ACCESS_WR:op==PERF_COUNT_HW_CACHE_OP_READ?ARMV8_IMP_BUS_ACCESS_RD:0;
	return 0;
}

static uint16_t armv8_a57_cache_event(unsigned cache,unsigned op,unsigned result){
	if(cache==PERF_COUNT_HW_CACHE_L1D){
		if(op==PERF_COUNT_HW_CACHE_OP_READ)return result?ARMV8_IMP_L1D_REFILL_RD:ARMV8_IMP_L1D_RD;
		if(op==PERF_COUNT_HW_CACHE_OP_WRITE)return result?ARMV8_IMP_L1D_REFILL_WR:ARMV8_IMP_L1D_WR;
	}
	if(cache==PERF_COUNT_HW_CACHE_DTLB&&result==PERF_COUNT_HW_CACHE_RESULT_MISS){
		if(op==PERF_COUNT_HW_CACHE_OP_READ)return ARMV8_IMP_L1D_TLB_REFILL_RD;
		if(op==PERF_COUNT_HW_CACHE_OP_WRITE)return ARMV8_IMP_L1D_TLB_REFILL_WR;
	}
	if(cache==PERF_COUNT_HW_CACHE_NODE&&result==PERF_COUNT_HW_CACHE_RESULT_ACCESS)
		return op==PERF_COUNT_HW_CACHE_OP_WRITE?ARMV8_IMP_BUS_ACCESS_WR:op==PERF_COUNT_HW_CACHE_OP_READ?ARMV8_IMP_BUS_ACCESS_RD:0;
	return 0;
}

static uint16_t armv8_a73_cache_event(unsigned cache,unsigned op,unsigned result){
	if(cache!=PERF_COUNT_HW_CACHE_L1D||result!=PERF_COUNT_HW_CACHE_RESULT_ACCESS)return 0;
	if(op==PERF_COUNT_HW_CACHE_OP_READ)return ARMV8_IMP_L1D_RD;
	if(op==PERF_COUNT_HW_CACHE_OP_WRITE)return ARMV8_IMP_L1D_WR;
	return 0;
}

static uint16_t armv8_thunder_cache_event(unsigned cache,unsigned op,unsigned result){
	if(cache==PERF_COUNT_HW_CACHE_L1D){
		if(op==PERF_COUNT_HW_CACHE_OP_READ)return result?ARMV8_IMP_L1D_REFILL_RD:ARMV8_IMP_L1D_RD;
		if(op==PERF_COUNT_HW_CACHE_OP_WRITE)return result?ARMV8_THUNDER_L1D_MISS_ST:ARMV8_IMP_L1D_WR;
		if(op==PERF_COUNT_HW_CACHE_OP_PREFETCH)return result?ARMV8_THUNDER_L1D_PREF_MISS:ARMV8_THUNDER_L1D_PREF;
	}
	if(cache==PERF_COUNT_HW_CACHE_L1I&&op==PERF_COUNT_HW_CACHE_OP_PREFETCH)
		return result?ARMV8_THUNDER_L1I_PREF_MISS:ARMV8_THUNDER_L1I_PREF;
	if(cache==PERF_COUNT_HW_CACHE_DTLB){
		if(op==PERF_COUNT_HW_CACHE_OP_READ)return result?ARMV8_IMP_L1D_TLB_REFILL_RD:ARMV8_IMP_L1D_TLB_RD;
		if(op==PERF_COUNT_HW_CACHE_OP_WRITE)return result?ARMV8_IMP_L1D_TLB_REFILL_WR:ARMV8_IMP_L1D_TLB_WR;
	}
	return 0;
}

static uint16_t armv8_vulcan_cache_event(unsigned cache,unsigned op,unsigned result){
	if(cache==PERF_COUNT_HW_CACHE_L1D){
		if(op==PERF_COUNT_HW_CACHE_OP_READ)return result?ARMV8_IMP_L1D_REFILL_RD:ARMV8_IMP_L1D_RD;
		if(op==PERF_COUNT_HW_CACHE_OP_WRITE)return result?ARMV8_IMP_L1D_REFILL_WR:ARMV8_IMP_L1D_WR;
	}
	if(cache==PERF_COUNT_HW_CACHE_DTLB){
		if(op==PERF_COUNT_HW_CACHE_OP_READ)return result?ARMV8_IMP_L1D_TLB_REFILL_RD:ARMV8_IMP_L1D_TLB_RD;
		if(op==PERF_COUNT_HW_CACHE_OP_WRITE)return result?ARMV8_IMP_L1D_TLB_REFILL_WR:ARMV8_IMP_L1D_TLB_WR;
	}
	if(cache==PERF_COUNT_HW_CACHE_NODE&&result==PERF_COUNT_HW_CACHE_RESULT_ACCESS)
		return op==PERF_COUNT_HW_CACHE_OP_WRITE?ARMV8_IMP_BUS_ACCESS_WR:op==PERF_COUNT_HW_CACHE_OP_READ?ARMV8_IMP_BUS_ACCESS_RD:0;
	return 0;
}

static uint16_t armv8_model_cache_event(armv8_pmu_model model,unsigned cache,unsigned op,unsigned result){
	switch(model){
		case ARMV8_PMU_A53:return armv8_a53_cache_event(cache,op,result);
		case ARMV8_PMU_A57:return armv8_a57_cache_event(cache,op,result);
		case ARMV8_PMU_A73:return armv8_a73_cache_event(cache,op,result);
		case ARMV8_PMU_THUNDER:return armv8_thunder_cache_event(cache,op,result);
		case ARMV8_PMU_VULCAN:return armv8_vulcan_cache_event(cache,op,result);
		default:return 0;
	}
}

static int armv8_map_event(perf_event*event){
	static const uint16_t event_map[PERF_COUNT_HW_MAX]={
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
	static const uint16_t cache_map[PERF_COUNT_HW_CACHE_MAX][PERF_COUNT_HW_CACHE_OP_MAX][PERF_COUNT_HW_CACHE_RESULT_MAX]={
		CACHE_EVENT(L1D,READ,ACCESS)=ARMV8_PMU_L1D_ACCESS,
		CACHE_EVENT(L1D,READ,MISS)=ARMV8_PMU_L1D_MISS,
		CACHE_EVENT(L1I,READ,ACCESS)=ARMV8_PMU_L1I_ACCESS,
		CACHE_EVENT(L1I,READ,MISS)=ARMV8_PMU_L1I_MISS,
		CACHE_EVENT(LL,READ,ACCESS)=ARMV8_PMU_LL_ACCESS,
		CACHE_EVENT(LL,READ,MISS)=ARMV8_PMU_LL_MISS,
		CACHE_EVENT(DTLB,READ,ACCESS)=ARMV8_PMU_L1D_TLB,
		CACHE_EVENT(DTLB,READ,MISS)=ARMV8_PMU_L1D_TLB_MISS,
		CACHE_EVENT(ITLB,READ,ACCESS)=ARMV8_PMU_L1I_TLB,
		CACHE_EVENT(ITLB,READ,MISS)=ARMV8_PMU_L1I_TLB_MISS,
		CACHE_EVENT(BPU,READ,ACCESS)=ARMV8_PMU_BR_PRED,
		CACHE_EVENT(BPU,READ,MISS)=ARMV8_PMU_BR_MISS,
	};
	uint64_t config=event->attr.config;
	uint64_t supported=arm_pmu_current_events();
	unsigned cycle_width=arm_pmu_current_cycle_width();
	unsigned cache,op,result;
	uint16_t model_event;
	event->hw_flags=0;
	if(event->attr.type==PERF_TYPE_RAW){
		if(config>ARMV8_PMU_EVENT_MASK)RET(EINVAL);
		event->config=config;
		goto filters;
	}
	if(event->attr.type==PERF_TYPE_HARDWARE){
		if(config>=PERF_COUNT_HW_MAX||!event_map[config])RET(EOPNOTSUPP);
		event->config=event_map[config];
		if(config==PERF_COUNT_HW_CPU_CYCLES)
			event->hw_flags|=PERF_EVENT_HW_CYCLE|(cycle_width>=64?PERF_EVENT_HW_COUNTER_64:0);
		if(config==PERF_COUNT_HW_BRANCH_INSTRUCTIONS&&!(supported&BIT(event->config))){
			if(supported&BIT(0x0c))event->config=0x0c;
			else RET(EOPNOTSUPP);
		}
		goto filters;
	}
	if(event->attr.type!=PERF_TYPE_HW_CACHE)RET(EOPNOTSUPP);
	cache=(unsigned)(config&0xff);
	op=(unsigned)((config>>8)&0xff);
	result=(unsigned)((config>>16)&0xff);
	if(cache>=PERF_COUNT_HW_CACHE_MAX||op>=PERF_COUNT_HW_CACHE_OP_MAX||result>=PERF_COUNT_HW_CACHE_RESULT_MAX)RET(EINVAL);
	event->config=cache_map[cache][op][result];
	model_event=armv8_model_cache_event(((arm_pmu_instance*)event->pmu->private)->model,cache,op,result);
	if(model_event)event->config=model_event;
	if(!event->config)RET(EOPNOTSUPP);
filters:
	if(
		!(event->hw_flags&PERF_EVENT_HW_CYCLE)&&(event->config&ARMV8_PMU_EVENT_MASK)<64&&
		!(supported&BIT(event->config&ARMV8_PMU_EVENT_MASK))
	)RET(EOPNOTSUPP);
	if(event->attr.flags&PERF_ATTR_EXCLUDE_IDLE)RET(EOPNOTSUPP);
	if(event->attr.flags&PERF_ATTR_EXCLUDE_KERNEL)event->config|=ARMV8_PMU_EXCLUDE_EL1;
	if(event->attr.flags&PERF_ATTR_EXCLUDE_USER)event->config|=ARMV8_PMU_EXCLUDE_EL0;
	/* A VHE kernel runs at EL2, so counting that is counting the kernel. */
	if(!(event->attr.flags&(arm64_host_is_vhe()?PERF_ATTR_EXCLUDE_KERNEL:PERF_ATTR_EXCLUDE_HV)))
		event->config|=ARMV8_PMU_INCLUDE_EL2;
	if(event->period&&!(event->hw_flags&PERF_EVENT_HW_COUNTER_64)&&event->period>UINT32_MAX)RET(ERANGE);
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
	if(!c||c->index>=CPUMASK_MAX_CPUS||event->index<0)return event->count;
	now=pmu_read_counter((unsigned)event->index);
	if(event->index==ARMV8_PMU_CYCLE_INDEX)delta=(now-event->last_count)&armv8_event_width_mask(event);
	else delta=(uint32_t)now-(uint32_t)event->last_count;
	event->count+=delta;
	event->last_count=now;
	return event->count;
}

static uint64_t armv8_event_read(perf_event*event){
	uint64_t value;
	uintn_t flags=spinlock_lock_irqsave(&event->pmu->lock);
	value=armv8_event_read_locked(event);
	spinlock_unlock_irqrestore(&event->pmu->lock,flags);
	return value;
}

static int armv8_event_init(perf_event*event){
	return armv8_map_event(event);
}

static int armv8_event_add(perf_event*event,unsigned flags){
	cpu*c=cpu_get_current();
	arm_pmu_instance*pmu=event->pmu->private;
	arm_pmu_cpu_state*state;
	unsigned i,end=arm_pmu_current_counters();
	uintn_t irq_flags;
	(void)flags;
	if(!c||c->index>=CPUMASK_MAX_CPUS||arm_pmu_current()!=pmu)RET(ENODEV);
	state=&pmu->cpu[c->index];
	irq_flags=spinlock_lock_irqsave(&event->pmu->lock);
	if(event->hw_flags&PERF_EVENT_HW_CYCLE){
		if(state->used&BIT(ARMV8_PMU_CYCLE_INDEX)){
			spinlock_unlock_irqrestore(&event->pmu->lock,irq_flags);
			RET(EBUSY);
		}
		i=ARMV8_PMU_CYCLE_INDEX;
	}else{
		for(i=0;i<end;i++)if(!(state->used&BIT(i)))break;
		if(i==end){
			spinlock_unlock_irqrestore(&event->pmu->lock,irq_flags);
			RET(EBUSY);
		}
	}
	state->used|=BIT(i);
	state->events[i]=event;
	event->index=(int)i;
	event->cpu=c->index;
	pmu_disable_mask(armv8_counter_mask(i));
	pmu_disable_irq_mask(armv8_counter_mask(i));
	pmu_clear_overflow(armv8_counter_mask(i));
	pmu_write_type(i,event->config);
	pmu_write_counter(i,0);
	event->last_count=0;
	spinlock_unlock_irqrestore(&event->pmu->lock,irq_flags);
	return 0;
}

static void armv8_event_del(perf_event*event,unsigned flags){
	cpu*c=cpu_get_current();
	arm_pmu_instance*pmu=event->pmu->private;
	arm_pmu_cpu_state*state;
	uintn_t irq_flags;
	(void)flags;
	if(!c||event->index<0||c->index>=CPUMASK_MAX_CPUS)return;
	state=&pmu->cpu[c->index];
	irq_flags=spinlock_lock_irqsave(&event->pmu->lock);
	pmu_disable_mask(armv8_counter_mask((unsigned)event->index));
	pmu_disable_irq_mask(armv8_counter_mask((unsigned)event->index));
	pmu_clear_overflow(armv8_counter_mask((unsigned)event->index));
	state->events[event->index]=NULL;
	state->used&=~BIT((unsigned)event->index);
	if(event->index==ARMV8_PMU_CYCLE_INDEX)pmu_enable_cycle();
	spinlock_unlock_irqrestore(&event->pmu->lock,irq_flags);
}

static void armv8_event_start(perf_event*event,unsigned flags){
	uint64_t mask=armv8_counter_mask((unsigned)event->index);
	uintn_t irq_flags=spinlock_lock_irqsave(&event->pmu->lock);
	(void)flags;
	if(event->index==ARMV8_PMU_CYCLE_INDEX)pmu_write_cycle_filter(event->config);
	else pmu_write_type((unsigned)event->index,event->config);
	if(event->period){
		uint64_t preload=event->index==ARMV8_PMU_CYCLE_INDEX?
			(0-event->period)&armv8_event_width_mask(event):0-(uint32_t)event->period;
		pmu_write_counter((unsigned)event->index,preload);
		event->last_count=preload;
		pmu_enable_irq_mask(mask);
	}
	if(event->index==ARMV8_PMU_CYCLE_INDEX)pmu_enable_cycle();
	else pmu_enable_mask(mask);
	spinlock_unlock_irqrestore(&event->pmu->lock,irq_flags);
}

static void armv8_event_stop(perf_event*event,unsigned flags){
	uint64_t mask=armv8_counter_mask((unsigned)event->index);
	uintn_t irq_flags=spinlock_lock_irqsave(&event->pmu->lock);
	(void)flags;
	pmu_disable_mask(mask);
	pmu_disable_irq_mask(mask);
	pmu_clear_overflow(mask);
	armv8_event_read_locked(event);
	spinlock_unlock_irqrestore(&event->pmu->lock,irq_flags);
}

static void armv8_event_reset(perf_event*event){
	uintn_t flags=spinlock_lock_irqsave(&event->pmu->lock);
	if(event->index>=0)pmu_write_counter((unsigned)event->index,0);
	event->count=0;
	event->last_count=0;
	spinlock_unlock_irqrestore(&event->pmu->lock,flags);
}

static bool armv8_perf_irq(perf_pmu*pmu){
	cpu*c=cpu_get_current();
	arm_pmu_instance*instance=pmu->private;
	perf_event *pending[ARMV8_PMU_CYCLE_INDEX+1];
	uint64_t status;
	unsigned i,pending_count=0;
	if(!c||c->index>=CPUMASK_MAX_CPUS||arm_pmu_current()!=instance)return false;
	status=pmu_read_overflow();
	if(!status)return false;
	pmu_clear_overflow(status);
	spinlock_lock(&pmu->lock);
	for(i=0;i<=ARMV8_PMU_CYCLE_INDEX;i++){
		perf_event*event=instance->cpu[c->index].events[i];
		uint64_t preload;
		if(!event||(status&armv8_counter_mask(i))==0)continue;
		armv8_event_read_locked(event);
		if(event->period){
			preload=i==ARMV8_PMU_CYCLE_INDEX?(0-event->period)&armv8_event_width_mask(event):0-(uint32_t)event->period;
			pmu_write_counter(i,preload);
			event->last_count=preload;
		}
		pending[pending_count++]=event;
	}
	spinlock_unlock(&pmu->lock);
	for(i=0;i<pending_count;i++)perf_event_overflow(pending[i]);
	return true;
}

static bool armv8_supports_cpu(perf_pmu*pmu,unsigned cpu_index){
	arm_pmu_instance*instance=pmu->private;
	return cpu_index<CPUMASK_MAX_CPUS&&cpumask_test(&instance->cpus,cpu_index)&&
		instance->cpu[cpu_index].ready;
}

const perf_pmu_ops armv8_perf_ops={
	.supports_cpu=armv8_supports_cpu,
	.event_init=armv8_event_init,
	.add=armv8_event_add,
	.del=armv8_event_del,
	.start=armv8_event_start,
	.stop=armv8_event_stop,
	.read=armv8_event_read,
	.reset=armv8_event_reset,
	.handle_irq=armv8_perf_irq,
};
