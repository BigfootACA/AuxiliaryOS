/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Broadcom BCM2835 auxiliary UART serial driver
 *
 */

#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<libfdt.h>
#include<stdbool.h>
#include<stddef.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/tty/serial.h>
#include<kernel/connections/pinctrl.h>
#include<platform.h>

#define BCM2835_AUX_LSR_TX_IDLE  0x40
#define BCM2835_AUX_LSR_TX_EMPTY 0x20
#define BCM2835_AUX_LSR_RX_READY 0x01

struct bcm2835_aux_reg{
	u32 io;
	u32 ier;
	u32 iir;
	u32 lcr;
	u32 mcr;
	u32 lsr;
	u32 msr;
	u32 scratch;
	u32 cntl;
	u32 stat;
	u32 baud;
};

struct bcm2835_aux_port{
	union{
		uintn_t base;
		struct bcm2835_aux_reg*reg;
	}io;
	clk*clock;
	uint32_t core_hz;
};

#define BCM2835_AUX_IER_DISABLE 0x00
#define BCM2835_AUX_IIR_CLEAR   0xc6
#define BCM2835_AUX_LCR_8BIT    0x03
#define BCM2835_AUX_CNTL_RX_TX  0x03
#define BCM2835_AUX_DEFAULT_BAUD 115200U

static int bcm2835_aux_tx_wait(device*dev,bool nonblock){
	struct bcm2835_aux_port*port;
	if(unlikely(!dev||!(port=dev->data)||!port->io.reg))RET(EINVAL);
	while(!(mmio_read32(&port->io.reg->lsr)&BCM2835_AUX_LSR_TX_EMPTY)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	RET(0);
}

static int bcm2835_aux_rx_wait(device*dev,bool nonblock){
	struct bcm2835_aux_port*port;
	if(unlikely(!dev||!(port=dev->data)||!port->io.reg))RET(EINVAL);
	while(!(mmio_read32(&port->io.reg->lsr)&BCM2835_AUX_LSR_RX_READY)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	RET(0);
}

static int bcm2835_aux_putc(device*dev,bool nonblock,uint8_t c){
	int r;
	struct bcm2835_aux_port*port;
	if(unlikely(!dev||!(port=dev->data)||!port->io.reg))ERET(EINVAL);
	r=bcm2835_aux_tx_wait(dev,nonblock);
	if(unlikely(r!=0))return -r;
	mmio_write32(&port->io.reg->io,c);
	errno=0;
	return 1;
}

static int bcm2835_aux_getc(device*dev,bool nonblock,uint8_t*c){
	int r;
	struct bcm2835_aux_port*port;
	if(unlikely(!c||!dev||!(port=dev->data)))ERET(EINVAL);
	*c=0,r=bcm2835_aux_rx_wait(dev,nonblock);
	if(unlikely(r!=0))return -r;
	*c=mmio_read32(&port->io.reg->io);
	errno=0;
	return 1;
}

static int bcm2835_aux_probe(device*dev){
	struct bcm2835_aux_port*port;
	uint64_t clock_hz;
	uint32_t baud=BCM2835_AUX_DEFAULT_BAUD;
	int r;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)))RET(EINVAL);
	if(unlikely(!dev->res||dev->res->length<=0))RET(ENODEV);
	if(unlikely(dev->res->next))RET(ERANGE);
	if(unlikely(dev->res->length<sizeof(struct bcm2835_aux_reg)))RET(ERANGE);
	port->io.base=dev->res->base;
	errno=0;
	port->clock=clk_get_optional(dev,NULL);
	if(errno)return errno;
	errno=0;
	port->core_hz=250000000;
	if(port->clock){
		if((r=clk_prepare_enable(port->clock))!=0){
			clk_put(port->clock);
			port->clock=NULL;
			return r;
		}
		clock_hz=clk_get_rate(port->clock);
		if(clock_hz)port->core_hz=(uint32_t)clock_hz;
	}
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)return r;
	/* The mini-UART is clock dependent and may be left disabled by firmware;
	 * establish a deterministic 8N1 configuration before exposing the TTY. */
	if(of_read_u32(&dev->of,"current-speed",&baud)!=0||!baud)
		baud=BCM2835_AUX_DEFAULT_BAUD;
	mmio_write32(&port->io.reg->ier,BCM2835_AUX_IER_DISABLE);
	mmio_write32(&port->io.reg->iir,BCM2835_AUX_IIR_CLEAR);
	mmio_write32(&port->io.reg->lcr,BCM2835_AUX_LCR_8BIT);
	mmio_write32(&port->io.reg->mcr,0);
	{
		uint32_t divisor=(port->core_hz+4U*baud)/(8U*baud);
		mmio_write32(&port->io.reg->baud,divisor?divisor-1:0);
	}
	mmio_write32(&port->io.reg->cntl,BCM2835_AUX_CNTL_RX_TX);
	dev_info(
		dev,"%s at 0x%"FMT_HN,
		dev->driver->name,port->io.base
	);
	return 0;
}

static of_match bcm2835_aux_of_match[]={
	{"brcm,bcm2835-aux-uart",NULL},
	{NULL,NULL},
};

static serial_driver bcm2835_aux={
	.driver = {
		.id        = "bcm2835-aux-uart",
		.name      = "Broadcom BCM2835 auxiliary UART",
		.type      = DRIVER_SERIAL,
		.probe     = bcm2835_aux_probe,
		.data_size = sizeof(struct bcm2835_aux_port),
		.of        = bcm2835_aux_of_match,
		.features  = {
			.mmio = true,
			.early = true,
			.console = true,
			.logger = true,
			.translatable = true,
		},
	},
	.tty = {
		.name_prefix = "ttyS",
		.index = 0,
		.major = 4,
		.minor = 64,
		.count = 1,
	},
	.putc = bcm2835_aux_putc,
	.getc = bcm2835_aux_getc,
	.tx_wait = bcm2835_aux_tx_wait,
	.rx_wait = bcm2835_aux_rx_wait,
};

REGISTER_DRIVER(bcm2835_aux);
