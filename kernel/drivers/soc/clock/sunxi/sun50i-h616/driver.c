#include "h616-clock-data.h"

enum{
	RST_MBUS,RST_BUS_DE,RST_BUS_DEINTERLACE,RST_BUS_GPU,RST_BUS_CE,
	RST_BUS_VE,RST_BUS_DMA,RST_BUS_HSTIMER,RST_BUS_DBG,RST_BUS_PSI,
	RST_BUS_PWM,RST_BUS_IOMMU,RST_BUS_DRAM,RST_BUS_NAND,RST_BUS_MMC0,
	RST_BUS_MMC1,RST_BUS_MMC2,RST_BUS_UART0,RST_BUS_UART1,RST_BUS_UART2,
	RST_BUS_UART3,RST_BUS_UART4,RST_BUS_UART5,RST_BUS_I2C0,RST_BUS_I2C1,
	RST_BUS_I2C2,RST_BUS_I2C3,RST_BUS_I2C4,RST_BUS_SPI0,RST_BUS_SPI1,
	RST_BUS_EMAC0,RST_BUS_EMAC1,RST_BUS_TS,RST_BUS_THS,RST_BUS_SPDIF,
	RST_BUS_DMIC,RST_BUS_AUDIO_CODEC,RST_BUS_AUDIO_HUB,RST_USB_PHY0,
	RST_USB_PHY1,RST_USB_PHY2,RST_USB_PHY3,RST_BUS_OHCI0,RST_BUS_OHCI1,
	RST_BUS_OHCI2,RST_BUS_OHCI3,RST_BUS_EHCI0,RST_BUS_EHCI1,
	RST_BUS_EHCI2,RST_BUS_EHCI3,RST_BUS_OTG,RST_BUS_HDMI,
	RST_BUS_HDMI_SUB,RST_BUS_TCON_TOP,RST_BUS_TCON_TV0,RST_BUS_TCON_TV1,
	RST_BUS_TVE_TOP,RST_BUS_TVE0,RST_BUS_HDCP,RST_BUS_KEYADC,
	RST_BUS_GPADC,RST_BUS_TCON_LCD0,RST_BUS_TCON_LCD1,RST_BUS_LVDS,
	RST_NUMBER,
};

static const sunxi_ccu_reset_desc h616_resets[RST_NUMBER]={
	[RST_MBUS]=SUNXI_CCU_RESET(0x540,30),
	[RST_BUS_DE]=SUNXI_CCU_RESET(0x60c,16),
	[RST_BUS_DEINTERLACE]=SUNXI_CCU_RESET(0x62c,16),
	[RST_BUS_GPU]=SUNXI_CCU_RESET(0x67c,16),
	[RST_BUS_CE]=SUNXI_CCU_RESET(0x68c,16),
	[RST_BUS_VE]=SUNXI_CCU_RESET(0x69c,16),
	[RST_BUS_DMA]=SUNXI_CCU_RESET(0x70c,16),
	[RST_BUS_HSTIMER]=SUNXI_CCU_RESET(0x73c,16),
	[RST_BUS_DBG]=SUNXI_CCU_RESET(0x78c,16),
	[RST_BUS_PSI]=SUNXI_CCU_RESET(0x79c,16),
	[RST_BUS_PWM]=SUNXI_CCU_RESET(0x7ac,16),
	[RST_BUS_IOMMU]=SUNXI_CCU_RESET(0x7bc,16),
	[RST_BUS_DRAM]=SUNXI_CCU_RESET(0x80c,16),
	[RST_BUS_NAND]=SUNXI_CCU_RESET(0x82c,16),
	[RST_BUS_MMC0]=SUNXI_CCU_RESET(0x84c,16),
	[RST_BUS_MMC1]=SUNXI_CCU_RESET(0x84c,17),
	[RST_BUS_MMC2]=SUNXI_CCU_RESET(0x84c,18),
	[RST_BUS_UART0]=SUNXI_CCU_RESET(0x90c,16),
	[RST_BUS_UART1]=SUNXI_CCU_RESET(0x90c,17),
	[RST_BUS_UART2]=SUNXI_CCU_RESET(0x90c,18),
	[RST_BUS_UART3]=SUNXI_CCU_RESET(0x90c,19),
	[RST_BUS_UART4]=SUNXI_CCU_RESET(0x90c,20),
	[RST_BUS_UART5]=SUNXI_CCU_RESET(0x90c,21),
	[RST_BUS_I2C0]=SUNXI_CCU_RESET(0x91c,16),
	[RST_BUS_I2C1]=SUNXI_CCU_RESET(0x91c,17),
	[RST_BUS_I2C2]=SUNXI_CCU_RESET(0x91c,18),
	[RST_BUS_I2C3]=SUNXI_CCU_RESET(0x91c,19),
	[RST_BUS_I2C4]=SUNXI_CCU_RESET(0x91c,20),
	[RST_BUS_SPI0]=SUNXI_CCU_RESET(0x96c,16),
	[RST_BUS_SPI1]=SUNXI_CCU_RESET(0x96c,17),
	[RST_BUS_EMAC0]=SUNXI_CCU_RESET(0x97c,16),
	[RST_BUS_EMAC1]=SUNXI_CCU_RESET(0x97c,17),
	[RST_BUS_TS]=SUNXI_CCU_RESET(0x9bc,16),
	[RST_BUS_THS]=SUNXI_CCU_RESET(0x9fc,16),
	[RST_BUS_SPDIF]=SUNXI_CCU_RESET(0xa2c,16),
	[RST_BUS_DMIC]=SUNXI_CCU_RESET(0xa4c,16),
	[RST_BUS_AUDIO_CODEC]=SUNXI_CCU_RESET(0xa5c,16),
	[RST_BUS_AUDIO_HUB]=SUNXI_CCU_RESET(0xa6c,16),
	[RST_USB_PHY0]=SUNXI_CCU_RESET(0xa70,30),
	[RST_USB_PHY1]=SUNXI_CCU_RESET(0xa74,30),
	[RST_USB_PHY2]=SUNXI_CCU_RESET(0xa78,30),
	[RST_USB_PHY3]=SUNXI_CCU_RESET(0xa7c,30),
	[RST_BUS_OHCI0]=SUNXI_CCU_RESET(0xa8c,16),
	[RST_BUS_OHCI1]=SUNXI_CCU_RESET(0xa8c,17),
	[RST_BUS_OHCI2]=SUNXI_CCU_RESET(0xa8c,18),
	[RST_BUS_OHCI3]=SUNXI_CCU_RESET(0xa8c,19),
	[RST_BUS_EHCI0]=SUNXI_CCU_RESET(0xa8c,20),
	[RST_BUS_EHCI1]=SUNXI_CCU_RESET(0xa8c,21),
	[RST_BUS_EHCI2]=SUNXI_CCU_RESET(0xa8c,22),
	[RST_BUS_EHCI3]=SUNXI_CCU_RESET(0xa8c,23),
	[RST_BUS_OTG]=SUNXI_CCU_RESET(0xa8c,24),
	[RST_BUS_HDMI]=SUNXI_CCU_RESET(0xb1c,16),
	[RST_BUS_HDMI_SUB]=SUNXI_CCU_RESET(0xb1c,17),
	[RST_BUS_TCON_TOP]=SUNXI_CCU_RESET(0xb5c,16),
	[RST_BUS_TCON_TV0]=SUNXI_CCU_RESET(0xb9c,16),
	[RST_BUS_TCON_TV1]=SUNXI_CCU_RESET(0xb9c,17),
	[RST_BUS_TVE_TOP]=SUNXI_CCU_RESET(0xbbc,16),
	[RST_BUS_TVE0]=SUNXI_CCU_RESET(0xbbc,17),
	[RST_BUS_HDCP]=SUNXI_CCU_RESET(0xc4c,16),
	[RST_BUS_KEYADC]=SUNXI_CCU_RESET(0xa9c,16),
	[RST_BUS_GPADC]=SUNXI_CCU_RESET(0x9ec,16),
	[RST_BUS_TCON_LCD0]=SUNXI_CCU_RESET(0xb7c,16),
	[RST_BUS_TCON_LCD1]=SUNXI_CCU_RESET(0xb7c,17),
	[RST_BUS_LVDS]=SUNXI_CCU_RESET(0xbac,16),
};

