/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_POWER_PMDOMAIN_ROCKCHIP_POWER_DOMAIN_ROCKCHIP_POWER_DOMAIN_H
#define KERNEL_DRIVERS_POWER_PMDOMAIN_ROCKCHIP_POWER_DOMAIN_ROCKCHIP_POWER_DOMAIN_H

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <list.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/core/log.h>
#include <kernel/core/spinlock.h>
#include <kernel/task/task.h>
#include <kernel/task/sync.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/core/regmap.h>
#include <kernel/power/regulator.h>
#include <kernel/power/power_domain.h>
#include <kernel/soc/clock.h>
#include <platform.h>

#define RK_PD_MAX_DOMAINS 44U
#define RK_PD_MAX_CLOCKS  24U
#define RK_PD_POLL_SPINS   1000000U
#define RK_PD_QOS_REGS     5U

#define RK_PD_QOS_PRIORITY   0x08U
#define RK_PD_QOS_MODE       0x0cU
#define RK_PD_QOS_BANDWIDTH  0x10U
#define RK_PD_QOS_SATURATION 0x14U
#define RK_PD_QOS_EXTCONTROL 0x18U

typedef struct rk_pd_info rk_pd_info;
typedef struct rk_pmu_info rk_pmu_info;
typedef struct rk_pd rk_pd;
typedef struct rk_pmu rk_pmu;

struct rk_pd_info {
	const char *name;
	uint32_t pwr_offset;
	uint32_t mem_offset;
	uint32_t req_offset;
	uint32_t pwr_mask;
	uint32_t pwr_w_mask;
	uint32_t status_mask;
	uint32_t repair_mask;
	uint32_t mem_status_mask;
	uint32_t req_mask;
	uint32_t req_w_mask;
	uint32_t idle_mask;
	uint32_t ack_mask;
	uint32_t clk_ungate_mask;
	bool active_wakeup;
	bool need_regulator;
};

struct rk_pmu_info {
	const rk_pd_info *domains;
	unsigned domain_count;
	uint32_t pwr_offset;
	uint32_t status_offset;
	uint32_t req_offset;
	uint32_t idle_offset;
	uint32_t ack_offset;
	uint32_t mem_pwr_offset;
	uint32_t chain_status_offset;
	uint32_t mem_status_offset;
	uint32_t repair_status_offset;
	uint32_t clk_ungate_offset;
	uint32_t core_pwrcnt_offset;
	uint32_t gpu_pwrcnt_offset;
	uint32_t core_transition_time;
	uint32_t gpu_transition_time;
};

struct rk_pd {
	power_domain domain;
	rk_pmu *pmu;
	const rk_pd_info *info;
	device consumer;
	of_node node;
	clk *clocks[RK_PD_MAX_CLOCKS];
	unsigned clock_count;
	regmap **qos;
	uint32_t *qos_save;
	unsigned qos_count;
	regulator *supply;
	bool supply_enabled;
};

struct rk_pmu {
	device *dev;
	regmap *map;
	const rk_pmu_info *info;
	rk_pd domains[RK_PD_MAX_DOMAINS];
	power_domain *domain_ptrs[RK_PD_MAX_DOMAINS];
	char names[RK_PD_MAX_DOMAINS][24];
	power_domain_provider provider;
};

extern const rk_pmu_info px30_pmu_info;
extern const rk_pmu_info rk3036_pmu_info;
extern const rk_pmu_info rk3066_pmu_info;
extern const rk_pmu_info rk3128_pmu_info;
extern const rk_pmu_info rk3188_pmu_info;
extern const rk_pmu_info rk3228_pmu_info;
extern const rk_pmu_info rk3288_pmu_info;
extern const rk_pmu_info rk3328_pmu_info;
extern const rk_pmu_info rk3366_pmu_info;
extern const rk_pmu_info rk3368_pmu_info;
extern const rk_pmu_info rk3399_pmu_info;
extern const rk_pmu_info rk3528_pmu_info;
extern const rk_pmu_info rk3562_pmu_info;
extern const rk_pmu_info rk3568_pmu_info;
extern const rk_pmu_info rk3576_pmu_info;
extern const rk_pmu_info rk3588_pmu_info;
extern const rk_pmu_info rv1126_pmu_info;
extern const rk_pmu_info rv1126b_pmu_info;

extern int rk_pmu_probe(device *dev);
extern void rk_pd_put_resources(rk_pd *pd);

#endif
