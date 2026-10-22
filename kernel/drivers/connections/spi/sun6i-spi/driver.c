/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"sun6i-spi.h"

static int sun6i_claim_irq(struct sun6i_spi_data*d){
	int r;
	if(unlikely(!d||d->irq==IRQ_SPURIOUS))return EINVAL;
	if(d->irq_claimed)return 0;
	if((r=irq_register(d->irq,sun6i_spi_irq_handler,d,"sun6i-spi")))return r;
	d->irq_claimed=true;
	return 0;
}

static int sun6i_release_irq(struct sun6i_spi_data*d){
	bool armed;
	int r;
	if(!d||!d->irq_claimed)return 0;
	armed=d->irq_armed;
	if(armed)irq_disable(d->irq);
	if((r=irq_unregister_handler(d->irq,sun6i_spi_irq_handler,d))){
		if(armed)irq_enable(d->irq);
		return r;
	}
	d->irq_claimed=false,d->irq_armed=false;
	return 0;
}

static void sun6i_release_probe(struct sun6i_spi_data*d){
	if(!d)return;
	if(d->controller.registered)(void)spi_unregister_controller(&d->controller);
	if(sun6i_release_irq(d)!=0)dev_err(d->dev,"failed to release incomplete SPI IRQ");
	if(d->reset_deasserted){
		(void)reset_control_assert(d->reset);
		d->reset_deasserted=false;
	}
	if(d->reset){
		reset_control_put(d->reset);
		d->reset=NULL;
	}
	if(d->mod_clock){
		if(d->mod_clock_enabled)clk_disable_unprepare(d->mod_clock);
		clk_put(d->mod_clock);
		d->mod_clock=NULL;
		d->mod_clock_enabled=false;
	}
	if(d->bus_clock){
		if(d->bus_clock_enabled)clk_disable_unprepare(d->bus_clock);
		clk_put(d->bus_clock);
		d->bus_clock=NULL;
		d->bus_clock_enabled=false;
	}
}

static int sun6i_probe(device*dev){
	struct sun6i_spi_data*d;
	const sun6i_spi_cfg*cfg;
	irq_type type;
	uint64_t rate;
	uint32_t num_cs=4;
	unsigned irq;
	int r;
	if(
		!dev||!(d=dev->data)||!dev->res||!dev->of.match||
		!(cfg=dev->of.match->data)
	)return EINVAL;
	if(dev->res->next||dev->res->length<SUN6I_RXDATA+sizeof(uint32_t))return ERANGE;
	memzero(d,sizeof(*d));
	d->dev=dev,d->cfg=cfg,d->base=(uint8_t*)(uintptr_t)dev->res->base;
	d->irq=IRQ_SPURIOUS;
	if(!(d->bus_clock=clk_get(dev,"ahb"))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=clk_prepare_enable(d->bus_clock)))goto fail;
	d->bus_clock_enabled=true;
	if(!(d->mod_clock=clk_get(dev,"mod"))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=clk_prepare_enable(d->mod_clock)))goto fail;
	d->mod_clock_enabled=true;
	rate=clk_get_rate(d->mod_clock);
	if(!rate||rate>UINT32_MAX){
		r=rate?ERANGE:EIO;
		goto fail;
	}
	d->mod_hz=(uint32_t)rate;
	if(!(d->reset=reset_control_get(dev,NULL))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=reset_control_deassert(d->reset)))goto fail;
	d->reset_deasserted=true;
	if((r=pinctrl_apply_default(dev))&&r!=ENOENT)goto fail;
	if(of_read_u32(&dev->of,"num-cs",&num_cs))num_cs=4;
	else if(!num_cs||num_cs>4U){
		r=EINVAL;
		goto fail;
	}
	sun6i_write(d,SUN6I_GBL_CTL,SUN6I_GBL_MASTER|SUN6I_GBL_TP);
	sun6i_write(d,SUN6I_INT_CTL,0);
	sun6i_write(d,SUN6I_INT_STA,UINT32_MAX);
	completion_init(&d->done,"sun6i-spi");
	spinlock_init(&d->state_lock);
	if((r=of_irq_get(&dev->of,0,&irq,&type)))goto fail;
	d->irq=irq,d->irq_type=type;
	if((r=sun6i_claim_irq(d))!=0)goto fail;
	memzero(&d->controller,sizeof(d->controller));
	strlcpy(d->controller.name,dev->id,sizeof(d->controller.name));
	d->controller.bus_num=-1;
	d->controller.num_chipselect=num_cs;
	d->controller.max_speed_hz=SUN6I_SPI_MAX_SPEED;
	d->controller.min_speed_hz=3000;
	d->controller.mode_bits=SPI_CPHA|SPI_CPOL|SPI_CS_HIGH|SPI_LSB_FIRST|
		cfg->mode_bits;
	d->controller.bits_per_word_mask=SPI_BPW_MASK(8);
	d->controller.ops=&sun6i_ops;
	d->controller.data=d;
	d->controller.dev=dev;
	d->controller.of_node=&dev->of;
	if((r=spi_register_controller(&d->controller))!=0)goto fail;
	dev_info(
		dev,"Allwinner sun6i SPI at 0x%"FMT_H64" (%u-byte FIFO, %u Hz module clock)",
		dev->res->real,cfg->fifo_depth,d->mod_hz
	);
	return 0;
