/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "arm-pmu"
#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/irq.h>
#include <kernel/core/of.h>
#include <kernel/core/log.h>
#include <kernel/perf/pmu.h>
#include <kernel/perf/perf.h>
#include <kernel/time/timer.h>
#include <kernel/task/task.h>
#include <kernel/task/sync.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/soc/cpu.h>
#include <platform.h>
#include "armv8-pmu.h"

static mutex arm_pmu_registration_lock=mutex_initiator("arm-pmu-registration");
static arm_pmu_instance*arm_pmu_owners[CPUMASK_MAX_CPUS];

static unsigned arm_pmu_work_state[CPUMASK_MAX_CPUS];

arm_pmu_instance*arm_pmu_current(void){
	cpu*c=cpu_get_current();
	if(!c||c->index>=ARRAYLEN(arm_pmu_owners))return NULL;
	return __atomic_load_n(&arm_pmu_owners[c->index],__ATOMIC_ACQUIRE);
}

static int arm_pmu_init_cpu_work(void*arg){
	cpu*c=arg;
	if(unlikely(!c||c->index>=CPUMASK_MAX_CPUS))return EINVAL;
	__atomic_store_n(&arm_pmu_work_state[c->index],2,__ATOMIC_RELEASE);
	pmu_init_cpu();
	__atomic_store_n(&arm_pmu_work_state[c->index],3,__ATOMIC_RELEASE);
	return 0;
}

static int arm_pmu_init_cpus(arm_pmu_instance*pmu){
	cpu*c,*current=cpu_get_current();
	uint64_t deadline;
	size_t i;
	if(unlikely(!current))return ENODEV;
	memzero(arm_pmu_work_state,sizeof(arm_pmu_work_state));
	for(i=0;i<CPUMASK_MAX_CPUS;i++){
		uint64_t ticks;
		if(!cpumask_test(&pmu->cpus,i))continue;
		c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING||c==current)continue;
		if(sched_is_enabled()&&(!sched_cpu_ticks(i,&ticks)||!ticks))return EPROBE_DEFER;
		if(unlikely(__atomic_load_n(&c->todo,__ATOMIC_ACQUIRE)))return EPROBE_DEFER;
	}
	for(i=0;i<CPUMASK_MAX_CPUS;i++){
		runnable_t*empty=NULL;
		if(!cpumask_test(&pmu->cpus,i))continue;
		c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING||c==current)continue;
		__atomic_store_n(&arm_pmu_work_state[i],1,__ATOMIC_RELEASE);
		if(!__atomic_compare_exchange_n(&c->todo,&empty,arm_pmu_init_cpu_work,false,__ATOMIC_RELEASE,__ATOMIC_ACQUIRE)){
			__atomic_store_n(&arm_pmu_work_state[i],0,__ATOMIC_RELEASE);
			goto cancel;
		}
		sched_kick_cpu(c->index);
	}
	if(current->index<CPUMASK_MAX_CPUS&&cpumask_test(&pmu->cpus,current->index))
		arm_pmu_init_cpu_work(current);
	deadline=timer_read_milliseconds()+1000;
	for(i=0;i<CPUMASK_MAX_CPUS;i++){
		if(!cpumask_test(&pmu->cpus,i))continue;
		c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING||c==current)continue;
		while(__atomic_load_n(&arm_pmu_work_state[i],__ATOMIC_ACQUIRE)!=3){
			if(timer_read_milliseconds()>=deadline)goto cancel;
			cpu_relax();
		}
	}
	return 0;
