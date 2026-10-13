/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner F1C100S/F1C200S CCU, based on Linux ccu-suniv-f1c100s.
 */

#include "ccu.h"

enum{
	CLK_PLL_CPU,CLK_PLL_AUDIO_BASE,CLK_PLL_AUDIO,CLK_PLL_AUDIO_2X,
	CLK_PLL_AUDIO_4X,CLK_PLL_AUDIO_8X,CLK_PLL_VIDEO,CLK_PLL_VIDEO_2X,
	CLK_PLL_VE,CLK_PLL_DDR0,CLK_PLL_PERIPH,CLK_CPU,CLK_AHB,CLK_APB,
	CLK_BUS_DMA,CLK_BUS_MMC0,CLK_BUS_MMC1,CLK_BUS_DRAM,CLK_BUS_SPI0,
	CLK_BUS_SPI1,CLK_BUS_OTG,CLK_BUS_VE,CLK_BUS_LCD,
	CLK_BUS_DEINTERLACE,CLK_BUS_CSI,CLK_BUS_TVD,CLK_BUS_TVE,
	CLK_BUS_DE_BE,CLK_BUS_DE_FE,CLK_BUS_CODEC,CLK_BUS_SPDIF,CLK_BUS_IR,
	CLK_BUS_RSB,CLK_BUS_I2S0,CLK_BUS_I2C0,CLK_BUS_I2C1,CLK_BUS_I2C2,
	CLK_BUS_PIO,CLK_BUS_UART0,CLK_BUS_UART1,CLK_BUS_UART2,CLK_MMC0,
	CLK_MMC0_SAMPLE,CLK_MMC0_OUTPUT,CLK_MMC1,CLK_MMC1_SAMPLE,
	CLK_MMC1_OUTPUT,CLK_I2S,CLK_SPDIF,CLK_USB_PHY0,CLK_DRAM_VE,
	CLK_DRAM_CSI,CLK_DRAM_DEINTERLACE,CLK_DRAM_TVD,CLK_DRAM_DE_FE,
	CLK_DRAM_DE_BE,CLK_DE_BE,CLK_DE_FE,CLK_TCON,CLK_DEINTERLACE,
	CLK_TVE2_CLK,CLK_TVE1_CLK,CLK_TVD,CLK_CSI,CLK_VE,CLK_CODEC,CLK_AVS,
	CLK_IR,CLK_NUMBER,
};

#define PARENT1(_parent) \
	.parent_count=1, \
	.parents={(_parent)}
#define PARENT2(_p0,_p1) \
	.parent_count=2, \
	.parents={(_p0),(_p1)}
#define PARENT3(_p0,_p1,_p2) \
	.parent_count=3, \
	.parents={(_p0),(_p1),(_p2)}
#define PARENT4(_p0,_p1,_p2,_p3) \
	.parent_count=4, \
	.parents={(_p0),(_p1),(_p2),(_p3)}
#define GATE(_name,_reg,_bit,_parent) \
	{ \
		.name=(_name), \
		.kind=SUNXI_CCU_GATE, \
		.reg=(_reg), \
		.gate=BIT(_bit), \
		PARENT1(_parent) \
	}
#define FACTOR(_name,_parent,_mult,_div,_flags) \
	{ \
		.name=(_name), \
		.kind=SUNXI_CCU_FIXED_FACTOR, \
		.fixed_mult=(_mult), \
		.fixed_div=(_div), \
		.flags=(_flags), \
		PARENT1(_parent) \
	}
#define BUS_GATE(_id,_name,_reg,_bit,_parent) \
	[_id]=GATE(_name,_reg,_bit,_parent)

