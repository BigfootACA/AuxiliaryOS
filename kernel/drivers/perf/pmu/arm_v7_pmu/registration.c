/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "armv7-pmu"
#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/log.h>
#include <kernel/core/of.h>
#include <kernel/core/driver.h>
#include <kernel/perf/pmu.h>
#include <kernel/perf/perf.h>
#include <kernel/task/task.h>
#include <kernel/soc/cpu.h>
#include <kernel/time/timer.h>
#include <platform.h>
#include "armv7-pmu.h"

bool armv7_present;
bool armv7_has_filter;
unsigned armv7_counters;
armv7_pmu_model armv7_model;
bool armv7_krait_no_pc_write;
perf_pmu armv7_perf;

static volatile bool armv7_cpu_ready[PAGE_SIZE/sizeof(cpu*)];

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
		sched_kick_cpu(c->index);
	}
	armv7_init_cpu_work(current);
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
	return armv7_model==ARMV7_PMU_A7||armv7_model==ARMV7_PMU_A12||armv7_model==ARMV7_PMU_A15||armv7_model==ARMV7_PMU_A17||
		armv7_model==ARMV7_PMU_KRAIT;
}

static const char*armv7_model_name(armv7_pmu_model model){
	switch(model){
		case ARMV7_PMU_A5:return "armv7-cortex-a5";
		case ARMV7_PMU_A7:return "armv7-cortex-a7";
		case ARMV7_PMU_A8:return "armv7-cortex-a8";
		case ARMV7_PMU_A9:return "armv7-cortex-a9";
		case ARMV7_PMU_A12:return "armv7-cortex-a12";
		case ARMV7_PMU_A15:return "armv7-cortex-a15";
		case ARMV7_PMU_A17:return "armv7-cortex-a17";
		case ARMV7_PMU_KRAIT:return "armv7-krait";
		case ARMV7_PMU_SCORPION:return "armv7-scorpion";
		case ARMV7_PMU_SCORPION_MP:return "armv7-scorpion-mp";
	}
	return "armv7-pmu";
}

static int armv7_probe(device*dev){
	uint32_t dfr0,version,pmcr;
	int r;
	if(!dev||!dev->driver||!dev->of.match||!dev->of.match->data)RET(EINVAL);
	armv7_model=*(const armv7_pmu_model*)dev->of.match->data;
	armv7_krait_no_pc_write=false;
	if(armv7_model==ARMV7_PMU_KRAIT){
		fdt*tree=of_node_get_fdt(&dev->of);
		armv7_krait_no_pc_write=tree&&fdt_getprop(*tree,dev->of.node,"qcom,no-pc-write",NULL);
	}
	__asm__ volatile("mrc p15, 0, %0, c0, c1, 2":"=r"(dfr0));
	version=(dfr0>>24)&0xf;
	if(!version||version==0xf)RET(ENODEV);
	pmcr=armv7_read_pmcr();
	armv7_counters=(pmcr>>ARMV7_PMCR_N_SHIFT)&ARMV7_PMCR_N_MASK;
	if(!armv7_counters||armv7_counters>ARMV7_PMU_MAX_GENERAL)RET(ENODEV);
	armv7_has_filter=armv7_model_filtered();
	armv7_present=true;
	armv7_reset_events();
	armv7_reset_cpu_counters();
	memzero(&armv7_perf,sizeof(armv7_perf));
	strncpy(armv7_perf.name,armv7_model_name(armv7_model),sizeof(armv7_perf.name)-1);
	armv7_perf.counter_count=armv7_counters+1;
	armv7_perf.ops=&armv7_perf_ops;
	if((r=perf_pmu_register(&armv7_perf))!=0)goto fail;
	if((r=armv7_register_irqs(dev))!=0)goto unregister_pmu;
	if((r=armv7_init_all_cpus())!=0)goto unregister_irqs;
	dev_info(dev,"PMUv%u %s with %u event counters and %u IRQs",version,armv7_perf.name,armv7_counters,armv7_registered_irq_count());
	return 0;
unregister_irqs:
	armv7_unregister_irqs();
unregister_pmu:
	perf_pmu_unregister(&armv7_perf);
fail:
	armv7_present=false;
	return r;
}

static const armv7_pmu_model model_a5=ARMV7_PMU_A5;
static const armv7_pmu_model model_a7=ARMV7_PMU_A7;
static const armv7_pmu_model model_a8=ARMV7_PMU_A8;
static const armv7_pmu_model model_a9=ARMV7_PMU_A9;
static const armv7_pmu_model model_a12=ARMV7_PMU_A12;
static const armv7_pmu_model model_a15=ARMV7_PMU_A15;
static const armv7_pmu_model model_a17=ARMV7_PMU_A17;
static const armv7_pmu_model model_krait=ARMV7_PMU_KRAIT;
static const armv7_pmu_model model_scorpion=ARMV7_PMU_SCORPION;
static const armv7_pmu_model model_scorpion_mp=ARMV7_PMU_SCORPION_MP;

static of_match armv7_of_match[]={
	{"arm,cortex-a5-pmu",&model_a5},
	{"arm,cortex-a7-pmu",&model_a7},
	{"arm,cortex-a8-pmu",&model_a8},
	{"arm,cortex-a9-pmu",&model_a9},
	{"arm,cortex-a12-pmu",&model_a12},
	{"arm,cortex-a15-pmu",&model_a15},
	{"arm,cortex-a17-pmu",&model_a17},
	{"qcom,krait-pmu",&model_krait},
	{"qcom,scorpion-pmu",&model_scorpion},
	{"qcom,scorpion-mp-pmu",&model_scorpion_mp},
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