cancel:
	for(i=0;i<CPUMASK_MAX_CPUS;i++){
		runnable_t*work=arm_pmu_init_cpu_work;
		if(__atomic_load_n(&arm_pmu_work_state[i],__ATOMIC_ACQUIRE)!=1)continue;
		c=cpus_virt_map[i];
		if(c&&__atomic_compare_exchange_n(&c->todo,&work,NULL,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
			__atomic_store_n(&arm_pmu_work_state[i],0,__ATOMIC_RELEASE);
	}
	for(i=0;i<CPUMASK_MAX_CPUS;i++)
		while(__atomic_load_n(&arm_pmu_work_state[i],__ATOMIC_ACQUIRE)==1||
		      __atomic_load_n(&arm_pmu_work_state[i],__ATOMIC_ACQUIRE)==2)cpu_relax();
	return EPROBE_DEFER;
}

static int arm_pmu_find_cpus(device*dev,cpumask_t*mask){
	cpumask_t affinity;
	unsigned index;
	unsigned irq;
	irq_type type;
	bool specified,unknown=false,per_cpu=false;
	int r,affinity_count;
	cpumask_zero(mask);
	affinity_count=of_count_u32(&dev->of,"interrupt-affinity");
	if(affinity_count==-FDT_ERR_NOTFOUND)affinity_count=-1;
	else if(affinity_count<=0)return EINVAL;
	for(index=0;;index++){
		irq_data*data;
		r=of_irq_get(&dev->of,index,&irq,&type);
		if(r==ENOENT)break;
		if(r)return r;
		if(!(data=irq_get_data(irq)))return ENODEV;
		if(data->flags&IRQ_DATA_PER_CPU)per_cpu=true;
		if((r=arm_pmu_irq_cpus(dev,index,!!(data->flags&IRQ_DATA_PER_CPU),&affinity,&specified))!=0)return r;
		if(specified)cpumask_or(mask,mask,&affinity);
		else unknown=true;
	}
	if(per_cpu&&index!=1)return EINVAL;
	if(!per_cpu&&affinity_count>=0&&(unsigned)affinity_count!=index)return EINVAL;
	if(!index||unknown)for(index=0;index<CPU_MAX_COUNT;index++)
		if(cpus_virt_map[index])cpumask_set(mask,index);
	return cpumask_empty(mask)?ENODEV:0;
}

static int arm_pmu_probe(device*dev){
	arm_pmu_instance*pmu;
	unsigned index,counters=0;
	int first,r;
	if(unlikely(!dev||!(pmu=dev->data)))RET(EINVAL);
	if((r=mutex_lock_uninterruptible(&arm_pmu_registration_lock))!=0)return r;
	memzero(pmu,sizeof(*pmu));
	pmu->model=dev->of.match&&dev->of.match->data?*(const armv8_pmu_model*)dev->of.match->data:ARMV8_PMU_GENERIC;
	if((r=arm_pmu_find_cpus(dev,&pmu->cpus))!=0)goto out;
	for(index=0;index<CPU_MAX_COUNT;index++)if(cpumask_test(&pmu->cpus,index)&&arm_pmu_owners[index]){
		dev_err(dev,"CPU %u already belongs to another PMU",index);
		r=EBUSY;
		goto out;
	}
	for(index=0;index<CPU_MAX_COUNT;index++)if(cpumask_test(&pmu->cpus,index))
		__atomic_store_n(&arm_pmu_owners[index],pmu,__ATOMIC_RELEASE);
	if((r=arm_pmu_register_irqs(dev,pmu))!=0)goto release;
	if((r=arm_pmu_init_cpus(pmu))!=0)goto irqs;
	for(index=0;index<CPU_MAX_COUNT;index++)if(cpumask_test(&pmu->cpus,index)){
		if(cpus_virt_map[index]&&cpus_virt_map[index]->status==CPU_RUNNING&&!pmu->cpu[index].ready){
			dev_err(dev,"PMU initialization failed on CPU %u",index);
			r=ENODEV;
			goto irqs;
		}
		if(pmu->cpu[index].ready)counters=MAX(counters,pmu->cpu[index].counters);
	}
	if(!counters){r=ENODEV;goto irqs;}
	first=cpumask_first(&pmu->cpus);
	snprintf(pmu->perf.name,sizeof(pmu->perf.name),"arm-pmuv3-%d",first);
	pmu->perf.counter_count=counters+1;
	pmu->perf.ops=&armv8_perf_ops;
	pmu->perf.private=pmu;
	if((r=perf_pmu_register(&pmu->perf))!=0)goto irqs;
	dev_info(dev,"PMU with %u event counters%s",counters,pmu->irq_count?" and overflow IRQ":"; polling mode");
	goto out;
irqs:
	arm_pmu_unregister_irqs(pmu);
release:
	for(index=0;index<CPU_MAX_COUNT;index++)if(cpumask_test(&pmu->cpus,index))
		__atomic_store_n(&arm_pmu_owners[index],NULL,__ATOMIC_RELEASE);
out:
	mutex_unlock(&arm_pmu_registration_lock);
	return r;
}

static const armv8_pmu_model model_a53=ARMV8_PMU_A53;
static const armv8_pmu_model model_a57=ARMV8_PMU_A57;
static const armv8_pmu_model model_a73=ARMV8_PMU_A73;
static const armv8_pmu_model model_thunder=ARMV8_PMU_THUNDER;
static const armv8_pmu_model model_vulcan=ARMV8_PMU_VULCAN;

static of_match arm_pmu_of_match[]={
	{"arm,armv8-pmuv3",NULL},
	{"arm,c1-nano-pmu",NULL},
	{"arm,c1-premium-pmu",NULL},
	{"arm,c1-pro-pmu",NULL},
	{"arm,c1-ultra-pmu",NULL},
	{"arm,cortex-a34-pmu",NULL},
	{"arm,cortex-a35-pmu",&model_a53},
	{"arm,cortex-a53-pmu",&model_a53},
	{"arm,cortex-a55-pmu",NULL},
	{"arm,cortex-a57-pmu",&model_a57},
	{"arm,cortex-a65-pmu",NULL},
	{"arm,cortex-a72-pmu",&model_a57},
	{"arm,cortex-a73-pmu",&model_a73},
	{"arm,cortex-a75-pmu",NULL},
	{"arm,cortex-a76-pmu",NULL},
	{"arm,cortex-a77-pmu",NULL},
	{"arm,cortex-a78-pmu",NULL},
	{"arm,cortex-a320-pmu",NULL},
	{"arm,cortex-a510-pmu",NULL},
	{"arm,cortex-a520-pmu",NULL},
	{"arm,cortex-a520ae-pmu",NULL},
	{"arm,cortex-a710-pmu",NULL},
	{"arm,cortex-a715-pmu",NULL},
	{"arm,cortex-a720-pmu",NULL},
	{"arm,cortex-a720ae-pmu",NULL},
	{"arm,cortex-a725-pmu",NULL},
	{"arm,cortex-x1-pmu",NULL},
	{"arm,cortex-x2-pmu",NULL},
	{"arm,cortex-x3-pmu",NULL},
	{"arm,cortex-x4-pmu",NULL},
	{"arm,cortex-x925-pmu",NULL},
	{"arm,neoverse-e1-pmu",NULL},
	{"arm,neoverse-n1-pmu",NULL},
	{"arm,neoverse-n2-pmu",NULL},
	{"arm,neoverse-n3-pmu",NULL},
	{"arm,neoverse-v1-pmu",NULL},
	{"arm,neoverse-v2-pmu",NULL},
	{"arm,neoverse-v3-pmu",NULL},
	{"arm,neoverse-v3ae-pmu",NULL},
	{"arm,rainier-pmu",NULL},
	{"cavium,thunder-pmu",&model_thunder},
	{"brcm,vulcan-pmu",&model_vulcan},
	{"nvidia,carmel-pmu",NULL},
	{"nvidia,denver-pmu",NULL},
	{"samsung,mongoose-pmu",NULL},
	{NULL,NULL},
};

static driver arm_pmu_driver={
	.id="arm-pmuv3",
	.name="ARM Performance Monitor Unit v3",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(arm_pmu_instance),
	.features={.irq=true},
	.probe=arm_pmu_probe,
	.of=arm_pmu_of_match,
};

REGISTER_DRIVER(arm_pmu_driver);
