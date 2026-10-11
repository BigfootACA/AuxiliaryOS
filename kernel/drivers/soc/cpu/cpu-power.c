/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "cpu-power"
#include<kernel/soc/cpu-power.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/cache.h>
#include<kernel/time/timer.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include<platform.h>

typedef struct cpu_shutdown_slot{
	cpu*target;
	cpu_powerdown request;
	int error;
}cpu_shutdown_slot;

struct cpu_shutdown_plan{
	cpu*bsp;
	sched_handoff*handoff;
	bool executing;
	size_t count;
	cpu_shutdown_slot slots[PAGE_SIZE/sizeof(void*)];
};

cpu_shutdown_plan*cpu_shutdown_prepare(void){
	cpu_shutdown_plan*plan=zalloc(sizeof(*plan));
	if(!plan)return NULL;
	plan->bsp=cpus_virt_map[0];
	if(!plan->bsp)goto unsupported;
	for(size_t i=1;i<ARRAY_SIZE(cpus_virt_map);i++){
		cpu*c=cpus_virt_map[i];
		if(!c||c->status==CPU_INVALID||c->status==CPU_STOPPED)continue;
		if(c->status!=CPU_RUNNING){
			free(plan);
			errno=EBUSY;
			return NULL;
		}
		cpu_ops*ops=cpu_ops_lookup(c->ops);
		if(!ops||!ops->prepare_powerdown)goto unsupported;
		cpu_shutdown_slot*slot=plan->slots+plan->count;
		slot->target=c;
		slot->request.identity=c->cpu_id;
		int error=ops->prepare_powerdown(c,&slot->request);
		if(!error&&(!slot->request.ops||!slot->request.ops->power_off||!slot->request.ops->is_off))error=ENOTSUP;
		if(error){
			free(plan);
			errno=error;
			return NULL;
		}
		plan->count++;
	}
	return plan;
unsupported:
	free(plan);
	errno=ENOTSUP;
	return NULL;
}

static int shutdown_local(cpu*current,void*context){
	cpu_shutdown_plan*plan=context;
	for(size_t i=0;i<plan->count;i++){
		cpu_shutdown_slot*slot=plan->slots+i;
		if(slot->target!=current)continue;
		int error=slot->request.ops->power_off(&slot->request);
		__atomic_store_n(&slot->error,error?:EIO,__ATOMIC_RELEASE);
		__atomic_store_n(&current->status,CPU_FAILED,__ATOMIC_RELEASE);
		return error?:EIO;
	}
	return ENODEV;
}

int cpu_shutdown_arm(cpu_shutdown_plan*plan,sched_handoff*handoff){
	if(!plan||!handoff||plan->handoff)return EINVAL;
	int error=sched_handoff_set_cpu_stop(handoff,shutdown_local,plan);
	if(!error)plan->handoff=handoff;
	return error;
}

int cpu_shutdown_destroy(cpu_shutdown_plan*plan){
	if(!plan)return EINVAL;
	if(plan->executing)return EBUSY;
	if(plan->handoff){
		sched_handoff_info info;
		int error=sched_handoff_query(plan->handoff,&info);
		if(error)return error;
		if(info.state!=SCHED_HANDOFF_CANCELLED)return EBUSY;
	}
	free(plan);
	return 0;
}

int cpu_shutdown_execute(cpu_shutdown_plan*plan,uint64_t timeout_ms){
	if(!plan||!plan->handoff||!timeout_ms)return EINVAL;
	if(cpu_get_current()!=plan->bsp)return EPERM;
	sched_handoff_info info;
	int error=sched_handoff_query(plan->handoff,&info);
	if(error)return error;
	if(info.state!=SCHED_HANDOFF_COMMITTED||plan->executing)return EBUSY;
	plan->executing=true;
	cache_wb_data(plan,sizeof(*plan));
	if((error=sched_handoff_stop_cpus(plan->handoff)))return error;
	uint64_t now=timer_read_milliseconds();
	uint64_t deadline=timeout_ms>UINT64_MAX-now?UINT64_MAX:now+timeout_ms;
	for(;;){
		bool all=true;
		for(size_t i=0;i<plan->count;i++){
			cpu_shutdown_slot*slot=plan->slots+i;
			bool off=false;
			if((error=slot->request.ops->is_off(&slot->request,&off)))return error;
			if(off){
				__atomic_store_n(&slot->target->status,CPU_STOPPED,__ATOMIC_RELEASE);
				continue;
			}
			all=false;
			/* The stopped local PE may have disabled data-cache allocation. */
			cache_inv_data(&slot->error,sizeof(slot->error));
			if((error=__atomic_load_n(&slot->error,__ATOMIC_ACQUIRE)))return error;
		}
		if(all)return 0;
		if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		cpu_relax();
	}
}

size_t cpu_shutdown_count(const cpu_shutdown_plan*plan){
	return plan?plan->count:0;
}
