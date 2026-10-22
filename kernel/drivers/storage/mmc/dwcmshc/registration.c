/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Synopsys DesignWare Cores Mobile Storage Host Controller registration. */

#include "dwcmshc.h"

#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <kernel/core/initdata.h>
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/core/of.h>
#include <platform.h>

#define SDHCI_HOST_CONTROL 0x28U
#define SDHCI_TIMEOUT_CONTROL 0x2eU
#define SDHCI_INT_STATUS 0x30U
#define SDHCI_INT_ENABLE 0x34U
#define SDHCI_SIGNAL_ENABLE 0x38U
#define SDHCI_HOST_CONTROL2 0x3eU
#define SDHCI_CAPABILITIES 0x40U
#define SDHCI_HOST_VERSION 0xfeU
#define SDHCI_CTRL_ADMA32 BIT(4)
#define SDHCI_CTRL_ADMA64 (BIT(3)|BIT(4))
#define SDHCI_RESET_ALL BIT(0)
#define SDHCI_INT_RESPONSE BIT(0)
#define SDHCI_INT_DATA_END BIT(1)
#define SDHCI_INT_DMA_END BIT(3)
#define SDHCI_INT_SPACE_AVAIL BIT(4)
#define SDHCI_INT_DATA_AVAIL BIT(5)
#define SDHCI_INT_ERROR_MASK 0xffff8000U
#define SDHCI_INT_REQUEST_MASK (SDHCI_INT_RESPONSE|SDHCI_INT_DATA_END|SDHCI_INT_DMA_END|SDHCI_INT_SPACE_AVAIL|SDHCI_INT_DATA_AVAIL|SDHCI_INT_ERROR_MASK)
#define SDHCI_CTRL_V4_MODE BIT(12)
#define SDHCI_CTRL_64BIT_ADDR BIT(13)
#define SDHCI_CAN_DO_ADMA2 BIT(19)
#define SDHCI_CAN_64BIT_V4 BIT(27)
#define SDHCI_CAN_64BIT BIT(28)
#define DWCMSHC_VENDOR_AREA1 0xe8U
#define DWCMSHC_VENDOR_AREA2 0xeaU
#define DWCMSHC_AREA_MASK 0xfffU
#define DWCMSHC_HOST_CTRL3 0x08U
#define DWCMSHC_DLL_TXCLK 0x808U
#define DWCMSHC_DLL_STRBIN 0x80cU

static const dwcmshc_cfg generic_cfg={.type=DWCMSHC_GENERIC};
static const dwcmshc_cfg rk3568_cfg={.type=DWCMSHC_RK3568,.revision=0,.rockchip=true,.require_all_clocks=true};
static const dwcmshc_cfg rk3576_cfg={.type=DWCMSHC_RK3576,.revision=1,.rockchip=true,.require_all_clocks=true};
static const dwcmshc_cfg rk3588_cfg={.type=DWCMSHC_RK3588,.revision=1,.rockchip=true,.require_all_clocks=true};
static const dwcmshc_cfg cv18xx_cfg={.type=DWCMSHC_CV18XX};
static const dwcmshc_cfg th1520_cfg={.type=DWCMSHC_TH1520,.v4_mode=true};
static const dwcmshc_cfg sg2042_cfg={.type=DWCMSHC_SG2042};
static const dwcmshc_cfg eic7700_cfg={.type=DWCMSHC_EIC7700};
static const dwcmshc_cfg k230_emmc_cfg={.type=DWCMSHC_K230_EMMC,.fixed_1v8=true,.require_all_clocks=true};
static const dwcmshc_cfg k230_sdio_cfg={.type=DWCMSHC_K230_SDIO,.require_all_clocks=true};
static const dwcmshc_cfg hpe_cfg={.type=DWCMSHC_HPE_GSC,.v4_mode=true};
static const dwcmshc_cfg arasan_cfg={.type=DWCMSHC_ARASAN,.arasan=true};

