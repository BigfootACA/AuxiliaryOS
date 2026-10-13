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
#include <kernel/perf/perf.h>
#include <kernel/task/task.h>
#include <kernel/core/driver.h>
#include <kernel/soc/cpu.h>
#include "armv8-pmu.h"

#define ARMV8_PMU_MAX_IRQS 8

typedef struct arm_pmu_irq_entry{
	unsigned irq;
	bool registered;
}arm_pmu_irq_entry;

static arm_pmu_irq_entry arm_pmu_irqs[ARMV8_PMU_MAX_IRQS];
static unsigned arm_pmu_irq_count;

static bool armv8_pmu_irq(unsigned irq,void*arg){
	(void)irq;
	(void)arg;
	return perf_pmu_handle_irq(&arm_pmu_perf);
}

static int arm_pmu_irq_affinity(device*dev,unsigned index,unsigned irq){
	of_phandle_args target;
	cpu*c;
	unsigned i;
	int r;
	r=of_parse_phandle_with_fixed_args(
		&dev->of,"interrupt-affinity",0,(int)index,&target
	);
	if(r)return 0;
	for(i=0;i<ARRAYLEN(cpus_virt_map);i++){
		c=cpus_virt_map[i];
		if(!c||c->of.node!=target.node.node||of_node_get_fdt(&c->of)!=of_node_get_fdt(&target.node))continue;
		if(irq<IRQ_SPI_BASE)return 0;
		return irq_set_affinity(irq,BIT(c->index));
	}
	return ENODEV;
}

void arm_pmu_unregister_irqs(void){
	unsigned i;
	for(i=0;i<arm_pmu_irq_count;i++)if(arm_pmu_irqs[i].registered){
		irq_unregister_handler(
			arm_pmu_irqs[i].irq,armv8_pmu_irq,&arm_pmu_irqs[i]
		);
		arm_pmu_irqs[i].registered=false;
	}
	arm_pmu_irq_count=0;
}

int arm_pmu_register_irqs(device*dev){
	unsigned i,irq;
	irq_type type;
	int r;
	if(!irq_is_ready())return EPROBE_DEFER;
	memzero(arm_pmu_irqs,sizeof(arm_pmu_irqs));
	arm_pmu_irq_count=0;
	for(i=0;i<ARRAYLEN(arm_pmu_irqs);i++){
		r=of_irq_get(&dev->of,(int)i,&irq,&type);
		if(r==ENOENT)break;
		if(r)goto fail;
		arm_pmu_irqs[i].irq=irq;
		if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(irq,type))!=0)goto fail;
		if((r=arm_pmu_irq_affinity(dev,i,irq))!=0&&r!=ENOTSUP)goto fail;
		r=irq_register(
			irq,armv8_pmu_irq,&arm_pmu_irqs[i],"arm-pmuv3"
		);
		if(r)goto fail;
		arm_pmu_irqs[i].registered=true;
		arm_pmu_irq_count=i+1;
	}
	return 0;
fail:
	arm_pmu_irq_count=i+1;
	arm_pmu_unregister_irqs();
	return r;
}

void arm_pmu_enable_irqs(void){
	unsigned i;
	for(i=0;i<arm_pmu_irq_count;i++)if(arm_pmu_irqs[i].registered)irq_enable(arm_pmu_irqs[i].irq);
}

bool arm_pmu_has_irqs(void){
	return arm_pmu_irq_count!=0;
}
