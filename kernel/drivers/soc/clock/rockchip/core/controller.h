/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_CLOCK_ROCKCHIP_CONTROLLER_H
#define KERNEL_DRIVERS_SOC_CLOCK_ROCKCHIP_CONTROLLER_H

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <list.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/core/log.h>
#include <kernel/mm/mmio.h>
#include <kernel/core/kernel.h>
#include <kernel/core/spinlock.h>
#include <kernel/task/task.h>
#include <kernel/task/sync.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/soc/clock.h>
#include <kernel/soc/reset.h>
#include <kernel/core/regmap.h>
#include <platform.h>

#include "../rockchip.h"

typedef struct rk_cru rk_cru;

typedef enum rk_clock_kind {
	RK_CLOCK_BRANCH,
	RK_CLOCK_PLL,
	RK_CLOCK_CPU,
} rk_clock_kind;

typedef struct rk_clock {
	clk_hw hw;
	rk_cru *cru;
	rk_clock_kind kind;
	mutex rate_lock;
	union {
		const struct rockchip_clk_branch *branch;
		const struct rockchip_pll_clock *pll;
		const rk_cpu_clock_desc *cpu;
	};
	unsigned pll_rate_count;
	bool registered;
	bool held_parent;
} rk_clock;

struct rk_cru {
	device *dev;
	const rk_soc_data *soc;
	uintn_t base;
	uint64_t length;
	spinlock lock;
	regmap *grf;
	rk_clock *clocks;
	unsigned clock_count;
	unsigned clock_used;
	clk_hw **hws;
	clk_hw **registered_hws;
	unsigned registered_count;
	clk_provider provider;
	reset_controller resets;
};

extern const rk_soc_data rk3399_cru_data;
extern const rk_soc_data rk3399_pmucru_data;
extern const rk_soc_data rk3568_cru_data;
extern const rk_soc_data rk3568_pmucru_data;
extern const rk_soc_data rk3588_cru_data;

extern bool rk_offset_valid(rk_cru *cru, uint32_t offset);
extern int rk_read(rk_cru *cru, bool grf, uint32_t offset, uint32_t *value);
extern int rk_write(rk_cru *cru, uint32_t offset, uint32_t value);
extern int rk_update(rk_cru *cru, bool grf, uint32_t offset, uint32_t mask, uint32_t value, bool hiword);
extern int rk_field_write(rk_cru *cru, bool grf, uint32_t offset, unsigned shift, unsigned width, uint32_t value, bool hiword);
extern uint32_t rk_field_read(rk_cru *cru, bool grf, uint32_t offset, unsigned shift, unsigned width);
extern clk_hw *rk_resolve_parent(rk_clock *clock, unsigned index);
extern unsigned rk_pll_mode(rk_clock *clock);
extern unsigned rk_get_parent(clk_hw *hw);

extern const clk_ops rk_branch_ops;
extern const clk_ops rk_pll_ops;
extern const clk_ops rk_cpu_ops;

#endif