static const sunxi_ccu_clock_desc suniv_clocks[CLK_NUMBER]={
	[CLK_PLL_CPU]={
		.name="pll-cpu",
		.kind=SUNXI_CCU_PLL_NKMP,
		.reg=0x000,
		.gate=BIT(31),
		.relock=BIT(31),
		.n=SUNXI_CCU_FIELD(8,5),
		.k=SUNXI_CCU_FIELD(4,2),
		.m=SUNXI_CCU_FIELD(0,2),
		.p=SUNXI_CCU_FIELD_MAX(16,2,4),
		PARENT1(SUNXI_CCU_PARENT_HOSC),
	},
	[CLK_PLL_AUDIO_BASE]={
		.name="pll-audio-base",
		.kind=SUNXI_CCU_PLL_NM,
		.reg=0x008,
		.gate=BIT(31),
		.n=SUNXI_CCU_FIELD(8,7),
		.m=SUNXI_CCU_FIELD(0,5),
		PARENT1(SUNXI_CCU_PARENT_HOSC),
	},
	[CLK_PLL_AUDIO]=FACTOR("pll-audio",CLK_PLL_AUDIO_BASE,1,4,
		SUNXI_CCU_SET_RATE_PARENT),
	[CLK_PLL_AUDIO_2X]=FACTOR("pll-audio-2x",CLK_PLL_AUDIO_BASE,1,2,
		SUNXI_CCU_SET_RATE_PARENT),
	[CLK_PLL_AUDIO_4X]=FACTOR("pll-audio-4x",CLK_PLL_AUDIO_BASE,1,1,
		SUNXI_CCU_SET_RATE_PARENT),
	[CLK_PLL_AUDIO_8X]=FACTOR("pll-audio-8x",CLK_PLL_AUDIO_BASE,2,1,
		SUNXI_CCU_SET_RATE_PARENT),
	[CLK_PLL_VIDEO]={
		.name="pll-video",
		.kind=SUNXI_CCU_PLL_NM,
		.reg=0x010,
		.gate=BIT(31),
		.flags=SUNXI_CCU_VIDEO_FRAC,
		.n=SUNXI_CCU_FIELD(8,7),
		.m=SUNXI_CCU_FIELD(0,4),
		PARENT1(SUNXI_CCU_PARENT_HOSC),
	},
	[CLK_PLL_VIDEO_2X]=FACTOR("pll-video-2x",CLK_PLL_VIDEO,2,1,0),
	[CLK_PLL_VE]={
		.name="pll-ve",
		.kind=SUNXI_CCU_PLL_NM,
		.reg=0x018,
		.gate=BIT(31),
		.flags=SUNXI_CCU_VIDEO_FRAC,
		.n=SUNXI_CCU_FIELD(8,7),
		.m=SUNXI_CCU_FIELD(0,4),
		PARENT1(SUNXI_CCU_PARENT_HOSC),
	},
	[CLK_PLL_DDR0]={
		.name="pll-ddr",
		.kind=SUNXI_CCU_PLL_NKMP,
		.reg=0x020,
		.gate=BIT(31),
		.flags=SUNXI_CCU_CRITICAL,
		.n=SUNXI_CCU_FIELD(8,5),
		.k=SUNXI_CCU_FIELD(4,2),
		.m=SUNXI_CCU_FIELD(0,2),PARENT1(SUNXI_CCU_PARENT_HOSC),
	},
	[CLK_PLL_PERIPH]={
		.name="pll-periph",
		.kind=SUNXI_CCU_PLL_NK,
		.reg=0x028,
		.gate=BIT(31),
		.n=SUNXI_CCU_FIELD(8,5),
		.k=SUNXI_CCU_FIELD(4,2),
		PARENT1(SUNXI_CCU_PARENT_HOSC),
	},
	[CLK_CPU]={
		.name="cpu",
		.kind=SUNXI_CCU_MUX,
		.reg=0x050,
		.flags=SUNXI_CCU_CRITICAL|SUNXI_CCU_SET_RATE_PARENT,
		.mux_shift=16,
		.mux_width=2,
		PARENT4(SUNXI_CCU_PARENT_LOSC,SUNXI_CCU_PARENT_HOSC,
			CLK_PLL_CPU,CLK_PLL_CPU),
	},
	[CLK_AHB]={
		.name="ahb",
		.kind=SUNXI_CCU_DIV,
		.reg=0x054,
		.flags=SUNXI_CCU_M_POWER_OF_TWO|SUNXI_CCU_AHB_PREDIV,
		.mux_shift=12,
		.mux_width=2,
		.m=SUNXI_CCU_FIELD(4,2),
		PARENT4(SUNXI_CCU_PARENT_LOSC,SUNXI_CCU_PARENT_HOSC,
			CLK_CPU,CLK_PLL_PERIPH),
	},
	[CLK_APB]={
		.name="apb",
		.kind=SUNXI_CCU_DIV,
		.reg=0x054,
		.flags=SUNXI_CCU_DIV_APB_TABLE,
		.m=SUNXI_CCU_FIELD(8,2),
		PARENT1(CLK_AHB),
	},
	BUS_GATE(CLK_BUS_DMA,"bus-dma",0x060,6,CLK_AHB),
	BUS_GATE(CLK_BUS_MMC0,"bus-mmc0",0x060,8,CLK_AHB),
	BUS_GATE(CLK_BUS_MMC1,"bus-mmc1",0x060,9,CLK_AHB),
	BUS_GATE(CLK_BUS_DRAM,"bus-dram",0x060,14,CLK_AHB),
	BUS_GATE(CLK_BUS_SPI0,"bus-spi0",0x060,20,CLK_AHB),
	BUS_GATE(CLK_BUS_SPI1,"bus-spi1",0x060,21,CLK_AHB),
	BUS_GATE(CLK_BUS_OTG,"bus-otg",0x060,24,CLK_AHB),
	BUS_GATE(CLK_BUS_VE,"bus-ve",0x064,0,CLK_AHB),
	BUS_GATE(CLK_BUS_LCD,"bus-lcd",0x064,4,CLK_AHB),
	BUS_GATE(CLK_BUS_DEINTERLACE,"bus-deinterlace",0x064,5,CLK_AHB),
	BUS_GATE(CLK_BUS_CSI,"bus-csi",0x064,8,CLK_AHB),
	BUS_GATE(CLK_BUS_TVD,"bus-tvd",0x064,9,CLK_AHB),
	BUS_GATE(CLK_BUS_TVE,"bus-tve",0x064,10,CLK_AHB),
	BUS_GATE(CLK_BUS_DE_BE,"bus-de-be",0x064,12,CLK_AHB),
	BUS_GATE(CLK_BUS_DE_FE,"bus-de-fe",0x064,14,CLK_AHB),
	BUS_GATE(CLK_BUS_CODEC,"bus-codec",0x068,0,CLK_APB),
	BUS_GATE(CLK_BUS_SPDIF,"bus-spdif",0x068,1,CLK_APB),
	BUS_GATE(CLK_BUS_IR,"bus-ir",0x068,2,CLK_APB),
	BUS_GATE(CLK_BUS_RSB,"bus-rsb",0x068,3,CLK_APB),
	BUS_GATE(CLK_BUS_I2S0,"bus-i2s0",0x068,12,CLK_APB),
	BUS_GATE(CLK_BUS_I2C0,"bus-i2c0",0x068,16,CLK_APB),
	BUS_GATE(CLK_BUS_I2C1,"bus-i2c1",0x068,17,CLK_APB),
	BUS_GATE(CLK_BUS_I2C2,"bus-i2c2",0x068,18,CLK_APB),
	BUS_GATE(CLK_BUS_PIO,"bus-pio",0x068,19,CLK_APB),
	BUS_GATE(CLK_BUS_UART0,"bus-uart0",0x068,20,CLK_APB),
	BUS_GATE(CLK_BUS_UART1,"bus-uart1",0x068,21,CLK_APB),
	BUS_GATE(CLK_BUS_UART2,"bus-uart2",0x068,22,CLK_APB),
	[CLK_MMC0]={
		.name="mmc0",
		.kind=SUNXI_CCU_MP,
		.reg=0x088,
		.gate=BIT(31),
		.m=SUNXI_CCU_FIELD(0,4),
		.p=SUNXI_CCU_FIELD(16,2),
		.mux_shift=24,
		.mux_width=2,
		PARENT2(SUNXI_CCU_PARENT_HOSC,
			CLK_PLL_PERIPH),
	},
	[CLK_MMC0_SAMPLE]={
		.name="mmc0_sample",
		.kind=SUNXI_CCU_PHASE,
		.reg=0x088,
		.phase={
			.shift=20,
			.width=3,
		},
		PARENT1(CLK_MMC0)
	},
	[CLK_MMC0_OUTPUT]={
		.name="mmc0_output",
		.kind=SUNXI_CCU_PHASE,
		.reg=0x088,
		.phase={
			.shift=8,
			.width=3,
		},
		PARENT1(CLK_MMC0)
	},
	[CLK_MMC1]={
		.name="mmc1",
		.kind=SUNXI_CCU_MP,
		.reg=0x08c,
		.gate=BIT(31),
		.m=SUNXI_CCU_FIELD(0,4),
		.p=SUNXI_CCU_FIELD(16,2),
		.mux_shift=24,
		.mux_width=2,
		PARENT2(SUNXI_CCU_PARENT_HOSC,
			CLK_PLL_PERIPH),
	},
	[CLK_MMC1_SAMPLE]={
		.name="mmc1_sample",
		.kind=SUNXI_CCU_PHASE,
		.reg=0x08c,
		.phase={
			.shift=20,
			.width=3,
		},
		PARENT1(CLK_MMC1)
	},
	[CLK_MMC1_OUTPUT]={
		.name="mmc1_output",
		.kind=SUNXI_CCU_PHASE,
		.reg=0x08c,
		.phase={
			.shift=8,
			.width=3,
		},
		PARENT1(CLK_MMC1)
	},
	[CLK_I2S]={
		.name="i2s",
		.kind=SUNXI_CCU_MUX,
		.reg=0x0b0,
		.gate=BIT(31),
		.mux_shift=16,
		.mux_width=2,
		PARENT4(CLK_PLL_AUDIO_8X,CLK_PLL_AUDIO_4X,
			CLK_PLL_AUDIO_2X,CLK_PLL_AUDIO),
	},
	[CLK_SPDIF]={
		.name="spdif",
		.kind=SUNXI_CCU_MUX,
		.reg=0x0b4,
		.gate=BIT(31),
		.mux_shift=16,
		.mux_width=2,
		PARENT4(CLK_PLL_AUDIO_8X,CLK_PLL_AUDIO_4X,
			CLK_PLL_AUDIO_2X,CLK_PLL_AUDIO),
	},
	[CLK_USB_PHY0]=GATE("usb-phy0",0x0cc,1,SUNXI_CCU_PARENT_HOSC),
	[CLK_DRAM_VE]=GATE("dram-ve",0x100,0,CLK_PLL_DDR0),
	[CLK_DRAM_CSI]=GATE("dram-csi",0x100,1,CLK_PLL_DDR0),
	[CLK_DRAM_DEINTERLACE]=GATE("dram-deinterlace",0x100,2,CLK_PLL_DDR0),
	[CLK_DRAM_TVD]=GATE("dram-tvd",0x100,3,CLK_PLL_DDR0),
	[CLK_DRAM_DE_FE]=GATE("dram-de-fe",0x100,24,CLK_PLL_DDR0),
	[CLK_DRAM_DE_BE]=GATE("dram-de-be",0x100,26,CLK_PLL_DDR0),
	[CLK_DE_BE]={
		.name="de-be",
		.kind=SUNXI_CCU_DIV,
		.reg=0x104,
		.gate=BIT(31),
		.m=SUNXI_CCU_FIELD(0,4),
		.mux_shift=24,
		.mux_width=3,
		PARENT2(CLK_PLL_VIDEO,CLK_PLL_PERIPH),
		.mux_values={0,2},
	},
	[CLK_DE_FE]={
		.name="de-fe",
		.kind=SUNXI_CCU_DIV,
		.reg=0x10c,
		.gate=BIT(31),
		.m=SUNXI_CCU_FIELD(0,4),
		.mux_shift=24,
		.mux_width=3,
		PARENT2(CLK_PLL_VIDEO,CLK_PLL_PERIPH),
		.mux_values={0,2},
	},
	[CLK_TCON]={
		.name="tcon",
		.kind=SUNXI_CCU_MUX,
		.reg=0x118,
		.gate=BIT(31),
		.flags=SUNXI_CCU_SET_RATE_PARENT,
		.mux_shift=24,
		.mux_width=3,
		PARENT2(CLK_PLL_VIDEO,CLK_PLL_VIDEO_2X),
		.mux_values={0,2},
	},
	[CLK_DEINTERLACE]={
		.name="deinterlace",
		.kind=SUNXI_CCU_DIV,
		.reg=0x11c,
		.gate=BIT(31),
		.m=SUNXI_CCU_FIELD(0,4),
		.mux_shift=24,
		.mux_width=3,
		PARENT2(CLK_PLL_VIDEO,CLK_PLL_VIDEO_2X),
		.mux_values={0,2},
	},
	[CLK_TVE2_CLK]={
		.name="tve-clk2",
		.kind=SUNXI_CCU_DIV,
		.reg=0x120,
		.gate=BIT(31),
		.m=SUNXI_CCU_FIELD(0,4),
		.mux_shift=24,
		.mux_width=3,
		PARENT2(CLK_PLL_VIDEO,CLK_PLL_VIDEO_2X),
		.mux_values={0,2},
	},
	[CLK_TVE1_CLK]={
		.name="tve-clk1",
		.kind=SUNXI_CCU_DIV,
		.reg=0x120,
		.gate=BIT(15),
		.m=SUNXI_CCU_FIELD(8,1),
		PARENT1(CLK_TVE2_CLK),
	},
	[CLK_TVD]={
		.name="tvd",
		.kind=SUNXI_CCU_DIV,
		.reg=0x124,
		.gate=BIT(31),
		.m=SUNXI_CCU_FIELD(0,4),
		.mux_shift=24,
		.mux_width=3,
		PARENT3(CLK_PLL_VIDEO,SUNXI_CCU_PARENT_HOSC,CLK_PLL_VIDEO_2X),
	},
	[CLK_CSI]={
		.name="csi",
		.kind=SUNXI_CCU_DIV,
		.reg=0x120,
		.gate=BIT(15),
		.m=SUNXI_CCU_FIELD(0,4),
		.mux_shift=8,
		.mux_width=3,
		PARENT2(CLK_PLL_VIDEO,SUNXI_CCU_PARENT_HOSC),
		.mux_values={0,5},
	},
	[CLK_VE]=GATE("ve",0x13c,31,CLK_PLL_AUDIO),
	[CLK_CODEC]=GATE("codec",0x140,31,CLK_PLL_AUDIO),
	[CLK_AVS]=GATE("avs",0x144,31,SUNXI_CCU_PARENT_HOSC),
	[CLK_IR]={
		.name="ir",
		.kind=SUNXI_CCU_MP,
		.reg=0x0b8,
		.gate=BIT(31),
		.m=SUNXI_CCU_FIELD(0,4),
		.p=SUNXI_CCU_FIELD(16,2),
		.mux_shift=24,
		.mux_width=2,
		PARENT2(SUNXI_CCU_PARENT_LOSC,SUNXI_CCU_PARENT_HOSC),
	},
};

