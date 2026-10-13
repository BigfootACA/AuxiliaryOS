/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <defines.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/irq.h>
#include <kernel/core/of.h>
#include <kernel/core/driver.h>
#include <kernel/perf/perf.h>
#include <kernel/task/task.h>
#include <kernel/soc/cpu.h>
#include "armv7-pmu.h"

#define ARMV7_PMU_MAX_IRQS 8

typedef struct armv7_irq_entry{
	unsigned irq;
	bool registered;
}armv7_irq_entry;

static armv7_irq_entry armv7_irqs[ARMV7_PMU_MAX_IRQS];
static unsigned armv7_irq_count;

static bool armv7_irq_handler(unsigned irq,void*arg){
	(void)irq;
	(void)arg;
	return perf_pmu_handle_irq(&armv7_perf);
}

static int armv7_irq_affinity(device*dev,unsigned index,unsigned irq){
	of_phandle_args target;
	cpu*c;
	unsigned i;
	int r=of_parse_phandle_with_fixed_args(&dev->of,"interrupt-affinity",0,(int)index,&target);
	if(r)return 0;
	for(i=0;i<ARRAYLEN(cpus_virt_map);i++){
		c=cpus_virt_map[i];
		if(!c||c->of.node!=target.node.node||of_node_get_fdt(&c->of)!=of_node_get_fdt(&target.node))continue;
		if(irq<IRQ_SPI_BASE)return 0;
		return irq_set_affinity(irq,BIT(c->index));
	}
	return ENODEV;
}

void armv7_unregister_irqs(void){
	unsigned i;
	for(i=0;i<armv7_irq_count;i++)if(armv7_irqs[i].registered){
		irq_unregister_handler(armv7_irqs[i].irq,armv7_irq_handler,&armv7_irqs[i]);
		armv7_irqs[i].registered=false;
	}
	armv7_irq_count=0;
}

int armv7_register_irqs(device*dev){
	unsigned i,irq;
	irq_type type;
	int r;
	if(!irq_is_ready())return 0;
	memzero(armv7_irqs,sizeof(armv7_irqs));
	armv7_irq_count=0;
	for(i=0;i<ARRAYLEN(armv7_irqs);i++){
		r=of_irq_get(&dev->of,(int)i,&irq,&type);
		if(r==ENOENT)break;
		if(r)goto fail;
		armv7_irqs[i].irq=irq;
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

void armv7_enable_irqs(void){
	unsigned i;
	for(i=0;i<armv7_irq_count;i++)if(armv7_irqs[i].registered)irq_enable(armv7_irqs[i].irq);
}

unsigned armv7_registered_irq_count(void){
	return armv7_irq_count;
}
