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
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/kernel.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/driver/serial.h>
#include<platform.h>

#define BCM2835_AUX_LSR_TX_IDLE  0x40
#define BCM2835_AUX_LSR_TX_EMPTY 0x20
#define BCM2835_AUX_LSR_RX_READY 0x01

struct bcm2835_aux_reg{
	u32 io;
	u32 iir;
	u32 ier;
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
};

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
	if(unlikely(!dev||!dev->driver||!(port=dev->data)))RET(EINVAL);
	if(unlikely(!dev->res||dev->res->length<=0))RET(ENODEV);
	if(unlikely(dev->res->next))RET(ERANGE);
	if(unlikely(dev->res->length<sizeof(struct bcm2835_aux_reg)))RET(ERANGE);
	port->io.base=dev->res->base;
	dev_info(
		dev,"%s at 0x%"FMT_HN,
		dev->driver->name,port->io.base
	);
	return 0;
}

static serial_driver bcm2835_aux={
	.driver = {
		.id        = "bcm2835-aux-uart",
		.name      = "Broadcom BCM2835 auxiliary UART",
		.type      = DRIVER_SERIAL,
		.probe     = bcm2835_aux_probe,
		.data_size = sizeof(struct bcm2835_aux_reg),
		.of        = (of_match[]){
			{"brcm,bcm2835-aux-uart",NULL},
			{NULL,NULL}
		},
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
