/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "arm-pmu"
#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/core/log.h>
#include <kernel/perf/pmu.h>
#include <kernel/perf/perf.h>
#include <kernel/time/timer.h>
#include <kernel/task/task.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/soc/cpu.h>
#include <platform.h>
#include "armv8-pmu.h"

bool arm_pmu_present;
unsigned arm_pmu_counters;
unsigned arm_pmu_cycle_width=32;
armv8_pmu_model arm_pmu_model=ARMV8_PMU_GENERIC;
uint64_t arm_pmu_supported_events;
perf_pmu arm_pmu_perf;

static volatile bool arm_pmu_cpu_ready[PAGE_SIZE/sizeof(cpu*)];

static int arm_pmu_init_cpu_work(void*arg){
	cpu*c=arg;
	if(unlikely(!c||c->index>=ARRAYLEN(cpus_virt_map)))return EINVAL;
	pmu_init_cpu();
	mem_barrier();
	__atomic_store_n(&arm_pmu_cpu_ready[c->index],true,__ATOMIC_RELEASE);
	return 0;
}

static int arm_pmu_init_all_cpus(void){
	cpu*c,*current=cpu_get_current();
	uint64_t deadline;
	size_t i;
	if(unlikely(!current))return ENODEV;
	memzero((void*)arm_pmu_cpu_ready,sizeof(arm_pmu_cpu_ready));
	for(i=0;i<ARRAYLEN(cpus_virt_map);i++){
		uint64_t ticks;
		c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING||c==current)continue;
		if(sched_is_enabled()&&(!sched_cpu_ticks(i,&ticks)||!ticks))return EPROBE_DEFER;
		if(unlikely(__atomic_load_n(&c->todo,__ATOMIC_ACQUIRE)))return EPROBE_DEFER;
	}
	for(i=0;i<ARRAYLEN(cpus_virt_map);i++){
		c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING||c==current)continue;
		__atomic_store_n(&c->todo,arm_pmu_init_cpu_work,__ATOMIC_RELEASE);
		sched_kick_cpu(c->index);
	}
	arm_pmu_init_cpu_work(current);
	deadline=timer_read_milliseconds()+1000;
	for(i=0;i<ARRAYLEN(cpus_virt_map);i++){
		c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING||c==current)continue;
		while(!__atomic_load_n(&arm_pmu_cpu_ready[i],__ATOMIC_ACQUIRE)){
			if(timer_read_milliseconds()>=deadline){
				for(size_t j=0;j<ARRAYLEN(cpus_virt_map);j++){
					c=cpus_virt_map[j];
					runnable_t*work=arm_pmu_init_cpu_work;
					if(c)__atomic_compare_exchange_n(&c->todo,&work,NULL,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
				}
				return EPROBE_DEFER;
			}
			cpu_relax();
		}
	}
	return 0;
}

static int arm_pmu_probe(device*dev){
	uint64_t dfr0,version,pmcr,pmceid0,pmceid1;
	int r;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	dev_debug(dev,"probing ARM PMUv3");
	arm_pmu_model=dev->of.match&&dev->of.match->data?*(const armv8_pmu_model*)dev->of.match->data:ARMV8_PMU_GENERIC;
	__asm__ volatile("mrs %0, id_aa64dfr0_el1":"=r"(dfr0));
	version=(dfr0>>8)&0xf;
	if(unlikely(version==0xf||version==0))RET(ENODEV);
	pmcr=pmu_read_pmcr();
	__asm__ volatile("mrs %0, pmceid0_el0":"=r"(pmceid0));
	__asm__ volatile("mrs %0, pmceid1_el0":"=r"(pmceid1));
	arm_pmu_supported_events=(pmceid0&0xffffffffULL)|((pmceid1&0xffffffffULL)<<32);
	arm_pmu_counters=(unsigned)((pmcr>>ARMV8_PMCR_N_SHIFT)&ARMV8_PMCR_N_MASK);
	if(unlikely(arm_pmu_counters>ARMV8_PMU_MAX_GENERAL))arm_pmu_counters=ARMV8_PMU_MAX_GENERAL;
	if(unlikely(!arm_pmu_counters))RET(ENODEV);
	arm_pmu_present=true;
	pmu_write_pmcr((pmcr|ARMV8_PMCR_P|ARMV8_PMCR_C|ARMV8_PMCR_LC)&~ARMV8_PMCR_E);
	arm_pmu_cycle_width=(pmu_read_pmcr()&ARMV8_PMCR_LC)?64:32;
	pmu_disable_mask(~0ULL);
	pmu_disable_irq_mask(~0ULL);
	pmu_clear_overflow(~0ULL);
	armv8_reset_events();
	arm_pmu_reset_cpu_states();
	memzero(&arm_pmu_perf,sizeof(arm_pmu_perf));
	strncpy(arm_pmu_perf.name,"arm-pmuv3",sizeof(arm_pmu_perf.name)-1);
	arm_pmu_perf.counter_count=arm_pmu_counters+1;
	arm_pmu_perf.ops=&armv8_perf_ops;
	if((r=perf_pmu_register(&arm_pmu_perf))!=0){
		arm_pmu_present=false;
		return r;
	}
	if((r=arm_pmu_register_irqs(dev))!=0){
		perf_pmu_unregister(&arm_pmu_perf);
		arm_pmu_present=false;
		return r;
	}
	if(unlikely((r=arm_pmu_init_all_cpus())!=0)){
		arm_pmu_unregister_irqs();
		perf_pmu_unregister(&arm_pmu_perf);
		arm_pmu_present=false;
		return r;
	}
	dev_info(
		dev,"PMUv%"FMT_U64" with %u event counters%s",version,arm_pmu_counters,
		arm_pmu_has_irqs()?" and overflow IRQ":"; polling mode"
	);
	return 0;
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
	.features={.irq=true},
	.probe=arm_pmu_probe,
	.of=arm_pmu_of_match,
};

REGISTER_DRIVER(arm_pmu_driver);
