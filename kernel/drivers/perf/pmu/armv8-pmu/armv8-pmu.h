/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_DRIVERS_PERF_PMU_ARMV8_PMU_H
#define _KERNEL_DRIVERS_PERF_PMU_ARMV8_PMU_H

#include <defines.h>
#include <stdbool.h>
#include <stdint.h>
#include <kernel/core/driver.h>
#include <kernel/perf/perf.h>
#include <kernel/soc/cpu.h>

#define ARMV8_PMU_MAX_GENERAL 31
#define ARMV8_PMU_CYCLE_INDEX 32
#define ARMV8_PMCR_E          BIT(0)
#define ARMV8_PMCR_P          BIT(1)
#define ARMV8_PMCR_C          BIT(2)
#define ARMV8_PMCR_LC         BIT(6)
#define ARMV8_PMCR_N_SHIFT    11
#define ARMV8_PMCR_N_MASK     0x1f
#define ARMV8_PMCNTEN_CYCLE   BIT(31)
#define ARMV8_PMU_EVENT_MASK  0xffff
#define ARMV8_PMU_EXCLUDE_EL1 BIT(31)
#define ARMV8_PMU_EXCLUDE_EL0 BIT(30)
#define ARMV8_PMU_INCLUDE_EL2 BIT(27)
#define ARMV8_PMU_EXCLUDE_EL3 BIT(26)

typedef enum armv8_pmu_model{
	ARMV8_PMU_GENERIC,
	ARMV8_PMU_A53,
	ARMV8_PMU_A57,
	ARMV8_PMU_A73,
	ARMV8_PMU_THUNDER,
	ARMV8_PMU_VULCAN,
}armv8_pmu_model;

#define ARMV8_PMU_MAX_IRQS CPU_MAX_COUNT

typedef struct arm_pmu_cpu_state{
	unsigned counters;
	unsigned cycle_width;
	uint64_t supported_events;
	uint64_t used;
	perf_event*events[ARMV8_PMU_CYCLE_INDEX+1];
	bool ready;
}arm_pmu_cpu_state;

typedef struct arm_pmu_irq_entry{
	struct arm_pmu_instance*pmu;
	unsigned irq;
	irq_type type;
	cpumask_t cpus;
	bool registered;
}arm_pmu_irq_entry;

typedef struct arm_pmu_instance{
	perf_pmu perf;
	armv8_pmu_model model;
	cpumask_t cpus;
	arm_pmu_cpu_state cpu[CPUMASK_MAX_CPUS];
	arm_pmu_irq_entry irqs[ARMV8_PMU_MAX_IRQS];
	unsigned irq_count;
}arm_pmu_instance;

extern arm_pmu_instance*arm_pmu_current(void);
extern const perf_pmu_ops armv8_perf_ops;

extern unsigned arm_pmu_current_counters(void);
extern unsigned arm_pmu_current_cycle_width(void);
extern uint64_t arm_pmu_current_events(void);
extern uint64_t pmu_read_pmcr(void);
extern void pmu_write_pmcr(uint64_t value);
extern void pmu_write_cycle_filter(uint64_t value);
extern void pmu_enable_cycle(void);
extern uint64_t pmu_read_overflow(void);
extern void pmu_clear_overflow(uint64_t value);
extern void pmu_enable_mask(uint64_t mask);
extern void pmu_disable_mask(uint64_t mask);
extern void pmu_enable_irq_mask(uint64_t mask);
extern void pmu_disable_irq_mask(uint64_t mask);
extern uint64_t pmu_read_counter(unsigned index);
extern void pmu_write_counter(unsigned index,uint64_t value);
extern void pmu_write_type(unsigned index,uint64_t value);
extern int arm_pmu_register_irqs(device*dev,arm_pmu_instance*pmu);
extern int arm_pmu_irq_cpus(device*dev,unsigned index,bool per_cpu,cpumask_t*mask,bool*specified);
extern void arm_pmu_unregister_irqs(arm_pmu_instance*pmu);
extern int arm_pmu_enable_irqs(void);

#endif
