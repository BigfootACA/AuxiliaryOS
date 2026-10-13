/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner H6/H616 R_CCU, based on Linux ccu-sun50i-h6-r.
 */

#include "ccu.h"

enum{
	CLK_AR100,CLK_R_AHB,CLK_R_APB1,CLK_R_APB2,CLK_R_APB1_TIMER,
	CLK_R_APB1_TWD,CLK_R_APB1_PWM,CLK_R_APB2_UART,CLK_R_APB2_I2C,
	CLK_R_APB1_IR,CLK_R_APB1_W1,CLK_IR,CLK_W1,CLK_R_APB2_RSB,
	CLK_R_APB1_RTC,CLK_R_NUMBER,
};

enum{
	RST_R_APB1_TIMER,RST_R_APB1_TWD,RST_R_APB1_PWM,RST_R_APB2_UART,
	RST_R_APB2_I2C,RST_R_APB1_IR,RST_R_APB1_W1,RST_R_APB2_RSB,
	RST_R_NUMBER,
};

#define P1(_p) \
	.parent_count=1, \
	.parents={(_p)}
#define P2(_a,_b) \
	.parent_count=2, \
	.parents={(_a),(_b)}
#define P4(_a,_b,_c,_d) \
	.parent_count=4, \
	.parents={(_a),(_b),(_c),(_d)}
#define GATE(_id,_name,_reg,_parent) \
	[_id]={ \
		.name=(_name), \
		.kind=SUNXI_CCU_GATE, \
		.reg=(_reg), \
		.gate=BIT(0), \
		P1(_parent) \
	}

static const sunxi_ccu_clock_desc h6_r_clocks[CLK_R_NUMBER]={
	[CLK_AR100]={
		.name="ar100",
		.kind=SUNXI_CCU_DIV,
		.reg=0x000,
		.flags=SUNXI_CCU_M_POWER_OF_TWO,
		.m=SUNXI_CCU_FIELD(8,2),
		.prediv=SUNXI_CCU_FIELD(0,5),
		.prediv_parent=3,
		.mux_shift=24,
		.mux_width=2,
		P4(SUNXI_CCU_PARENT_HOSC,SUNXI_CCU_PARENT_LOSC,
			SUNXI_CCU_PARENT_IOSC,SUNXI_CCU_PARENT_EXT3),
	},
	[CLK_R_AHB]={
		.name="r-ahb",
		.kind=SUNXI_CCU_FIXED_FACTOR,
		.fixed_mult=1,
		.fixed_div=1,
		P1(CLK_AR100),
	},
	[CLK_R_APB1]={
		.name="r-apb1",
		.kind=SUNXI_CCU_DIV,
		.reg=0x00c,
		.m=SUNXI_CCU_FIELD(0,2),
		P1(CLK_R_AHB),
	},
	[CLK_R_APB2]={
		.name="r-apb2",
		.kind=SUNXI_CCU_DIV,
		.reg=0x010,
		.flags=SUNXI_CCU_M_POWER_OF_TWO,
		.m=SUNXI_CCU_FIELD(8,2),
		.prediv=SUNXI_CCU_FIELD(0,5),
		.prediv_parent=3,
		.mux_shift=24,
		.mux_width=2,
		P4(SUNXI_CCU_PARENT_HOSC,SUNXI_CCU_PARENT_LOSC,
			SUNXI_CCU_PARENT_IOSC,SUNXI_CCU_PARENT_EXT3),
	},
	GATE(CLK_R_APB1_TIMER,"r-apb1-timer",0x11c,CLK_R_APB1),
	GATE(CLK_R_APB1_TWD,"r-apb1-twd",0x12c,CLK_R_APB1),
	GATE(CLK_R_APB1_PWM,"r-apb1-pwm",0x13c,CLK_R_APB1),
	GATE(CLK_R_APB2_UART,"r-apb2-uart",0x18c,CLK_R_APB2),
	GATE(CLK_R_APB2_I2C,"r-apb2-i2c",0x19c,CLK_R_APB2),
	GATE(CLK_R_APB1_IR,"r-apb1-ir",0x1cc,CLK_R_APB1),
	GATE(CLK_R_APB1_W1,"r-apb1-w1",0x1ec,CLK_R_APB1),
	[CLK_IR]={
		.name="ir",
		.kind=SUNXI_CCU_MP,
		.reg=0x1c0,
		.gate=BIT(31),
		.m=SUNXI_CCU_FIELD(0,5),
		.p=SUNXI_CCU_FIELD(8,2),
		.mux_shift=24,
		.mux_width=1,
		P2(SUNXI_CCU_PARENT_LOSC,SUNXI_CCU_PARENT_HOSC),
	},
	[CLK_W1]={
		.name="w1",
		.kind=SUNXI_CCU_MP,
		.reg=0x1e0,
		.gate=BIT(31),
		.m=SUNXI_CCU_FIELD(0,5),
		.p=SUNXI_CCU_FIELD(8,2),
		.mux_shift=24,
		.mux_width=1,
		P2(SUNXI_CCU_PARENT_LOSC,SUNXI_CCU_PARENT_HOSC),
	},
	GATE(CLK_R_APB2_RSB,"r-apb2-rsb",0x1bc,CLK_R_APB2),
	GATE(CLK_R_APB1_RTC,"r-apb1-rtc",0x20c,CLK_R_APB1),
};

