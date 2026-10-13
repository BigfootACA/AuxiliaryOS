/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_SAMSUNG_DCPHY_H
#define KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_SAMSUNG_DCPHY_H

#define TAG "rockchip-samsung-dcphy"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<limits.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include<kernel/soc/reset.h>

typedef struct samsung_dcphy_drive{
	uint8_t clk_up;
	uint8_t clk_down;
	uint8_t data_up;
	uint8_t data_down;
}samsung_dcphy_drive;

typedef struct samsung_dcphy_variant{
	const char*name;
	const samsung_dcphy_drive*drive;
	uint64_t max_rate;
}samsung_dcphy_variant;

typedef struct samsung_dcphy_pll{
	uint64_t rate;
	uint16_t fbdiv;
	int16_t dsm;
	uint8_t prediv;
	uint8_t scaler;
	uint8_t mfr;
	uint8_t mrr;
	bool ssc;
}samsung_dcphy_pll;

typedef struct samsung_dcphy{
	device*dev;
	const samsung_dcphy_variant*variant;
	regmap*regs;
	regmap*grf;
	clk*ref;
	clk*pclk;
	reset_control*m_phy_reset;
	reset_control*s_phy_reset;
	reset_control*apb_reset;
	reset_control*grf_reset;
	phy lane;
	phy*phys[1];
	phy_provider provider;
	phy_configure_opts_mipi_dphy config;
	samsung_dcphy_pll pll;
	unsigned type;
	bool clocks_on;
	bool initialized;
	bool powered;
}samsung_dcphy;

typedef struct samsung_mipi_dphy_timing{
	unsigned max_lane_mbps;
	uint8_t clk_prepare;
	uint8_t clk_zero;
	uint8_t clk_post;
	uint8_t clk_trail_eot;
	uint8_t hs_prepare;
	uint8_t hs_zero;
	uint8_t hs_trail_eot;
	uint8_t lpx;
	uint8_t hs_exit;
	uint8_t hs_settle;
}samsung_mipi_dphy_timing;

extern int samsung_dcphy_probe(device*dev);
extern int samsung_dcphy_remove(device*dev);

#endif
