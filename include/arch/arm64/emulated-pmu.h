/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef ARCH_ARM64_EMULATED_PMU_H
#define ARCH_ARM64_EMULATED_PMU_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>

typedef enum arm64_emulated_pmu_register{
	ARM64_EMULATED_PMCR,
	ARM64_EMULATED_PMCCNTR,
	ARM64_EMULATED_PMCNTENSET,
	ARM64_EMULATED_PMCNTENCLR,
	ARM64_EMULATED_PMCCFILTR,
	ARM64_EMULATED_PMOVSSET,
	ARM64_EMULATED_PMOVSCLR,
	ARM64_EMULATED_PMINTENSET,
	ARM64_EMULATED_PMINTENCLR,
	ARM64_EMULATED_PMUSERENR,
	ARM64_EMULATED_PMCEID0,
	ARM64_EMULATED_PMCEID1,
	ARM64_EMULATED_PMSELR,
	ARM64_EMULATED_PMXEVTYPER,
	ARM64_EMULATED_PMXEVCNTR,
	ARM64_EMULATED_PMU_REGISTER_COUNT,
}arm64_emulated_pmu_register;

typedef enum arm64_emulated_pmu_level{
	ARM64_EMULATED_PMU_EL0,
	ARM64_EMULATED_PMU_EL1,
}arm64_emulated_pmu_level;

#define ARM64_EMULATED_PMCR_ENABLE (UINT64_C(1)<<0)
#define ARM64_EMULATED_PMCR_RESET_EVENTS (UINT64_C(1)<<1)
#define ARM64_EMULATED_PMCR_RESET_CYCLE (UINT64_C(1)<<2)
#define ARM64_EMULATED_PMCR_DIVIDE (UINT64_C(1)<<3)
#define ARM64_EMULATED_PMCR_EXPORT (UINT64_C(1)<<4)
#define ARM64_EMULATED_PMCR_DISABLE_NONINVASIVE (UINT64_C(1)<<5)
#define ARM64_EMULATED_PMCR_LONG_CYCLE (UINT64_C(1)<<6)
#define ARM64_EMULATED_PMCR_WRITE_MASK \
	(ARM64_EMULATED_PMCR_ENABLE|ARM64_EMULATED_PMCR_RESET_EVENTS|\
	 ARM64_EMULATED_PMCR_RESET_CYCLE|ARM64_EMULATED_PMCR_DIVIDE|\
	 ARM64_EMULATED_PMCR_EXPORT|ARM64_EMULATED_PMCR_DISABLE_NONINVASIVE)
#define ARM64_EMULATED_PMU_CYCLE_MASK (UINT64_C(1)<<31)
#define ARM64_EMULATED_PMCCFILTR_EL1 (UINT64_C(1)<<31)
#define ARM64_EMULATED_PMCCFILTR_EL0 (UINT64_C(1)<<30)
#define ARM64_EMULATED_PMU_USERENR_EN (UINT64_C(1)<<0)
#define ARM64_EMULATED_PMU_USERENR_SW (UINT64_C(1)<<1)
#define ARM64_EMULATED_PMU_USERENR_CR (UINT64_C(1)<<2)
#define ARM64_EMULATED_PMU_USERENR_ER (UINT64_C(1)<<3)
#define ARM64_EMULATED_PMU_USERENR_MASK UINT64_C(0xf)
#define ARM64_EMULATED_PMU_CYCLE_HZ UINT32_C(1000000000)

typedef struct arm64_emulated_pmu{
	uint64_t cycle_count;
	uint64_t last_tick;
	uint64_t fraction;
	uint64_t divide_fraction;
	uint64_t control;
	uint64_t enabled;
	uint64_t overflow;
	uint64_t filter;
	uint64_t interrupt_enable;
	uint32_t source_hz;
	uint32_t cycle_hz;
	uint32_t user_access;
	unsigned selected;
	arm64_emulated_pmu_level level;
	bool available;
	bool initialized;
}arm64_emulated_pmu;

extern bool arm64_emulated_pmu_decode(uint16_t encoding,arm64_emulated_pmu_register*reg);
extern bool arm64_emulated_pmu_host_present(void);
/* True for every PMU System-register encoding that MDCR_EL2.TPM can trap,
 * including registers this cycle-only model intentionally leaves undefined.
 */
extern bool arm64_emulated_pmu_is_register(uint16_t encoding);

/* One AArch64-only dedicated counter, no programmable events/export/IRQ bus.
 * Input ticks represent the declared source clock. Output ticks represent the
 * declared virtual CPU cycle clock, not a measurement of a physical CPU. The
 * caller serializes accesses to each logical CPU's state. */
extern int arm64_emulated_pmu_init(
	arm64_emulated_pmu*pmu,uint64_t now,uint32_t source_hz,uint32_t cycle_hz
);
extern int arm64_emulated_pmu_read(
	arm64_emulated_pmu*pmu,arm64_emulated_pmu_register reg,uint64_t now,uint64_t*value
);
extern int arm64_emulated_pmu_write(
	arm64_emulated_pmu*pmu,arm64_emulated_pmu_register reg,uint64_t now,uint64_t value
);
extern int arm64_emulated_pmu_set_level(arm64_emulated_pmu*pmu,uint64_t now,arm64_emulated_pmu_level level);

#endif
