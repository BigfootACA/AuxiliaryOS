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
#include<stdbool.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>

device*drv_system=NULL;

static driver system;
device*device_init_model(void){
	device*dev;
	if(unlikely(drv_system))EPRET(EALREADY);
	dev=device_create_by_driver(&system);
	if(unlikely(!dev))EXPRET(ENOMEM);
	drv_system=dev;
	dev->of.fdt=&fdt_address;
	dev->of.node=fdt_path_offset(fdt_address,"/");
	strncpy(dev->id,system.id,sizeof(dev->id)-1);
	if(unlikely(dev->of.node<0))EXPRET(ENODEV);
	dev->status=DEVICE_STARTED;
	if(device_register(NULL,dev)!=0)EXPRET(ENOMEM);
	return dev;
}

static driver system={
	.id        = "system",
	.name      = "Kernel Root Device",
	.type      = DRIVER_SYSTEM,
};

REGISTER_DRIVER(system);
