/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_DRIVERS_PERF_PMU_ARMV8_PMU_H
#define _KERNEL_DRIVERS_PERF_PMU_ARMV8_PMU_H

#include <defines.h>
#include <stdbool.h>
#include <stdint.h>
#include <kernel/core/driver.h>
#include <kernel/perf/perf.h>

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

extern bool arm_pmu_present;
extern unsigned arm_pmu_counters;
extern unsigned arm_pmu_cycle_width;
extern armv8_pmu_model arm_pmu_model;
extern uint64_t arm_pmu_supported_events;
extern perf_pmu arm_pmu_perf;
extern const perf_pmu_ops armv8_perf_ops;

extern unsigned arm_pmu_current_counters(void);
extern unsigned arm_pmu_current_cycle_width(void);
extern uint64_t arm_pmu_current_events(void);
extern void arm_pmu_reset_cpu_states(void);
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
extern void armv8_reset_events(void);
extern int arm_pmu_register_irqs(device*dev);
extern void arm_pmu_unregister_irqs(void);
extern void arm_pmu_enable_irqs(void);
extern bool arm_pmu_has_irqs(void);

#endif
