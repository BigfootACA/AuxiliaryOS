/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"rockchip-spi.h"

static const of_match rk_spi_of_match[]={
	{"rockchip,px30-spi",NULL},
	{"rockchip,rk3036-spi",NULL},
	{"rockchip,rk3066-spi",NULL},
	{"rockchip,rk3188-spi",NULL},
	{"rockchip,rk3228-spi",NULL},
	{"rockchip,rk3288-spi",NULL},
	{"rockchip,rk3308-spi",NULL},
	{"rockchip,rk3328-spi",NULL},
	{"rockchip,rk3368-spi",NULL},
	{"rockchip,rk3399-spi",NULL},
	{"rockchip,rv1108-spi",NULL},
	{"rockchip,rv1126-spi",NULL},
	{"rockchip,rk3568-spi",NULL},
	{"rockchip,rk3588-spi",NULL},
	{NULL,NULL},
};

static void rk_spi_release_probe(rk_spi*d){
	if(d->irq_claimed){
		if(d->irq_armed)irq_disable(d->irq);
		(void)irq_unregister_handler(d->irq,rk_spi_irq_handler,d);
		d->irq_claimed=false,d->irq_armed=false;
	}
	if(d->spi_clock){
		if(d->spi_clock_enabled)clk_disable_unprepare(d->spi_clock);
		clk_put(d->spi_clock);
		d->spi_clock=NULL;
	}
	if(d->apb_clock){
		if(d->apb_clock_enabled)clk_disable_unprepare(d->apb_clock);
		clk_put(d->apb_clock);
		d->apb_clock=NULL;
	}
}

static int rk_spi_probe(device*dev){
	rk_spi*d;
	uint32_t num_cs=1,sample_ns;
	uint64_t sample_cycles;
	unsigned irq;
	irq_type type;
	int r;
	if(
		!dev||!(d=dev->data)||!dev->res||dev->res->next||
		dev->res->length<RK_SPI_RXDR+4U
	)return ENODEV;
	memzero(d,sizeof(*d));
	d->dev=dev,d->base=(uint8_t*)(uintptr_t)dev->res->base;
	if(!(d->apb_clock=clk_get(dev,"apb_pclk")))return errno?:EPROBE_DEFER;
	if((r=clk_prepare_enable(d->apb_clock))!=0)goto fail;
	d->apb_clock_enabled=true;
	if(!(d->spi_clock=clk_get(dev,"spiclk"))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=clk_prepare_enable(d->spi_clock))!=0)goto fail;
	d->spi_clock_enabled=true;
	if(!(d->input_hz=(uint32_t)clk_get_rate(d->spi_clock))){
		r=EINVAL;
		goto fail;
	}
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)goto fail;
	d->version=rk_spi_read(d,RK_SPI_VERSION);
	d->fifo_length=rk_spi_fifo_length(d);
	d->cs_high_supported=d->version==RK_SPI_VER2_TYPE2;
	if(!of_read_u32(&dev->of,"rx-sample-delay-ns",&sample_ns)){
		sample_cycles=((uint64_t)sample_ns*d->input_hz+500000000U)/1000000000U;
		d->sample_delay=(unsigned)MIN(sample_cycles,3U);
	}
	if(of_read_u32(&dev->of,"num-cs",&num_cs))num_cs=1;
	else if(!num_cs||num_cs>RK_SPI_NATIVE_CS){
		r=EINVAL;
		goto fail;
	}
	spinlock_init(&d->state_lock);
	completion_init(&d->complete,"rockchip-spi");
	d->irq=IRQ_SPURIOUS;
	rk_spi_enable(d,false);
	rk_spi_write(d,RK_SPI_SER,0);
	rk_spi_write(d,RK_SPI_IMR,0);
	rk_spi_write(d,RK_SPI_ICR,UINT32_MAX);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto fail;
	if((r=irq_register(irq,rk_spi_irq_handler,d,"rockchip-spi"))!=0)goto fail;
	d->irq=irq,d->irq_type=type,d->irq_claimed=true;
	memzero(&d->controller,sizeof(d->controller));
	strlcpy(d->controller.name,dev->id,sizeof(d->controller.name));
	d->controller.bus_num=rk_spi_alias_id(&dev->of);
	d->controller.num_chipselect=num_cs;
	d->controller.min_speed_hz=MAX((d->input_hz+RK_SPI_BAUD_MAX-1U)/RK_SPI_BAUD_MAX,1U);
	d->controller.max_speed_hz=MIN(MAX(d->input_hz/2U,1U),RK_SPI_MAX_SPEED);
	d->controller.mode_bits=SPI_CPOL|SPI_CPHA|SPI_LSB_FIRST|SPI_LOOP;
	if(d->cs_high_supported)d->controller.mode_bits|=SPI_CS_HIGH;
	d->controller.bits_per_word_mask=SPI_BPW_MASK(4)|SPI_BPW_MASK(8)|
		SPI_BPW_MASK(16);
	d->controller.ops=&rk_spi_ops;
	d->controller.data=d;
	d->controller.dev=dev;
	d->controller.of_node=&dev->of;
	if((r=spi_register_controller(&d->controller))!=0)goto fail;
	dev_info(
		dev,"Rockchip SPI at 0x%"FMT_H64" (%u Hz, %u-word FIFO)",
		dev->res->real,d->input_hz,d->fifo_length
	);
	return 0;
fail:
	rk_spi_release_probe(d);
	return r;
}

static driver rk_spi_driver={
	.id="rockchip-spi",
	.name="Rockchip SPI controller",
	.type=DRIVER_SPI_BUS,
	.data_size=sizeof(rk_spi),
	.probe=rk_spi_probe,
	.of=(of_match*)rk_spi_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(rk_spi_driver);
