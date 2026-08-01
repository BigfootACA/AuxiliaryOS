/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "arm-pmu"
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/pmu.h>
#include<kernel/irq.h>
#include<kernel/timer.h>
#include<kernel/task.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/driver/cpu.h>
#include<platform.h>

#if defined(__aarch64__)
#define PMCR_E           BIT(0)
#define PMCR_P           BIT(1)
#define PMCR_C           BIT(2)
#define PMCR_LC          BIT(6)

static bool arm_pmu_present;
static unsigned arm_pmu_counters;
static int arm_pmu_irq=-1;
static volatile uint64_t arm_pmu_overflows;
static volatile bool arm_pmu_cpu_ready[PAGE_SIZE/sizeof(cpu*)];

static inline uint64_t pmu_read_pmcr(void){
	uint64_t value;
	__asm__ volatile("mrs %0, pmcr_el0":"=r"(value));
	return value;
}

static inline void pmu_write_pmcr(uint64_t value){
	__asm__ volatile("msr pmcr_el0, %0\nisb"::"r"(value):"memory");
}

static inline uint64_t pmu_read_cycle(void){
	uint64_t value;
	__asm__ volatile("mrs %0, pmccntr_el0":"=r"(value));
	return value;
}

static inline void pmu_enable_cycle(void){
	uint64_t value=BIT(31);
	__asm__ volatile("msr pmcntenset_el0, %0"::"r"(value):"memory");
}

static inline void pmu_enable_cycle_irq(void){
	uint64_t value=BIT(31);
	__asm__ volatile("msr pmintenset_el1, %0"::"r"(value):"memory");
}

static inline uint64_t pmu_read_overflow(void){
	uint64_t value;
	__asm__ volatile("mrs %0, pmovsclr_el0":"=r"(value));
	return value;
}

static inline void pmu_clear_overflow(uint64_t value){
	__asm__ volatile("msr pmovsclr_el0, %0"::"r"(value):"memory");
}

bool pmu_available(void){
	return arm_pmu_present;
}

unsigned pmu_counter_count(void){
	return arm_pmu_present?arm_pmu_counters:0;
}

uint64_t pmu_cycle_read(void){
	return arm_pmu_present?pmu_read_cycle():0;
}

void pmu_init_cpu(void){
	uint64_t pmcr;
	if(unlikely(!arm_pmu_present))return;
	pmcr=pmu_read_pmcr();
	pmu_write_pmcr(pmcr|PMCR_E|PMCR_LC);
	pmu_enable_cycle();
	if(arm_pmu_irq>=0){
		pmu_clear_overflow(pmu_read_overflow());
		pmu_enable_cycle_irq();
		irq_enable((unsigned)arm_pmu_irq);
	}
}

static int arm_pmu_init_cpu_work(void*arg){
	cpu*c=arg;
	if(unlikely(!c||c->index>=ARRAYLEN(arm_pmu_cpu_ready)))return EINVAL;
	pmu_init_cpu();
	mem_barrier();
	arm_pmu_cpu_ready[c->index]=true;
	return 0;
}

static int arm_pmu_init_all_cpus(void){
	cpu*c,*current=cpu_get_current();
	uint64_t deadline;
	size_t i;
	if(unlikely(!current))return ENODEV;
	memzero((void*)arm_pmu_cpu_ready,sizeof(arm_pmu_cpu_ready));
	for(i=0;i<ARRAYLEN(cpus_virt_map);i++){
		c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING)continue;
		if(c==current){
			arm_pmu_init_cpu_work(c);
			continue;
		}
		if(unlikely(c->todo))return EBUSY;
		mem_barrier();
		c->todo=arm_pmu_init_cpu_work;
	}
	mem_barrier();
	cpu_send();
	deadline=timer_read_milliseconds()+1000;
	for(i=0;i<ARRAYLEN(cpus_virt_map);i++){
		c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING)continue;
		while(!arm_pmu_cpu_ready[i]){
			if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
			cpu_relax();
		}
	}
	return 0;
}

static bool arm_pmu_handler(unsigned irq,void*arg){
	uint64_t status=pmu_read_overflow();
	(void)irq,(void)arg;
	if(!status)return false;
	arm_pmu_overflows++;
	pmu_clear_overflow(status);
	return true;
}

int pmu_selftest(void){
	uint64_t before,after;
	unsigned i;
	if(!arm_pmu_present)RET(ENODEV);
	before=pmu_cycle_read();
	for(i=0;i<1000;i++)__asm__ volatile("nop");
	after=pmu_cycle_read();
	return after>before?0:EIO;
}

static int arm_pmu_probe(device*dev){
	uint64_t dfr0,version,pmcr;
	unsigned irq;
	irq_type type;
	int r;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	dev_debug(dev,"probing ARM PMU");
	__asm__ volatile("mrs %0, id_aa64dfr0_el1":"=r"(dfr0));
	version=(dfr0>>8)&0xf;
	if(unlikely(version==0xf||version==0))RET(ENODEV);
	pmcr=pmu_read_pmcr();
	arm_pmu_counters=(unsigned)((pmcr>>11)&0x1f)+1;
	arm_pmu_present=true;
	r=of_irq_get(&dev->of,0,&irq,&type);
	if(!r&&irq_is_ready()){
		r=irq_register(irq,arm_pmu_handler,NULL,"arm-pmuv3");
		if(unlikely(r)){arm_pmu_present=false;return r;}
		arm_pmu_irq=(int)irq;
	}
	if(unlikely((r=arm_pmu_init_all_cpus())!=0)){
		arm_pmu_present=false;
		return r;
	}
	dev_info(dev,"PMUv%"FMT_U64" with %u counters%s",version,arm_pmu_counters,
		arm_pmu_irq>=0?" and overflow IRQ":"; overflow IRQ deferred");
	return 0;
}

static driver arm_pmu_driver={
	.id    = "arm-pmuv3",
	.name  = "ARM Performance Monitor Unit v3",
	.type  = DRIVER_GENERIC,
	.probe = arm_pmu_probe,
	.of    = (of_match[]){
		{"arm,armv8-pmuv3",NULL},
		{NULL,NULL}
	},
};

REGISTER_DRIVER(arm_pmu_driver);
#else
bool pmu_available(void){return false;}
unsigned pmu_counter_count(void){return 0;}
uint64_t pmu_cycle_read(void){return 0;}
void pmu_init_cpu(void){}
int pmu_selftest(void){RET(ENOTSUP);}
#endif