static int h616_ccu_init(sunxi_ccu_data*d){
	static const uint16_t pll_regs[]={
		0x000,0x010,0x018,0x020,0x028,0x030,
		0x040,0x048,0x050,0x058,0x060,0x078,
	};
	static const uint16_t video_regs[]={0x040,0x048,0x050};
	static const uint16_t usb_regs[]={0xa70,0xa74,0xa78,0xa7c};
	uint32_t value;
	unsigned i;
	for(i=0;i<ARRAY_SIZE(pll_regs);i++){
		value=mmio_read32((void*)(d->base+pll_regs[i]));
		mmio_write32((void*)(d->base+pll_regs[i]),value|BIT(29)|BIT(27));
	}
	for(i=0;i<ARRAY_SIZE(video_regs);i++){
		value=mmio_read32((void*)(d->base+video_regs[i]));
		mmio_write32((void*)(d->base+video_regs[i]),value&~BIT(0));
	}
	for(i=0;i<ARRAY_SIZE(usb_regs);i++){
		value=mmio_read32((void*)(d->base+usb_regs[i]));
		mmio_write32((void*)(d->base+usb_regs[i]),value&~(UINT32_C(3)<<24));
	}
	value=mmio_read32((void*)(d->base+0x078));
	mmio_write32((void*)(d->base+0x078),(value&~BIT(1))|BIT(0));
	value=mmio_read32((void*)(d->base+0x674));
	mmio_write32((void*)(d->base+0x674),(value&~UINT32_C(3))|2);
	value=mmio_read32((void*)(d->base+0xb10));
	mmio_write32((void*)(d->base+0xb10),value|BIT(24));
	return 0;
}

static sunxi_ccu_soc h616_ccu_soc={
	.resets=h616_resets,
	.reset_count=ARRAY_SIZE(h616_resets),
	.external_names={"hosc","losc","iosc"},
	.external_count=3,
	.reg_size=0x1000,
	.init=h616_ccu_init,
};

static int h616_ccu_probe(device*dev){
	h616_init_clock_data(&h616_ccu_soc);
	return sunxi_ccu_probe(dev,&h616_ccu_soc);
}

static of_match h616_ccu_of_match[]={
	{"allwinner,sun50i-h616-ccu",NULL},
	{NULL,NULL},
};

static driver h616_ccu_driver={
	.id="sun50i-h616-ccu",
	.name="Allwinner H616 CCU",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(sunxi_ccu_data),
	.probe=h616_ccu_probe,
	.remove=sunxi_ccu_remove,
	.of=h616_ccu_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(h616_ccu_driver);
