/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_DRIVERS_PERF_PMU_ARMV7_PMU_H
#define _KERNEL_DRIVERS_PERF_PMU_ARMV7_PMU_H

#include <defines.h>
#include <stdbool.h>
#include <stdint.h>
#include <kernel/core/driver.h>
#include <kernel/perf/perf.h>

#define ARMV7_PMU_MAX_GENERAL 31
#define ARMV7_PMU_CYCLE_INDEX 31
#define ARMV7_PMCR_E          BIT(0)
#define ARMV7_PMCR_P          BIT(1)
#define ARMV7_PMCR_C          BIT(2)
#define ARMV7_PMCR_N_SHIFT    11
#define ARMV7_PMCR_N_MASK     0x1f
#define ARMV7_PMCR_WRITE_MASK 0x3f
#define ARMV7_EVENT_MASK      0xff
#define ARMV7_EXCLUDE_PL1     BIT(31)
#define ARMV7_EXCLUDE_USER    BIT(30)
#define ARMV7_INCLUDE_HYP     BIT(27)
#define ARMV7_VENDOR_CPU_EVENT BIT(16)
#define ARMV7_VENDOR_VFP_EVENT BIT(17)
#define ARMV7_VENDOR_EVENT_MASK 0xfffff
#define ARMV7_VENDOR_TYPE_MASK  (ARMV7_VENDOR_CPU_EVENT|ARMV7_VENDOR_VFP_EVENT)

typedef enum armv7_pmu_model{
	ARMV7_PMU_A5,
	ARMV7_PMU_A7,
	ARMV7_PMU_A8,
	ARMV7_PMU_A9,
	ARMV7_PMU_A12,
	ARMV7_PMU_A15,
	ARMV7_PMU_A17,
	ARMV7_PMU_KRAIT,
	ARMV7_PMU_SCORPION,
	ARMV7_PMU_SCORPION_MP,
}armv7_pmu_model;

extern bool armv7_present;
extern bool armv7_has_filter;
extern unsigned armv7_counters;
extern armv7_pmu_model armv7_model;
extern bool armv7_krait_no_pc_write;
extern perf_pmu armv7_perf;
extern const perf_pmu_ops armv7_perf_ops;

extern unsigned armv7_current_counters(void);
extern void armv7_reset_cpu_counters(void);
extern uint32_t armv7_read_pmcr(void);
extern void armv7_write_pmcr(uint32_t value);
extern void armv7_select_counter(unsigned index);
extern uint32_t armv7_read_counter(unsigned index);
extern void armv7_write_counter(unsigned index,uint32_t value);
extern void armv7_write_type(unsigned index,uint32_t value);
extern void armv7_write_cycle_filter(uint32_t value);
extern void armv7_enable_counter(unsigned index);
extern void armv7_disable_counter(unsigned index);
extern void armv7_enable_irq_counter(unsigned index);
extern void armv7_disable_irq_counter(unsigned index);
extern uint32_t armv7_getreset_overflow(void);
extern void armv7_clear_overflow(unsigned index);
extern void armv7_reset_events(void);
extern int armv7_register_irqs(device*dev);
extern void armv7_unregister_irqs(void);
extern void armv7_enable_irqs(void);
extern unsigned armv7_registered_irq_count(void);
extern bool armv7_vendor_model(void);
extern bool armv7_vendor_special(uint32_t config);
extern uint32_t armv7_vendor_hw_event(unsigned id);
extern uint32_t armv7_vendor_cache_event(unsigned cache,unsigned op,unsigned result);
extern int armv7_vendor_validate(uint32_t config);
extern int armv7_vendor_reserve(uint32_t config,unsigned cpu_index);
extern void armv7_vendor_release(uint32_t config,unsigned cpu_index);
extern void armv7_vendor_configure(unsigned index,uint32_t config);
extern void armv7_vendor_clear(uint32_t config);
extern void armv7_vendor_reset_hardware(void);
extern void armv7_vendor_reset_reservations(void);

#endif
