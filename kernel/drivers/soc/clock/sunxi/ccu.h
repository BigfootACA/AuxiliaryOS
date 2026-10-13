/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_CLOCK_SUNXI_CCU_H
#define _KERNEL_DRIVERS_CLOCK_SUNXI_CCU_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>

#define SUNXI_CCU_MAX_PARENTS 5
#define SUNXI_CCU_MAX_EXTERNALS 4

#define SUNXI_CCU_PARENT_HOSC (-1)
#define SUNXI_CCU_PARENT_LOSC (-2)
#define SUNXI_CCU_PARENT_IOSC (-3)
#define SUNXI_CCU_PARENT_EXT3 (-4)

typedef enum sunxi_ccu_clock_kind{
	SUNXI_CCU_GATE,
	SUNXI_CCU_FIXED_FACTOR,
	SUNXI_CCU_MUX,
	SUNXI_CCU_DIV,
	SUNXI_CCU_MP,
	SUNXI_CCU_PLL_NK,
	SUNXI_CCU_PLL_NM,
	SUNXI_CCU_PLL_NKMP,
	SUNXI_CCU_PHASE,
}sunxi_ccu_clock_kind;

typedef struct sunxi_ccu_field{
	uint8_t shift;
	uint8_t width;
	uint8_t offset;
	uint8_t min;
	uint16_t max;
}sunxi_ccu_field;

#define SUNXI_CCU_FIELD(_shift,_width) \
	{.shift=(_shift),.width=(_width),.offset=1}
#define SUNXI_CCU_FIELD_MIN(_shift,_width,_min) \
	{.shift=(_shift),.width=(_width),.offset=1,.min=(_min)}
#define SUNXI_CCU_FIELD_MAX(_shift,_width,_max) \
	{.shift=(_shift),.width=(_width),.offset=1,.max=(_max)}

#define SUNXI_CCU_M_POWER_OF_TWO BIT(0)
#define SUNXI_CCU_DIV_APB_TABLE BIT(1)
#define SUNXI_CCU_AHB_PREDIV BIT(2)
#define SUNXI_CCU_VIDEO_FRAC BIT(3)
#define SUNXI_CCU_CRITICAL BIT(4)
#define SUNXI_CCU_SET_RATE_PARENT BIT(5)
#define SUNXI_CCU_PLL_GATE_RELOCK BIT(6)
#define SUNXI_CCU_DIV_THS_TABLE BIT(7)

typedef struct sunxi_ccu_clock_desc{
	const char*name;
	sunxi_ccu_clock_kind kind;
	uint16_t reg;
	uint32_t gate;
	uint32_t relock;
	uint16_t flags;
	uint8_t mux_shift;
	uint8_t mux_width;
	uint8_t parent_count;
	int16_t parents[SUNXI_CCU_MAX_PARENTS];
	uint8_t mux_values[SUNXI_CCU_MAX_PARENTS];
	uint16_t parent_divs[SUNXI_CCU_MAX_PARENTS];
	sunxi_ccu_field n;
	sunxi_ccu_field k;
	sunxi_ccu_field m;
	sunxi_ccu_field p;
	sunxi_ccu_field prediv;
	sunxi_ccu_field phase;
	uint8_t prediv_parent;
	uint16_t fixed_mult;
	uint16_t fixed_div;
	uint16_t fixed_post_div;
	uint64_t min_rate;
	uint64_t max_rate;
}sunxi_ccu_clock_desc;

typedef struct sunxi_ccu_reset_desc{
	uint16_t reg;
	uint8_t bit;
	bool valid;
}sunxi_ccu_reset_desc;

#define SUNXI_CCU_RESET(_reg,_bit) \
	{.reg=(_reg),.bit=(_bit),.valid=true}

struct sunxi_ccu_data;
typedef struct sunxi_ccu_rate_switch{
	uint16_t clock_id;
	uint16_t mux_id;
	uint8_t safe_parent;
}sunxi_ccu_rate_switch;

typedef struct sunxi_ccu_soc{
	const sunxi_ccu_clock_desc*clocks;
	/* Optional sparse per-ID replacements for SoC clock-tree variants. */
	const sunxi_ccu_clock_desc*clock_overrides;
	unsigned clock_count;
	/* NULL exports every clock; false entries remain internal parents. */
	const bool*clock_exported;
	const sunxi_ccu_reset_desc*resets;
	unsigned reset_count;
	const char*external_names[SUNXI_CCU_MAX_EXTERNALS];
	unsigned external_count;
	const sunxi_ccu_rate_switch*rate_switches;
	unsigned rate_switch_count;
	uint16_t reg_size;
	int(*init)(struct sunxi_ccu_data*data);
}sunxi_ccu_soc;

typedef struct sunxi_ccu_clock{
	clk_hw hw;
	struct sunxi_ccu_data*data;
	const sunxi_ccu_clock_desc*desc;
	clk_hw*parents[SUNXI_CCU_MAX_PARENTS];
}sunxi_ccu_clock;

typedef struct sunxi_ccu_data{
	device*dev;
	const sunxi_ccu_soc*soc;
	uintn_t base;
	spinlock lock;
	sunxi_ccu_clock*clocks;
	clk_hw**hws;
	clk_hw**provider_hws;
	clk*externals[SUNXI_CCU_MAX_EXTERNALS];
	clk_provider provider;
	reset_controller reset;
	unsigned registered_clocks;
	bool provider_registered;
	bool reset_registered;
}sunxi_ccu_data;

extern int sunxi_ccu_clock_get_phase(clk_hw*hw);
extern int sunxi_ccu_clock_set_phase(clk_hw*hw,int degrees);

extern int sunxi_ccu_probe(device*dev,const sunxi_ccu_soc*soc);
extern int sunxi_ccu_remove(device*dev);

#endif
