/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip DesignWare MMC resource management and driver registration. */

#include "dw-mmc-rockchip.h"

static bool rk_dw_dt_bool(device *dev,const char *name)
{
	fdt tree=of_node_get_fdt(&dev->of);
	return tree&&fdt_getprop(tree,dev->of.node,name,NULL)!=NULL;
}

static int rk_dw_optional_gpio(device *dev,const char *name,gpio_desc **out)
{
	gpio_desc *gpio;
	int r;
	errno=0;
	gpio=gpiod_get_optional(dev,name,0);
	if(!gpio){
		if(!errno||errno==ENODEV||errno==ENOENT){
			errno=0;
			*out=NULL;
			return 0;
		}
		return errno;
	}
	if(gpiod_request(gpio,name)!=0||gpiod_direction_input(gpio)!=0){
		r=errno?:EIO;
		gpiod_free(gpio);
		gpiod_put(gpio);
		return r;
	}
	*out=gpio;
	return 0;
}

static int rk_dw_optional_regulator(device *dev,const char *name,regulator **out)
{
	regulator *reg;
	errno=0;
	reg=regulator_get_optional(dev,name);
	if(!reg){
		if(!errno||errno==ENODEV||errno==ENOENT){
			errno=0;
			*out=NULL;
			return 0;
		}
		return errno;
	}
	*out=reg;
	return 0;
}

static const rk_dwmmc_cfg rk2928_cfg={
	.type=RK_DWMMC_RK2928,
	.clockgen_div=1,
};

static const rk_dwmmc_cfg rk3288_cfg={
	.type=RK_DWMMC_RK3288,
	.clockgen_div=2,
	.cmd23=true,
};

static const rk_dwmmc_cfg rk3576_cfg={
	.type=RK_DWMMC_RK3576,
	.clockgen_div=2,
	.cmd23=true,
	.internal_phase=true,
};

static of_match rk_dw_of_match[]={
	{"rockchip,rk2928-dw-mshc",&rk2928_cfg},
	{"rockchip,rk3288-dw-mshc",&rk3288_cfg},
	{"rockchip,rk3576-dw-mshc",&rk3576_cfg},
	{NULL,NULL},
};

static void rk_dw_release(rk_dwmmc *d)
{
	if(d->powered){
		rk_dw_write(d,DWMMC_PWREN,0);
		if(d->vqmmc)(void)regulator_disable(d->vqmmc);
		if(d->vmmc)(void)regulator_disable(d->vmmc);
		d->powered=false;
	}
	if(d->descriptors)
		dma_free_coherent(d->host.dev,DWMMC_DESC_COUNT*sizeof(rk_idmac64),d->descriptors,d->descriptors_dma);
	if(d->wp_gpio){
		gpiod_free(d->wp_gpio);
		gpiod_put(d->wp_gpio);
	}
	if(d->cd_gpio){
		gpiod_free(d->cd_gpio);
		gpiod_put(d->cd_gpio);
	}
	if(d->vqmmc)regulator_put(d->vqmmc);
	if(d->vmmc)regulator_put(d->vmmc);
	if(d->reset){
		(void)reset_control_assert(d->reset);
		reset_control_put(d->reset);
	}
	if(d->sample){
		clk_disable_unprepare(d->sample);
		clk_put(d->sample);
	}
	if(d->drive){
		clk_disable_unprepare(d->drive);
		clk_put(d->drive);
	}
	if(d->ciu){
		clk_disable_unprepare(d->ciu);
		clk_put(d->ciu);
	}
	if(d->biu){
		clk_disable_unprepare(d->biu);
		clk_put(d->biu);
	}
}

