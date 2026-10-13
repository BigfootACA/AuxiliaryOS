/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Generic OF platform glue for OHCI controllers
 */

#define TAG "ohci-platform"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/usb/usb.h>
#include<platform.h>
#include"ohci.h"

static const char*const ohci_phy_names[]={"usb","usb2-phy"};

static bool ohci_of_bool(device*dev,const char*name){
	fdt tree=of_node_get_fdt(&dev->of);
	int length;
	return tree&&fdt_getprop(tree,dev->of.node,name,&length)!=NULL;
}

static int ohci_platform_probe(device*dev){
	ohci_controller*ohci;
	usb_hcd_resources resources;
	bool big_endian;
	bool big_regs;
	bool big_desc;
	bool no_big_frame_no;
	bool remote_wakeup_connected;
	uint32_t port_override=0;
	int r;
	if(unlikely(!dev||!dev->res||!(ohci=dev->data)))RET(EINVAL);
	if((r=usb_hcd_resources_prepare(dev,&resources,ohci_phy_names,ARRAY_SIZE(ohci_phy_names)))!=0)return r;
	big_endian=ohci_of_bool(dev,"big-endian");
	big_regs=big_endian||ohci_of_bool(dev,"big-endian-regs");
	big_desc=big_endian||ohci_of_bool(dev,"big-endian-desc");
	no_big_frame_no=ohci_of_bool(dev,"no-big-frame-no");
	remote_wakeup_connected=ohci_of_bool(dev,"remote-wakeup-connected");
	(void)of_read_u32(&dev->of,"num-ports",&port_override);
	r=ohci_controller_init(
		ohci,dev,NULL,(void*)(uintn_t)dev->res->base,(size_t)dev->res->length,dev->id,
		big_regs,big_desc,no_big_frame_no,port_override,remote_wakeup_connected
	);
	if(r!=0){
		ohci->resources=resources;
		ohci->platform_resources=true;
		(void)ohci_controller_destroy(ohci);
		return r;
	}
	ohci->resources=resources;
	ohci->platform_resources=true;
	(void)usb_rescan_hcd(&ohci->hcd);
	dev_info(dev,"OHCI %x.%x, %u ports",ohci->revision>>4,ohci->revision&0xf,ohci->max_ports);
	return 0;
}

static int ohci_platform_remove(device*dev){
	ohci_controller*ohci=dev?dev->data:NULL;
	if(ohci)return ohci_controller_destroy(ohci);
	return EINVAL;
}

static of_match ohci_platform_of_match[]={
	{"generic-ohci",NULL},
	{"cavium,octeon-6335-ohci",NULL},
	{"ti,ohci-omap3",NULL},
	{NULL,NULL},
};

static driver ohci_platform_driver={
	.id="ohci-platform",
	.name="Generic OHCI platform host controller",
	.type=DRIVER_GENERIC,
	.probe=ohci_platform_probe,
	.remove=ohci_platform_remove,
	.data_size=sizeof(ohci_controller),
	.of=ohci_platform_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(ohci_platform_driver);