static const sunxi_ccu_reset_desc h6_r_resets[RST_R_NUMBER]={
	[RST_R_APB1_TIMER]=SUNXI_CCU_RESET(0x11c,16),
	[RST_R_APB1_TWD]=SUNXI_CCU_RESET(0x12c,16),
	[RST_R_APB1_PWM]=SUNXI_CCU_RESET(0x13c,16),
	[RST_R_APB2_UART]=SUNXI_CCU_RESET(0x18c,16),
	[RST_R_APB2_I2C]=SUNXI_CCU_RESET(0x19c,16),
	[RST_R_APB1_IR]=SUNXI_CCU_RESET(0x1cc,16),
	[RST_R_APB1_W1]=SUNXI_CCU_RESET(0x1ec,16),
	[RST_R_APB2_RSB]=SUNXI_CCU_RESET(0x1bc,16),
};

static const sunxi_ccu_reset_desc h616_r_resets[RST_R_NUMBER]={
	[RST_R_APB1_TWD]=SUNXI_CCU_RESET(0x12c,16),
	[RST_R_APB2_I2C]=SUNXI_CCU_RESET(0x19c,16),
	[RST_R_APB1_IR]=SUNXI_CCU_RESET(0x1cc,16),
	[RST_R_APB2_RSB]=SUNXI_CCU_RESET(0x1bc,16),
};

static const bool h616_r_exported[CLK_R_NUMBER]={
	[CLK_R_AHB]=true,[CLK_R_APB1]=true,[CLK_R_APB2]=true,
	[CLK_R_APB1_TWD]=true,[CLK_R_APB2_I2C]=true,
	[CLK_R_APB1_IR]=true,[CLK_IR]=true,[CLK_R_APB2_RSB]=true,
	[CLK_R_APB1_RTC]=true,
};

static const sunxi_ccu_soc h6_r_soc={
	.clocks=h6_r_clocks,
	.clock_count=ARRAY_SIZE(h6_r_clocks),
	.resets=h6_r_resets,
	.reset_count=ARRAY_SIZE(h6_r_resets),
	.external_names={"hosc","losc","iosc","pll-periph"},
	.external_count=4,
	.reg_size=0x210,
};

static const sunxi_ccu_soc h616_r_soc={
	.clocks=h6_r_clocks,
	.clock_count=ARRAY_SIZE(h6_r_clocks),
	.clock_exported=h616_r_exported,
	.resets=h616_r_resets,
	.reset_count=ARRAY_SIZE(h616_r_resets),
	.external_names={"hosc","losc","iosc","pll-periph"},
	.external_count=4,
	.reg_size=0x210,
};

static int h6_r_ccu_probe(device*dev){
	const sunxi_ccu_soc*soc=dev&&dev->of.match?dev->of.match->data:NULL;
	if(soc)return sunxi_ccu_probe(dev,soc);
	return ENODEV;
}

static const of_match h6_r_ccu_matches[]={
	{"allwinner,sun50i-h6-r-ccu",&h6_r_soc},
	{"allwinner,sun50i-h616-r-ccu",&h616_r_soc},
	{NULL,NULL},
};

static driver h6_r_ccu_driver={
	.id="sun50i-h6-r-ccu",
	.name="Allwinner H6/H616 R_CCU",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(sunxi_ccu_data),
	.probe=h6_r_ccu_probe,
	.remove=sunxi_ccu_remove,
	.of=(of_match*)h6_r_ccu_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(h6_r_ccu_driver);
