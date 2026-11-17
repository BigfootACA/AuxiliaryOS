/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <kernel/perf/perf.h>
#include <kernel/perf/pmu.h>
#include <kernel/core/log.h>
#include <kernel/soc/cpu.h>
#include <kernel/task/handoff.h>
#include <kernel/task/task.h>
#include <kernel/time/timer.h>
#include <kernel/tests/selftest.h>
#include <platform.h>

static int pmu_selftest(void){
	struct perf_event_attr attr={
		.type=PERF_TYPE_HARDWARE,
		.size=sizeof(attr),
		.config=PERF_COUNT_HW_CPU_CYCLES,
		.flags=PERF_ATTR_DISABLED,
	};
	perf_pmu*pmu;
	perf_event event;
	uint64_t before,after;
	unsigned i;
	int r;
	if(!pmu_available())RET(ENODEV);
	if(!(pmu=perf_pmu_default()))RET(ENODEV);
	if((r=perf_event_init(&event,&attr,pmu))!=0)return r;
	if((r=perf_event_add(&event,0))!=0)return r;
	if((r=perf_event_start(&event,0))!=0)goto delete;
	before=perf_event_read(&event);
	for(i=0;i<1000;i++)__asm__ volatile("nop");
	after=perf_event_read(&event);
	r=after>before?0:EIO;
	perf_event_stop(&event,0);
delete:
	perf_event_del(&event,0);
	return r;
}

REGISTER_DRIVER_SELFTEST(pmu,"pmu","PMU self test",pmu_selftest,SELFTEST_ALLOW_ENODEV|SELFTEST_ALLOW_ENOTSUP);

static int pmu_cpus_test(bool test_irq){
	struct perf_event_attr attr={
		.type=PERF_TYPE_HARDWARE,
		.size=sizeof(attr),
		.config=PERF_COUNT_HW_CPU_CYCLES,
		.flags=PERF_ATTR_DISABLED,
	};
	perf_event event;
	int previous,r=0;
	bool initialized=false;
	if(test_irq)attr.sample_period=1000000;
	if((r=task_get_cpu_binding(task_current(),&previous))!=0)return r;
	for(unsigned index=0;index<CPU_MAX_COUNT;index++){
		uint64_t before,after;
		cpu*target=cpus_virt_map[index];
		if(!target||target->status!=CPU_RUNNING)continue;
		if((r=task_bind_cpu(task_current(),(int)index))!=0)break;
		selftest_wait_while(cpu_get_current()->index!=index)task_yield();
		if(cpu_get_current()->index!=index){r=ETIMEDOUT;break;}
		if(!initialized){
			if((r=perf_event_init(&event,&attr,NULL))!=0)break;
			initialized=true;
		}
		if((r=perf_event_add(&event,0))!=0)break;
		if((r=perf_event_start(&event,0))!=0){
			perf_event_del(&event,0);
			break;
		}
		before=perf_event_read(&event);
		for(unsigned count=0;count<1000;count++)__asm__ volatile("nop");
		after=perf_event_read(&event);
		if(test_irq){
			uint64_t deadline=timer_read_milliseconds()+1000;
			while(!__atomic_load_n(&event.overflow_count,__ATOMIC_ACQUIRE)&&
			      timer_read_milliseconds()<deadline)cpu_relax();
			if(!__atomic_load_n(&event.overflow_count,__ATOMIC_ACQUIRE))r=ETIMEDOUT;
		}
		perf_event_stop(&event,0);
		perf_event_del(&event,0);
		if(r)break;
		if(after<=before){r=EIO;break;}
		log_info("PMU CPU %u %s %s",index,event.pmu->name,test_irq?"overflow delivered":"counter advanced");
		event.overflow_count=0;
	}
	if(!r&&!initialized)r=ENODEV;
	{
		int restore=task_bind_cpu(task_current(),previous);
		if(!r)r=restore;
	}
	return r;
}

static int pmu_cpus_selftest(void){return pmu_cpus_test(false);}
static int pmu_irq_cpus_selftest(void){return pmu_cpus_test(true);}

REGISTER_DRIVER_SELFTEST(pmu_cpus,"pmu-cpus","PMU CPU counters",pmu_cpus_selftest,SELFTEST_EXPLICIT);
REGISTER_DRIVER_SELFTEST(pmu_irq_cpus,"pmu-irq-cpus","PMU CPU overflow interrupts",pmu_irq_cpus_selftest,SELFTEST_EXPLICIT);
