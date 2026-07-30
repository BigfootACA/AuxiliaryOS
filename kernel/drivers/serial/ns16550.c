/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * National Semiconductor NS16550 UART serial driver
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

static const char*uart_ns16550="National Semiconductor NS16550 UART";
static const char*uart_jz4780="Ingenic Semiconductor JZ4780 UART";

#define NS16550_RBR      0x00
#define NS16550_THR      0x00
#define NS16550_IER      0x01
#define NS16550_FCR      0x02
#define NS16550_LCR      0x03
#define NS16550_MCR      0x04
#define NS16550_LSR      0x05
#define NS16550_MSR      0x06
#define NS16550_SPR      0x07
#define NS16550_MDR1     0x08
#define NS16550_UASR     0x0f
#define NS16550_SCR      0x10
#define NS16550_SSR      0x11
#define NS16550_LSR_DR   0x01
#define NS16550_LSR_OE   0x02
#define NS16550_LSR_PE   0x04
#define NS16550_LSR_FE   0x08
#define NS16550_LSR_BI   0x10
#define NS16550_LSR_THRE 0x20
#define NS16550_LSR_TEMT 0x40
#define NS16550_LSR_ERR  0x80

struct ns16550_port{
	uintn_t base;
	uint32_t offset;
	uint32_t shift;
	uint32_t width;
};

static void ns16550_write(struct ns16550_port*port,size_t offset,uint32_t value){
	if(unlikely(!port))return;
        offset*=1<<port->shift;
        void*addr=(void*)port->base+offset+port->offset;
	switch(port->width){
		case sizeof(uint8_t):mmio_write8(addr,value);break;
		case sizeof(uint32_t):mmio_write32(addr,value);break;
	}
}

static uint32_t ns16550_read(struct ns16550_port*port,size_t offset){
	if(unlikely(!port))return 0;
        offset*=1<<port->shift;
        void*addr=(void*)port->base+offset+port->offset;
	switch(port->width){
		case sizeof(uint8_t):return mmio_read8(addr);
		case sizeof(uint32_t):return mmio_read32(addr);
	}
	return 0;
}

static int ns16550_tx_wait(device*dev,bool nonblock){
	struct ns16550_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||port->base==0))RET(EINVAL);
	while(!(ns16550_read(port,NS16550_LSR)&NS16550_LSR_THRE)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	RET(0);
}

static int ns16550_rx_wait(device*dev,bool nonblock){
	struct ns16550_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||port->base==0))RET(EINVAL);
	while(!(ns16550_read(port,NS16550_LSR)&NS16550_LSR_DR)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	RET(0);
}

static int ns16550_putc(device*dev,bool nonblock,uint8_t c){
	int r;
	struct ns16550_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||port->base==0))ERET(EINVAL);
	if(unlikely((r=ns16550_tx_wait(dev,nonblock))!=0))return -r;
	ns16550_write(port,NS16550_THR,c);
	return 1;
}

static int ns16550_getc(device*dev,bool nonblock,uint8_t*c){
	int r;
	struct ns16550_port*port;
	if(unlikely(!c))ERET(EINVAL);
	*c=0;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||port->base==0))ERET(EINVAL);
	if(unlikely((r=ns16550_rx_wait(dev,nonblock))!=0))return -r;
	*c=ns16550_read(port,NS16550_RBR);
	return 1;
}

static int ns16550_probe(device*dev){
	struct ns16550_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)))RET(EINVAL);
	if(unlikely(!dev->res||dev->res->length<=0))RET(ENODEV);
	if(unlikely(dev->res->next||dev->res->length<1))RET(ERANGE);
	port->base=dev->res->base;
	if(unlikely(
		dev->of.match->data!=&uart_jz4780&&
		dev->of.match->data!=&uart_ns16550
	))RET(EINVAL);
	of_read_u32(&dev->of,"reg-offset",&port->offset);
	of_read_u32(&dev->of,"reg-shift",&port->shift);
	if(of_read_u32(&dev->of,"reg-io-width",&port->width)<0)port->width=4;
	switch(port->width){
		case sizeof(uint8_t):case sizeof(uint32_t):break;
		default:e_dev_warn(EINVAL,dev,"unsupported reg-io-width %d",port->width);
	}
	dev_info(
		dev,
		"%s at 0x%"FMT_HN" with %d-bit mode",
		*(const char**)dev->of.match->data,
		port->base,port->width*8
	);
	RET(0);
}

static serial_driver ns16550={
	.driver = {
		.id        = "ns16550",
		.name      = "National Semiconductor NS16550 UART",
		.type      = DRIVER_SERIAL,
		.probe     = ns16550_probe,
		.data_size = sizeof(struct ns16550_port),
		.of        = (of_match[]){
			{"ns16550",             &uart_ns16550},
			{"ns16550a",            &uart_ns16550},
			{"snps,dw-apb-uart",    &uart_ns16550},
			{"nvidia,tegra20-uart", &uart_ns16550},
			{"ingenic,jz4780-uart", &uart_jz4780},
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
	.putc = ns16550_putc,
	.getc = ns16550_getc,
	.tx_wait = ns16550_tx_wait,
	.rx_wait = ns16550_rx_wait,
};

REGISTER_DRIVER(ns16550);
