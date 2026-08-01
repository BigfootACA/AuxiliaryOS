/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM PrimeCell PL011 UART serial driver
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/kernel.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/driver/serial.h>
#include<platform.h>

#define UART01X_FR_TXFF      0x020
#define UART01X_FR_RXFE      0x010
#define UART01X_FR_BUSY      0x008

struct pl01x_reg{
	union{
		uint32_t m32;
		uint8_t m8;
	}dr;
	union{
		uint32_t rsr;
		uint32_t ecr;
	};
	uint32_t lcrh_pl010;
	uint32_t lcrm_pl010;
	uint32_t lcrl_pl010;
	uint32_t cr_pl010;
	uint32_t fr;
	union{
		uint32_t iir_pl010;
		uint32_t icr_pl010;
	};
	uint32_t ilpr;
	uint32_t ibrd_pl011;
	uint32_t fbrd_pl011;
	uint32_t lcrh_pl011;
	uint32_t cr_pl011;
	uint32_t ifls_pl011;
	uint32_t imsc_pl011;
	uint32_t ris_pl011;
	uint32_t mis_pl011;
	uint32_t icr_pl011;
	uint32_t dmacr_pl011;
};

static const char*uart_pl010="ARM PrimeCell PL010 UART";
static const char*uart_pl011="ARM PrimeCell PL011 UART";

struct pl01x_port{
	union{
		uintn_t base;
		struct pl01x_reg*reg;
	}io;
	bool skip_init;
	bool mem32;
};

static int pl01x_tx_wait(device*dev,bool nonblock){
	struct pl01x_port*port;
	if(unlikely(!dev||!(port=dev->data)||!port->io.reg))RET(EINVAL);
	while(mmio_read32(&port->io.reg->fr)&UART01X_FR_BUSY){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	while(mmio_read32(&port->io.reg->fr)&UART01X_FR_TXFF){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	RET(0);
}

static int pl01x_rx_wait(device*dev,bool nonblock){
	struct pl01x_port*port;
	if(unlikely(!dev||!(port=dev->data)||!port->io.reg))RET(EINVAL);
	while(mmio_read32(&port->io.reg->fr)&UART01X_FR_RXFE){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	RET(0);
}

static int pl01x_putc(device*dev,bool nonblock,uint8_t c){
	int r;
	struct pl01x_port*port;
	if(unlikely(!dev||!(port=dev->data)||!port->io.reg))ERET(EINVAL);
	if(unlikely((r=pl01x_tx_wait(dev,nonblock))!=0))return -r;
	if(port->mem32)mmio_write32(&port->io.reg->dr.m32,c);
	else mmio_write8(&port->io.reg->dr.m8,c);
	errno=0;
	return 1;
}

static int pl01x_getc(device*dev,bool nonblock,uint8_t*c){
	int r;
	uint32_t ret;
	struct pl01x_port*port;
	if(unlikely(!c))ERET(EINVAL);
	*c=0;
	if(unlikely(!dev||!(port=dev->data)||!port->io.reg))ERET(EINVAL);
	if(unlikely((r=pl01x_rx_wait(dev,nonblock))!=0))return -r;
	if(port->mem32){
		ret=mmio_read32(&port->io.reg->dr.m32);
		if(ret&0xFFFFFF00){
			mmio_write32(&port->io.reg->ecr,0xFFFFFFFF);
			ERET(EIO);
		}
	}else ret=mmio_read8(&port->io.reg->dr.m8);
	*c=ret;
	errno=0;
	return 1;
}

static int pl01x_probe(device*dev){
	uint32_t val=0;
	struct pl01x_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)))RET(EINVAL);
	if(unlikely(!dev->res||dev->res->length<=0))RET(ENODEV);
	if(unlikely(dev->res->next||dev->res->length<sizeof(struct pl01x_reg)))RET(ERANGE);
	port->io.base=dev->res->base;
	if(unlikely(
		dev->of.match->data!=&uart_pl010&&
		dev->of.match->data!=&uart_pl011
	))RET(EINVAL);
	if(of_read_u32(&dev->of,"reg-io-width",&val)<0)val=4;
	switch(val){
		case sizeof(uint8_t):port->mem32=false;break;
		case sizeof(uint32_t):port->mem32=true;break;
		default:e_dev_warn(EINVAL,dev,"unsupported reg-io-width %d",val);
	}
	dev_info(
		dev,
		"%s at 0x%"FMT_H64" (0x%"FMT_HN") with %d-bit mode",
		*(const char**)dev->of.match->data,
		dev->res->real,port->io.base,port->mem32?32:8
	);
	RET(0);
}

static serial_driver pl01x={
	.driver = {
		.id        = "arm-pl01x",
		.name      = "ARM PrimeCell PL010/PL011 UART",
		.type      = DRIVER_SERIAL,
		.probe     = pl01x_probe,
		.data_size = sizeof(struct pl01x_port),
		.of        = (of_match[]){
			{"arm,pl010", &uart_pl010},
			{"arm,pl011", &uart_pl011},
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
		.name_prefix = "ttyAMA",
		.index = 0,
		.major = 204,
		.minor = 64,
		.count = 1,
	},
	.putc = pl01x_putc,
	.getc = pl01x_getc,
	.tx_wait = pl01x_tx_wait,
	.rx_wait = pl01x_rx_wait,
};

REGISTER_DRIVER(pl01x);