enum{
	RST_USB_PHY0,RST_BUS_DMA,RST_BUS_MMC0,RST_BUS_MMC1,RST_BUS_DRAM,
	RST_BUS_SPI0,RST_BUS_SPI1,RST_BUS_OTG,RST_BUS_VE,RST_BUS_LCD,
	RST_BUS_DEINTERLACE,RST_BUS_CSI,RST_BUS_TVD,RST_BUS_TVE,
	RST_BUS_DE_BE,RST_BUS_DE_FE,RST_BUS_CODEC,RST_BUS_SPDIF,RST_BUS_IR,
	RST_BUS_RSB,RST_BUS_I2S0,RST_BUS_I2C0,RST_BUS_I2C1,RST_BUS_I2C2,
	RST_BUS_UART0,RST_BUS_UART1,RST_BUS_UART2,RST_NUMBER,
};

static const sunxi_ccu_reset_desc suniv_resets[RST_NUMBER]={
	[RST_USB_PHY0]=SUNXI_CCU_RESET(0x0cc,0),
	[RST_BUS_DMA]=SUNXI_CCU_RESET(0x2c0,6),
	[RST_BUS_MMC0]=SUNXI_CCU_RESET(0x2c0,8),
	[RST_BUS_MMC1]=SUNXI_CCU_RESET(0x2c0,9),
	[RST_BUS_DRAM]=SUNXI_CCU_RESET(0x2c0,14),
	[RST_BUS_SPI0]=SUNXI_CCU_RESET(0x2c0,20),
	[RST_BUS_SPI1]=SUNXI_CCU_RESET(0x2c0,21),
	[RST_BUS_OTG]=SUNXI_CCU_RESET(0x2c0,24),
	[RST_BUS_VE]=SUNXI_CCU_RESET(0x2c4,0),
	[RST_BUS_LCD]=SUNXI_CCU_RESET(0x2c4,4),
	[RST_BUS_DEINTERLACE]=SUNXI_CCU_RESET(0x2c4,5),
	[RST_BUS_CSI]=SUNXI_CCU_RESET(0x2c4,8),
	[RST_BUS_TVD]=SUNXI_CCU_RESET(0x2c4,9),
	[RST_BUS_TVE]=SUNXI_CCU_RESET(0x2c4,10),
	[RST_BUS_DE_BE]=SUNXI_CCU_RESET(0x2c4,12),
	[RST_BUS_DE_FE]=SUNXI_CCU_RESET(0x2c4,14),
	[RST_BUS_CODEC]=SUNXI_CCU_RESET(0x2d0,0),
	[RST_BUS_SPDIF]=SUNXI_CCU_RESET(0x2d0,1),
	[RST_BUS_IR]=SUNXI_CCU_RESET(0x2d0,2),
	[RST_BUS_RSB]=SUNXI_CCU_RESET(0x2d0,3),
	[RST_BUS_I2S0]=SUNXI_CCU_RESET(0x2d0,12),
	[RST_BUS_I2C0]=SUNXI_CCU_RESET(0x2d0,16),
	[RST_BUS_I2C1]=SUNXI_CCU_RESET(0x2d0,17),
	[RST_BUS_I2C2]=SUNXI_CCU_RESET(0x2d0,18),
	[RST_BUS_UART0]=SUNXI_CCU_RESET(0x2d0,20),
	[RST_BUS_UART1]=SUNXI_CCU_RESET(0x2d0,21),
	[RST_BUS_UART2]=SUNXI_CCU_RESET(0x2d0,22),
};