static of_match dwc_of_match[]={
	{"rockchip,rk3399-sdhci-5.1",&arasan_cfg},
	{"intel,lgm-sdhci-5.1-emmc",&arasan_cfg},
	{"intel,lgm-sdhci-5.1-sdxc",&arasan_cfg},
	{"intel,keembay-sdhci-5.1-emmc",&arasan_cfg},
	{"intel,keembay-sdhci-5.1-sd",&arasan_cfg},
	{"intel,keembay-sdhci-5.1-sdio",&arasan_cfg},
	{"axiado,ax3000-sdhci-5.1-emmc",&arasan_cfg},
	{"arasan,sdhci-8.9a",&arasan_cfg},
	{"arasan,sdhci-5.1",&arasan_cfg},
	{"arasan,sdhci-4.9a",&arasan_cfg},
	{"xlnx,zynqmp-8.9a",&arasan_cfg},
	{"xlnx,versal-8.9a",&arasan_cfg},
	{"xlnx,versal-net-emmc",&arasan_cfg},
	{"canaan,k230-emmc",&k230_emmc_cfg},
	{"canaan,k230-sdio",&k230_sdio_cfg},
	{"rockchip,rk3588-dwcmshc",&rk3588_cfg},
	{"rockchip,rk3576-dwcmshc",&rk3576_cfg},
	{"rockchip,rk3568-dwcmshc",&rk3568_cfg},
	{"snps,dwcmshc-sdhci",&generic_cfg},
	{"sophgo,cv1800b-dwcmshc",&cv18xx_cfg},
	{"sophgo,sg2002-dwcmshc",&cv18xx_cfg},
	{"thead,th1520-dwcmshc",&th1520_cfg},
	{"sophgo,sg2042-dwcmshc",&sg2042_cfg},
	{"eswin,eic7700-dwcmshc",&eic7700_cfg},
	{"hpe,gsc-dwcmshc",&hpe_cfg},
	{NULL,NULL},
};

