/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_PMU_H
#define _KERNEL_PMU_H
#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#ifdef __cplusplus
extern "C"{
#endif

extern bool pmu_available(void);
extern unsigned pmu_counter_count(void);
extern uint64_t pmu_cycle_read(void);
extern void pmu_init_cpu(void);
extern int pmu_selftest(void);

#ifdef __cplusplus
}
#endif
#endif