static int suniv_ccu_init(sunxi_ccu_data*d){
	uint32_t value=mmio_read32((void*)(d->base+0x008));
	value&=~(UINT32_C(0xf)<<16);
	mmio_write32((void*)(d->base+0x008),value|(UINT32_C(3)<<16));
	return 0;
}

static const sunxi_ccu_rate_switch suniv_rate_switches[]={
	{.clock_id=CLK_PLL_CPU,.mux_id=CLK_CPU,.safe_parent=1},
};

static const sunxi_ccu_soc suniv_ccu_soc={
	.clocks=suniv_clocks,
	.clock_count=ARRAY_SIZE(suniv_clocks),
	.resets=suniv_resets,
	.reset_count=ARRAY_SIZE(suniv_resets),
	.external_names={"hosc","losc"},
	.external_count=2,
	.reg_size=0x400,
	.rate_switches=suniv_rate_switches,
	.rate_switch_count=ARRAY_SIZE(suniv_rate_switches),
	.init=suniv_ccu_init,
};

static int suniv_ccu_probe(device*dev){
	return sunxi_ccu_probe(dev,&suniv_ccu_soc);
}

static of_match suniv_ccu_of_match[]={
	{"allwinner,suniv-f1c100s-ccu",NULL},
	{NULL,NULL},
};

static driver suniv_ccu_driver={
	.id="suniv-ccu",
	.name="Allwinner F1C100S CCU",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(sunxi_ccu_data),
	.probe=suniv_ccu_probe,
	.remove=sunxi_ccu_remove,
	.of=suniv_ccu_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(suniv_ccu_driver);
