/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * In memory RAMOOPS serial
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

#define RAMOOPS_SIG "DBGC"
struct ramoops_buffer{
	uint32_t sig;
	uint32_t start;
	uint32_t size;
	uint8_t data[];
};

struct ramoops_port{
	struct ramoops_buffer*buf;
};

static int ramoops_putc(device*dev,bool nonblock,uint8_t c){
	struct ramoops_port*port;
	if(unlikely(!dev||!(port=dev->data)||!port->buf))RET(EINVAL);
	(void)nonblock;
	(void)c;
	errno=0;
	return 1;
}

static int ramoops_probe(device*dev){
	struct ramoops_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)))RET(EINVAL);
	if(unlikely(!dev->res||dev->res->length<=0))RET(ENODEV);
	if(unlikely(dev->res->next||dev->res->length<PAGE_SIZE))RET(ERANGE);
	port->buf=(void*)(uintptr_t)dev->res->base;
	dev_info(
		dev,"RAM Oops at 0x%"FMT_H64" (0x%"FMT_HN")",
		dev->res->real,(uintn_t)port->buf
	);
	RET(0);
}

static of_match ramoops_of_match[]={
	{"ramoops",NULL},
	{NULL,NULL},
};

static serial_driver ramoops={
	.driver = {
		.id        = "ramoops",
		.name      = "RAM Oops serial",
		.type      = DRIVER_SERIAL,
		.probe     = ramoops_probe,
		.data_size = sizeof(struct ramoops_port),
		.of        = ramoops_of_match,
		.features  = {
			.mmio = true,
			.early = true,
			.console = true,
			.logger = true,
			.translatable = true,
		},
	},
	.putc = ramoops_putc,
};

REGISTER_DRIVER(ramoops);
