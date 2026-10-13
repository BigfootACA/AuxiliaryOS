/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _SUN8I_HDMI_INTERNAL_H
#define _SUN8I_HDMI_INTERNAL_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include<kernel/soc/phy.h>
#include<kernel/soc/reset.h>
#include<kernel/soc/clock.h>
#include<platform.h>

typedef enum sun8i_phy_kind{
	SUN8I_PHY_A83T,
	SUN8I_PHY_H3,
	SUN8I_PHY_H6,
	SUN8I_PHY_H616,
}sun8i_phy_kind;

typedef struct sun8i_hdmi_phy_variant{
	sun8i_phy_kind kind;
	uint64_t max_pixel_clock;
	const char*name;
	bool has_phy_clock;
	bool has_second_pll;
}sun8i_hdmi_phy_variant;

typedef struct sun8i_phy_mpll{
	uint64_t max_clock;
	uint16_t cpce;
	uint16_t gmp;
}sun8i_phy_mpll;

typedef struct sun8i_phy_current{
	uint64_t max_clock;
	uint16_t current;
}sun8i_phy_current;

typedef struct sun8i_phy_config{
	uint64_t max_clock;
	uint16_t symbol;
	uint16_t termination;
	uint16_t level;
}sun8i_phy_config;

typedef struct sun8i_hdmi_phy{
	device*dev;
	uint8_t*base;
	clk*bus;
	clk*mod;
	clk*pll[2];
	reset_control*reset;
	const sun8i_hdmi_phy_variant*variant;
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	void*controller;
	const phy_hdmi_controller_ops*controller_ops;
	uint64_t pixel_clock;
	unsigned rcal;
	unsigned active_pll;
	bool clocks_on;
	bool pll_clock_on;
}sun8i_hdmi_phy;

extern void sun8i_phy_write(sun8i_hdmi_phy*p,unsigned reg,uint32_t value);
extern void sun8i_phy_update(sun8i_hdmi_phy*p,unsigned reg,uint32_t mask,uint32_t value);
extern int sun8i_phy_init(phy*lane);
extern void sun8i_phy_exit(phy*lane);
extern int sun8i_phy_configure(phy*lane,const void*options);
extern int sun8i_phy_power_on(phy*lane);
extern int sun8i_phy_clock_enable(sun8i_hdmi_phy*p);
extern void sun8i_phy_clock_disable(sun8i_hdmi_phy*p);
extern int sun8i_phy_clock_set_rate(sun8i_hdmi_phy*p,uint64_t rate);

#endif