static int dwc_probe(device *dev)
{
	dwcmshc *d;
	uint32_t bus_width=4;
	uint32_t max_frequency=200000000U;
	uint32_t txclk=0x10U;
	uint32_t max_block_size;
	uint16_t control2;
	unsigned irq;
	irq_type type;
	int r;

	if(!dev||!(d=dev->data)||!dev->res||dev->res->length<0x1000)return ENODEV;
	memzero(d,sizeof(*d));
	d->host.dev=dev;
	d->base=(uint8_t *)(uintptr_t)dev->res->base;
	d->cfg=dev->of.match?dev->of.match->data:NULL;
	if(!d->cfg)return ENODEV;
	if((r=of_irq_get(&dev->of,0,&irq,&type)))return r;
	d->irq=irq;
	if((r=dwc_get_clocks(d)))goto fail;
	if((r=dwc_get_resets(d)))goto fail;
	if((r=dwc_arasan_register_clock(d)))goto fail;
	if(d->cfg->arasan){
		d->external_phy=phy_get_optional(dev,"phy_arasan");
		if(!d->external_phy&&errno){
			r=errno;
			goto fail;
		}
		if(d->external_phy){
			if((r=phy_init(d->external_phy)))goto fail;
			d->phy_initialized=true;
		}
		if((r=dwc_arasan_syscon(d)))goto fail;
	}
	if((r=dwc_optional_regulator(dev,"vmmc",&d->vmmc)))goto fail;
	if((r=dwc_optional_regulator(dev,"vqmmc",&d->vqmmc)))goto fail;
	if((r=dwc_optional_gpio(dev,"cd",&d->cd_gpio)))goto fail;
	if((r=dwc_optional_gpio(dev,"wp",&d->wp_gpio)))goto fail;
	d->non_removable=dwc_dt_bool(dev,"non-removable");
	d->broken_cd=dwc_dt_bool(dev,"broken-cd");
	d->disable_wp=dwc_dt_bool(dev,"disable-wp");
	d->fixed_1v8=d->cfg->fixed_1v8||dwc_dt_bool(dev,"mmc-ddr-1_8v")||dwc_dt_bool(dev,"mmc-hs200-1_8v")||dwc_dt_bool(dev,"mmc-hs400-1_8v");
	if(of_read_u32(&dev->of,"bus-width",&bus_width))bus_width=4;
	if(of_read_u32(&dev->of,"max-frequency",&max_frequency))max_frequency=200000000U;
	if(of_read_u32(&dev->of,"rockchip,txclk-tapnum",&txclk))txclk=0x10U;
	if(bus_width!=1&&bus_width!=4&&bus_width!=8){
		r=EINVAL;
		goto fail;
	}
	d->txclk_tapnum=(uint8_t)MIN(txclk,255U);
	spinlock_init(&d->lock);
	if((r=dwc_reset_controller(d,SDHCI_RESET_ALL)))goto fail;
	d->vendor_area1=dwc_read32(d,DWCMSHC_VENDOR_AREA1)&DWCMSHC_AREA_MASK;
	d->vendor_area2=dwc_read16(d,DWCMSHC_VENDOR_AREA2);
	if(!d->vendor_area1||d->vendor_area1>=dev->res->length)d->vendor_area1=0x500U;
	d->caps=dwc_read32(d,SDHCI_CAPABILITIES);
	max_block_size=512U<<((d->caps>>16)&3U);
	if(max_block_size>2048U)max_block_size=2048U;
	d->v4_mode=d->cfg->v4_mode||!!(d->caps&SDHCI_CAN_64BIT_V4);
	d->adma64=!!(d->caps&(SDHCI_CAN_64BIT|SDHCI_CAN_64BIT_V4));
	if(d->v4_mode){
		control2=dwc_read16(d,SDHCI_HOST_CONTROL2)|SDHCI_CTRL_V4_MODE;
		if(d->adma64)control2|=SDHCI_CTRL_64BIT_ADDR;
		dwc_write16(d,SDHCI_HOST_CONTROL2,control2);
	}
	d->descriptor_size=d->adma64?(d->v4_mode?16U:12U):8U;
	if(d->caps&SDHCI_CAN_DO_ADMA2){
		d->adma=dma_alloc_coherent(dev,DWCMSHC_ADMA_DESCS*sizeof(*d->adma),&d->adma_dma);
		if(!d->adma)errno=0;
		else{
			uint8_t control=dwc_read8(d,SDHCI_HOST_CONTROL);

			control&=~(BIT(3)|BIT(4));
			control|=d->adma64?SDHCI_CTRL_ADMA64:SDHCI_CTRL_ADMA32;
			dwc_write8(d,SDHCI_HOST_CONTROL,control);
		}
	}
	dwc_write8(d,SDHCI_TIMEOUT_CONTROL,0x0eU);
	dwc_write32(d,SDHCI_INT_STATUS,UINT32_MAX);
	dwc_write32(d,SDHCI_INT_ENABLE,SDHCI_INT_REQUEST_MASK);
	dwc_write32(d,SDHCI_SIGNAL_ENABLE,0);
	if(d->cfg->rockchip){
		dwc_write32(d,d->vendor_area1+DWCMSHC_HOST_CTRL3,0);
		dwc_write32(d,DWCMSHC_DLL_TXCLK,0);
		dwc_write32(d,DWCMSHC_DLL_STRBIN,0);
	}
	dwc_variant_after_reset(d);
	if((r=dwc_variant_syscon(d)))goto fail;
	d->host=(mmc_host){
		.name=dev->id,
		.dev=dev,
		.ops=&dwc_ops,
		.f_min=d->cfg->rockchip?375000U:100000U,
		.f_max=max_frequency?:200000000U,
		.max_req_size=DWCMSHC_ADMA_DESCS*DWCMSHC_ADMA_MAX/2U,
		.max_blk_size=max_block_size,
		.max_blk_count=0xffffU,
		.bus_width=bus_width,
	};
	if((r=irq_register(irq,dwc_irq,d,"dwcmshc")))goto fail;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(irq,type)))goto fail_irq;
	if((r=mmc_add_host(&d->host)))goto fail_irq;
	irq_enable(irq);
	dev_info(
		dev,
		"DWC MSHC SDHCI at 0x%" FMT_H64 " (spec %x, %s, vendor areas 0x%x/0x%x)",
		dev->res->real,
		dwc_read16(d,SDHCI_HOST_VERSION)&0xffU,
		d->adma?(d->adma64?"64-bit ADMA2":"32-bit ADMA2"):"PIO",
		d->vendor_area1,
		d->vendor_area2
	);
	return 0;
fail_irq:
	irq_disable(irq);
	(void)irq_unregister_handler(irq,dwc_irq,d);
fail:
	dwc_release(d);
	return r;
}

static int dwc_remove(device *dev)
{
	dwcmshc *d;
	int r;

	if(!dev||!(d=dev->data))return EINVAL;
	if((r=mmc_remove_host(&d->host)))return r;
	dwc_write32(d,SDHCI_SIGNAL_ENABLE,0);
	dwc_write32(d,SDHCI_INT_ENABLE,0);
	dwc_write32(d,SDHCI_INT_STATUS,UINT32_MAX);
	irq_disable(d->irq);
	(void)irq_unregister_handler(d->irq,dwc_irq,d);
	if((r=dwc_arasan_unregister_clock(d)))return r;
	dwc_release(d);
	return 0;
}

static driver dwc_driver={
	.id="dwcmshc",
	.name="Synopsys DesignWare Cores MSHC",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(dwcmshc),
	.probe=dwc_probe,
	.remove=dwc_remove,
	.of=dwc_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(dwc_driver);
