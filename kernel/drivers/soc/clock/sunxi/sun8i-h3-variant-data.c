/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "sun8i-h3-clock-macros.h"

const sunxi_ccu_clock_desc h5_clock_overrides[CLK_NUMBER_H5]={
	[CLK_DRAM]={
		.name="dram",
		.kind=SUNXI_CCU_DIV,
		.reg=0x0f4,
		.flags=SUNXI_CCU_CRITICAL,
		.m=SUNXI_CCU_FIELD(0,4),
		.mux_shift=20,
		.mux_width=2,
		P2(CLK_PLL_DDR,CLK_PLL_PERIPH0_2X),
	},
};

const bool h5_clock_exported[CLK_NUMBER_H5]={
	[0 ... CLK_MMC0]=true,
	[CLK_MMC1]=true,[CLK_MMC2]=true,
	[CLK_TS ... CLK_BUS_SCR1]=true,
};