static int rk_dw_probe(device *dev)
{
	rk_dwmmc *d;
	uint32_t hcon;
	uint32_t verid;
	uint32_t fifo_depth=0;
	uint32_t max_frequency=200000000U;
	uint32_t bus_width=4;
	uint32_t width_code;
	unsigned irq;
	irq_type type;
	int r;
	if(!dev||!(d=dev->data)||!dev->res||dev->res->length<0x400)return ENODEV;
	memzero(d,sizeof(*d));
	d->host.dev=dev;
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	d->cfg=dev->of.match?dev->of.match->data:NULL;
	if(!d->cfg)return ENODEV;
	if((r=of_irq_get(&dev->of,0,&irq,&type)))return r;
	d->irq=irq;
	d->biu=clk_get(dev,"biu");
	if(!d->biu)return errno?:EPROBE_DEFER;
	d->ciu=clk_get(dev,"ciu");
	if(!d->ciu){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=clk_prepare_enable(d->biu)))goto fail;
	if((r=clk_prepare_enable(d->ciu)))goto fail;
	d->source_hz=clk_get_rate(d->ciu);
	errno=0;
	d->drive=clk_get_optional(dev,"ciu-drive");
	if(!d->drive&&errno&&errno!=ENODEV&&errno!=ENOENT){
		r=errno;
		goto fail;
	}
	errno=0;
	d->sample=clk_get_optional(dev,"ciu-sample");
	if(!d->sample&&errno&&errno!=ENODEV&&errno!=ENOENT){
		r=errno;
		goto fail;
	}
	if(d->drive&&(r=clk_prepare_enable(d->drive)))goto fail;
	if(d->sample&&(r=clk_prepare_enable(d->sample)))goto fail;
	errno=0;
	d->reset=reset_control_get_optional(dev,"reset");
	if(!d->reset&&errno){
		r=errno;
		goto fail;
	}
	if(d->reset&&(r=reset_control_reset(d->reset)))goto fail;
	if((r=rk_dw_optional_regulator(dev,"vmmc",&d->vmmc)))goto fail;
	if((r=rk_dw_optional_regulator(dev,"vqmmc",&d->vqmmc)))goto fail;
	if((r=rk_dw_optional_gpio(dev,"cd",&d->cd_gpio)))goto fail;
	if((r=rk_dw_optional_gpio(dev,"wp",&d->wp_gpio)))goto fail;
	d->non_removable=rk_dw_dt_bool(dev,"non-removable");
	d->broken_cd=rk_dw_dt_bool(dev,"broken-cd");
	d->disable_wp=rk_dw_dt_bool(dev,"disable-wp");
	(void)of_read_u32(&dev->of,"fifo-depth",&fifo_depth);
	if(of_read_u32(&dev->of,"max-frequency",&max_frequency))max_frequency=200000000U;
	if(of_read_u32(&dev->of,"bus-width",&bus_width))bus_width=4;
	if(bus_width!=1&&bus_width!=4&&bus_width!=8){
		r=EINVAL;
		goto fail;
	}
	spinlock_init(&d->lock);
	if((r=rk_dw_reset_bits(d,DWMMC_CTRL_RESETS)))goto fail;
	hcon=rk_dw_read(d,DWMMC_HCON);
	width_code=DWMMC_HCON_WIDTH(hcon);
	d->fifo_width=width_code==0?2:(width_code==2?8:4);
	if(!fifo_depth)fifo_depth=((rk_dw_read(d,DWMMC_FIFOTH)>>16)&0xfffU)+1U;
	if(fifo_depth<2U||fifo_depth>0x1000U)fifo_depth=0x100U;
	d->fifo_depth=fifo_depth;
	verid=rk_dw_read(d,DWMMC_VERID)&0xffffU;
	d->fifo=d->base+(verid<0x240aU?DWMMC_DATA_OLD:DWMMC_DATA_240A);
	rk_dw_write(d,DWMMC_RINTSTS,UINT32_MAX);
	rk_dw_write(d,DWMMC_INTMASK,0);
	rk_dw_write(d,DWMMC_TMOUT,UINT32_MAX);
	rk_dw_write(d,DWMMC_FIFOTH,(2U<<28)|((fifo_depth/2U-1U)<<16)|(fifo_depth/2U));
	rk_dw_write(d,DWMMC_CLKENA,0);
	rk_dw_write(d,DWMMC_CLKSRC,0);
	rk_dw_write(d,DWMMC_CTRL,DWMMC_CTRL_INT_ENABLE);
	if(d->cfg->internal_phase)rk_dw_write(d,RK3576_MISC_CON,RK3576_AUTOGATE);
	d->dma64=!!DWMMC_HCON_ADDR64(hcon);
	if(DWMMC_HCON_DMA(hcon)==0){
		d->descriptors=dma_alloc_coherent(dev,DWMMC_DESC_COUNT*sizeof(rk_idmac64),&d->descriptors_dma);
		if(!d->descriptors)errno=0;
	}
	d->host=(mmc_host){
		.name=dev->id,
		.dev=dev,
		.ops=&rk_dw_ops,
		.f_min=100000U,
		.f_max=max_frequency?:200000000U,
		.max_req_size=DWMMC_DESC_COUNT*DWMMC_DESC_BYTES,
		.max_blk_size=65535U,
		.max_blk_count=(DWMMC_DESC_COUNT*DWMMC_DESC_BYTES)/512U,
		.bus_width=bus_width,
	};
	if((r=irq_register(irq,rk_dw_irq,d,"rockchip-dw-mshc")))goto fail;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(irq,type)))goto fail_irq;
	if((r=mmc_add_host(&d->host)))goto fail_irq;
	irq_enable(irq);
	dev_info(
		dev,
		"Rockchip DW MSHC at 0x%" FMT_H64 " (%u-bit FIFO, %u entries, %s)",
		dev->res->real,
		d->fifo_width*8U,
		fifo_depth,
		d->descriptors?"IDMAC":"PIO"
	);
	return 0;
fail_irq:
	irq_disable(irq);
	(void)irq_unregister_handler(irq,rk_dw_irq,d);
fail:
	rk_dw_release(d);
	return r;
}

static int rk_dw_remove(device *dev)
{
	rk_dwmmc *d;
	int r;
	if(!dev||!(d=dev->data))return EINVAL;
	if((r=mmc_remove_host(&d->host)))return r;
	rk_dw_write(d,DWMMC_INTMASK,0);
	rk_dw_write(d,d->dma64?DWMMC_IDINTEN64:DWMMC_IDINTEN,0);
	rk_dw_write(d,DWMMC_BMOD,0);
	irq_disable(d->irq);
	(void)irq_unregister_handler(d->irq,rk_dw_irq,d);
	rk_dw_release(d);
	return 0;
}

static driver rk_dw_driver={
	.id="rockchip-dw-mshc",
	.name="Rockchip DesignWare MMC",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rk_dwmmc),
	.probe=rk_dw_probe,
	.remove=rk_dw_remove,
	.of=rk_dw_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(rk_dw_driver);
