/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner A83T/H3/A64 PRCM CCU, based on Linux ccu-sun8i-r.
 */

#include "ccu.h"

enum{
	CLK_AR100,CLK_AHB0,CLK_APB0,CLK_APB0_PIO,CLK_APB0_IR,
	CLK_APB0_TIMER,CLK_APB0_RSB,CLK_APB0_UART,CLK_APB0_W1_RESERVED,
	CLK_APB0_I2C,CLK_APB0_TWD,CLK_IR,CLK_R_NUMBER,
};

enum{
	RST_APB0_IR,RST_APB0_TIMER,RST_APB0_RSB,RST_APB0_UART,
	RST_APB0_W1_RESERVED,RST_APB0_I2C,RST_R_NUMBER,
};

_Static_assert(CLK_AR100==0&&CLK_APB0_PIO==3&&CLK_APB0_W1_RESERVED==8&&
	CLK_APB0_I2C==9&&CLK_IR==11&&CLK_R_NUMBER==12,
	"sun8i R_CCU clock binding IDs changed");
_Static_assert(RST_APB0_IR==0&&RST_APB0_W1_RESERVED==4&&
	RST_APB0_I2C==5&&RST_R_NUMBER==6,
	"sun8i R_CCU reset binding IDs changed");

#define P1(_p) \
	.parent_count=1, \
	.parents={(_p)}
#define P2(_a,_b) \
	.parent_count=2, \
	.parents={(_a),(_b)}
#define P4(_a,_b,_c,_d) \
	.parent_count=4, \
	.parents={(_a),(_b),(_c),(_d)}
#define R_GATE(_id,_name,_bit) \
	[_id]={ \
		.name=(_name), \
		.kind=SUNXI_CCU_GATE, \
		.reg=0x028, \
		.gate=BIT(_bit), \
		P1(CLK_APB0) \
	}
#define R_COMMON_CLOCKS \
	[CLK_AR100]={ \
		.name="ar100", \
		.kind=SUNXI_CCU_DIV, \
		.reg=0x000, \
		.flags=SUNXI_CCU_M_POWER_OF_TWO, \
		.m=SUNXI_CCU_FIELD(4,2), \
		.prediv=SUNXI_CCU_FIELD(8,5), \
		.prediv_parent=2, \
		.mux_shift=16, \
		.mux_width=2, \
		P4(SUNXI_CCU_PARENT_LOSC,SUNXI_CCU_PARENT_HOSC, \
			SUNXI_CCU_PARENT_EXT3,SUNXI_CCU_PARENT_IOSC), \
	}, \
	[CLK_AHB0]={ \
		.name="ahb0", \
		.kind=SUNXI_CCU_FIXED_FACTOR, \
		.fixed_mult=1, \
		.fixed_div=1, \
		P1(CLK_AR100) \
	}, \
	[CLK_APB0]={ \
		.name="apb0", \
		.kind=SUNXI_CCU_DIV, \
		.reg=0x00c, \
		.m=SUNXI_CCU_FIELD(0,2), \
		P1(CLK_AHB0) \
	}, \
	R_GATE(CLK_APB0_PIO,"apb0-pio",0), \
	R_GATE(CLK_APB0_IR,"apb0-ir",1), \
	R_GATE(CLK_APB0_TIMER,"apb0-timer",2), \
	R_GATE(CLK_APB0_RSB,"apb0-rsb",3), \
	R_GATE(CLK_APB0_UART,"apb0-uart",4), \
	[CLK_APB0_W1_RESERVED]={ \
		.name="reserved-apb0-w1", \
		.kind=SUNXI_CCU_FIXED_FACTOR, \
		.fixed_mult=1, \
		.fixed_div=1, \
		P1(CLK_APB0) \
	}, \
	R_GATE(CLK_APB0_I2C,"apb0-i2c",6), \
	R_GATE(CLK_APB0_TWD,"apb0-twd",7)

static const sunxi_ccu_clock_desc h3_r_clocks[CLK_R_NUMBER]={
	R_COMMON_CLOCKS,
	[CLK_IR]={
		.name="ir",
		.kind=SUNXI_CCU_MP,
		.reg=0x054,
		.gate=BIT(31),
		.m=SUNXI_CCU_FIELD(0,4),
		.p=SUNXI_CCU_FIELD(16,2),
		.mux_shift=24,
		.mux_width=2,
		P2(SUNXI_CCU_PARENT_LOSC,SUNXI_CCU_PARENT_HOSC),
	},
};