fail:
	sun6i_release_probe(d);
	return r;
}

static int sun6i_remove(device*dev){
	struct sun6i_spi_data*d=dev?dev->data:NULL;
	int r,restore;
	if(unlikely(!d||d->dev!=dev))return EINVAL;
	if(d->controller.registered){
		r=spi_unregister_controller(&d->controller);
		if(r)return r;
	}
	if((r=sun6i_release_irq(d))!=0){
		restore=spi_register_controller(&d->controller);
		if(restore)dev_err(dev,"failed to restore SPI controller: %s",strerror(restore));
		return r;
	}
	if(d->reset_deasserted)r=reset_control_assert(d->reset);
	if(r){
		restore=sun6i_claim_irq(d);
		if(!restore)restore=spi_register_controller(&d->controller);
		if(restore)dev_err(dev,"failed to restore SPI controller: %s",strerror(restore));
		return r;
	}
	d->reset_deasserted=false;
	reset_control_put(d->reset);
	d->reset=NULL;
	if(d->mod_clock_enabled)clk_disable_unprepare(d->mod_clock);
	clk_put(d->mod_clock);
	d->mod_clock=NULL;
	d->mod_clock_enabled=false;
	if(d->bus_clock_enabled)clk_disable_unprepare(d->bus_clock);
	clk_put(d->bus_clock);
	d->bus_clock=NULL;
	d->bus_clock_enabled=false;
	d->base=NULL,d->cfg=NULL,d->dev=NULL;
	return 0;
}

static const sun6i_spi_cfg sun6i_a31_cfg={.fifo_depth=128,.has_clk_ctl=true};
static const sun6i_spi_cfg sun8i_h3_cfg={.fifo_depth=64,.has_clk_ctl=true};
static const sun6i_spi_cfg sun50i_r329_cfg={
	.fifo_depth=64,
	.mode_bits=SPI_RX_DUAL|SPI_TX_DUAL|SPI_RX_QUAD|SPI_TX_QUAD,
};

static of_match sun6i_of_match[]={
	{"allwinner,sun6i-a31-spi",&sun6i_a31_cfg},
	{"allwinner,sun8i-h3-spi",&sun8i_h3_cfg},
	{"allwinner,sun50i-r329-spi",&sun50i_r329_cfg},
	{"allwinner,sun55i-a523-spi",&sun50i_r329_cfg},
	{NULL,NULL},
};

static driver sun6i_driver={
	.id="sun6i-spi",
	.name="Allwinner sun6i/sun8i SPI",
	.type=DRIVER_SPI_BUS,
	.data_size=sizeof(struct sun6i_spi_data),
	.probe=sun6i_probe,
	.remove=sun6i_remove,
	.of=sun6i_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(sun6i_driver);
