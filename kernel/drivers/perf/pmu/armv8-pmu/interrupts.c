/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/irq.h>
#include <kernel/core/of.h>
#include <kernel/core/of-tree.h>
#include <kernel/perf/perf.h>
#include <kernel/task/task.h>
#include <kernel/core/driver.h>
#include <kernel/soc/cpu.h>
#include "armv8-pmu.h"

static bool armv8_pmu_irq(unsigned irq,void*arg){
	arm_pmu_irq_entry*entry=arg;
	cpu*current=cpu_get_current();
	(void)irq;
	if(!current||!cpumask_test(&entry->cpus,current->index)||arm_pmu_current()!=entry->pmu)return false;
	return perf_pmu_handle_irq(&entry->pmu->perf);
}

int arm_pmu_irq_cpus(device*dev,unsigned index,bool per_cpu,cpumask_t*mask,bool*specified){
	of_phandle_args target;
	unsigned i,first,last;
	int r,count;
	cpumask_zero(mask);
	*specified=false;
	r=of_irq_get_affinity(&dev->of,(int)index,mask);
	if(!r){*specified=true;return 0;}
	if(r!=ENOTSUP)return r;
	if(!of_read_bool(&dev->of,"interrupt-affinity"))return 0;
	count=of_count_u32(&dev->of,"interrupt-affinity");
	if(count<=0)return EINVAL;
	first=per_cpu?0:index;
	last=per_cpu?(unsigned)count:index+1;
	for(;first<last;first++){
		r=of_parse_phandle_with_fixed_args(
			&dev->of,"interrupt-affinity",0,(int)first,&target
		);
		if(r)return r;
		for(i=0;i<CPU_MAX_COUNT;i++)if(cpus_virt_map[i]&&of_node_equal(&cpus_virt_map[i]->of,&target.node))break;
		if(i==CPU_MAX_COUNT)return EPROBE_DEFER;
		cpumask_set(mask,i);
	}
	*specified=true;
	return 0;
}

void arm_pmu_unregister_irqs(arm_pmu_instance*pmu){
	unsigned i;
	for(i=0;i<pmu->irq_count;i++)if(pmu->irqs[i].registered){
		irq_unregister_handler(
			pmu->irqs[i].irq,armv8_pmu_irq,&pmu->irqs[i]
		);
		pmu->irqs[i].registered=false;
	}
	pmu->irq_count=0;
}

int arm_pmu_register_irqs(device*dev,arm_pmu_instance*pmu){
	unsigned i,irq;
	irq_type type;
	int r;
	if(!irq_is_ready())return EPROBE_DEFER;
	memzero(pmu->irqs,sizeof(pmu->irqs));
	pmu->irq_count=0;
	for(i=0;i<ARRAYLEN(pmu->irqs);i++){
		irq_data*data;
		bool specified;
		r=of_irq_get(&dev->of,(int)i,&irq,&type);
		if(r==ENOENT)break;
		if(r)goto fail;
		pmu->irqs[i].irq=irq;
		pmu->irqs[i].type=type;
		pmu->irqs[i].pmu=pmu;
		if(!(data=irq_get_data(irq))){r=ENODEV;goto fail;}
		if((r=arm_pmu_irq_cpus(dev,i,!!(data->flags&IRQ_DATA_PER_CPU),&pmu->irqs[i].cpus,&specified))!=0)goto fail;
		if(!specified)cpumask_copy(&pmu->irqs[i].cpus,&pmu->cpus);
		if(!(data->flags&IRQ_DATA_PER_CPU)&&type!=IRQ_TYPE_NONE&&
		   (r=irq_set_type(irq,type))!=0)goto fail;
		if(specified&&!(data->flags&IRQ_DATA_PER_CPU)){
			int target=cpumask_first(&pmu->irqs[i].cpus);
			if(target<0||target>=64||cpumask_weight(&pmu->irqs[i].cpus)!=1){r=EINVAL;goto fail;}
			if((r=irq_set_affinity(irq,BIT((unsigned)target)))!=0&&r!=ENOTSUP)goto fail;
		}
		r=irq_register(
			irq,armv8_pmu_irq,&pmu->irqs[i],"arm-pmuv3"
		);
		if(r)goto fail;
		pmu->irqs[i].registered=true;
		pmu->irq_count=i+1;
	}
	if(i==ARRAYLEN(pmu->irqs)){
		r=of_irq_get(&dev->of,(int)i,&irq,&type);
		if(r!=ENOENT){if(!r)r=E2BIG;goto fail;}
	}
	return 0;
fail:
	pmu->irq_count=MIN(i+1,ARRAYLEN(pmu->irqs));
	arm_pmu_unregister_irqs(pmu);
	return r;
}

int arm_pmu_enable_irqs(void){
	arm_pmu_instance*pmu=arm_pmu_current();
	cpu*current=cpu_get_current();
	unsigned i;
	if(!pmu||!current)return ENODEV;
	for(i=0;i<pmu->irq_count;i++)if(pmu->irqs[i].registered&&cpumask_test(&pmu->irqs[i].cpus,current->index)){
		irq_data*data=irq_get_data(pmu->irqs[i].irq);
		if(!data)return ENODEV;
		if((data->flags&IRQ_DATA_PER_CPU)&&pmu->irqs[i].type!=IRQ_TYPE_NONE){
			int r;
			if(!data->chip||!data->chip->set_type)return ENOTSUP;
			if((r=data->chip->set_type(data,pmu->irqs[i].type))!=0)return r;
		}
		irq_enable(pmu->irqs[i].irq);
	}
	return 0;
}