static const sunxi_ccu_clock_desc a83t_r_clocks[CLK_R_NUMBER]={
	R_COMMON_CLOCKS,
	[CLK_IR]={
		.name="ir",
		.kind=SUNXI_CCU_MP,
		.reg=0x054,
		.gate=BIT(31),
		.m=SUNXI_CCU_FIELD(0,4),
		.p=SUNXI_CCU_FIELD(16,2),
		.mux_shift=24,
		.mux_width=2,
		.parent_divs={16,1},
		P2(SUNXI_CCU_PARENT_IOSC,SUNXI_CCU_PARENT_HOSC),
	},
};

static const bool a83t_a64_r_exported[CLK_R_NUMBER]={
	[CLK_AR100 ... CLK_APB0_UART]=true,
	[CLK_APB0_I2C ... CLK_IR]=true,
};

static const bool h3_r_exported[CLK_R_NUMBER]={
	[CLK_AR100 ... CLK_APB0_TIMER]=true,
	[CLK_APB0_UART]=true,
	[CLK_APB0_I2C ... CLK_IR]=true,
};

static const sunxi_ccu_reset_desc a83t_a64_r_resets[RST_R_NUMBER]={
	[RST_APB0_IR]=SUNXI_CCU_RESET(0x0b0,1),
	[RST_APB0_TIMER]=SUNXI_CCU_RESET(0x0b0,2),
	[RST_APB0_RSB]=SUNXI_CCU_RESET(0x0b0,3),
	[RST_APB0_UART]=SUNXI_CCU_RESET(0x0b0,4),
	[RST_APB0_I2C]=SUNXI_CCU_RESET(0x0b0,6),
};

static const sunxi_ccu_reset_desc h3_r_resets[RST_R_NUMBER]={
	[RST_APB0_IR]=SUNXI_CCU_RESET(0x0b0,1),
	[RST_APB0_TIMER]=SUNXI_CCU_RESET(0x0b0,2),
	[RST_APB0_UART]=SUNXI_CCU_RESET(0x0b0,4),
	[RST_APB0_I2C]=SUNXI_CCU_RESET(0x0b0,6),
};

#define R_EXTERNALS \
	.external_names={"hosc","losc","iosc","pll-periph"}, \
	.external_count=4, \
	.reg_size=0x100

static const sunxi_ccu_soc a83t_r_soc={
	.clocks=a83t_r_clocks,
	.clock_count=ARRAY_SIZE(a83t_r_clocks),
	.clock_exported=a83t_a64_r_exported,
	.resets=a83t_a64_r_resets,
	.reset_count=ARRAY_SIZE(a83t_a64_r_resets),
	R_EXTERNALS,
};

static const sunxi_ccu_soc h3_r_soc={
	.clocks=h3_r_clocks,
	.clock_count=ARRAY_SIZE(h3_r_clocks),
	.clock_exported=h3_r_exported,
	.resets=h3_r_resets,
	.reset_count=ARRAY_SIZE(h3_r_resets),
	R_EXTERNALS,
};

static const sunxi_ccu_soc a64_r_soc={
	.clocks=h3_r_clocks,
	.clock_count=ARRAY_SIZE(h3_r_clocks),
	.clock_exported=a83t_a64_r_exported,
	.resets=a83t_a64_r_resets,
	.reset_count=ARRAY_SIZE(a83t_a64_r_resets),
	R_EXTERNALS,
};

static int sun8i_r_ccu_probe(device*dev){
	const sunxi_ccu_soc*soc=dev&&dev->of.match?dev->of.match->data:NULL;
	if(soc)return sunxi_ccu_probe(dev,soc);
	return ENODEV;
}

static const of_match sun8i_r_ccu_matches[]={
	{"allwinner,sun8i-a83t-r-ccu",&a83t_r_soc},
	{"allwinner,sun8i-h3-r-ccu",&h3_r_soc},
	{"allwinner,sun50i-a64-r-ccu",&a64_r_soc},
	{NULL,NULL},
};

static driver sun8i_r_ccu_driver={
	.id="sun8i-r-ccu",
	.name="Allwinner A83T/H3/A64 R_CCU",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(sunxi_ccu_data),
	.probe=sun8i_r_ccu_probe,
	.remove=sunxi_ccu_remove,
	.of=(of_match*)sun8i_r_ccu_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(sun8i_r_ccu_driver);
