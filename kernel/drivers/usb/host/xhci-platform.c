/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Generic OF platform glue for xHCI controllers
 */

#define TAG "xhci-platform"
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
#include"xhci.h"

static const char*const xhci_phy_names[]={"usb2-phy","usb3-phy","usb"};

static int xhci_platform_probe(device*dev){
	xhci_controller*xhci;
	usb_hcd_resources resources;
	int cleanup;
	int r;
	if(unlikely(!dev||!dev->res||!(xhci=dev->data)))RET(EINVAL);
	if((r=usb_hcd_resources_prepare(dev,&resources,xhci_phy_names,ARRAYLEN(xhci_phy_names)))!=0)return r;
	if((r=xhci_controller_init(xhci,dev,NULL,(void*)(uintn_t)dev->res->base,(size_t)dev->res->length,dev->id))!=0){
		xhci->resources=resources;
		xhci->platform_resources=true;
		if((cleanup=xhci_controller_destroy(xhci))!=0){
			dev->remove_pending=true;
			return cleanup;
		}
		return r;
	}
	xhci->resources=resources;
	xhci->platform_resources=true;
	(void)usb_rescan_hcd(&xhci->hcd);
	dev_info(dev,"xHCI %x.%02x, %u ports, %u slots",xhci->version>>8,xhci->version&0xff,xhci->max_ports,xhci->max_slots);
	return 0;
}

static int xhci_platform_remove(device*dev){
	xhci_controller*xhci=dev?dev->data:NULL;
	if(xhci)return xhci_controller_destroy(xhci);
	return EINVAL;
}

static of_match xhci_platform_of_match[]={
	{"generic-xhci",NULL},
	{"xhci-platform",NULL},
	{"marvell,armada-375-xhci",NULL},
	{"marvell,armada-380-xhci",NULL},
	{"marvell,armada3700-xhci",NULL},
	{"brcm,xhci-brcm-v2",NULL},
	{"brcm,bcm2711-xhci",NULL},
	{"brcm,bcm7445-xhci",NULL},
	{NULL,NULL},
};

static driver xhci_platform_driver={
	.id="xhci-platform",
	.name="Generic xHCI platform host controller",
	.type=DRIVER_GENERIC,
	.probe=xhci_platform_probe,
	.remove=xhci_platform_remove,
	.data_size=sizeof(xhci_controller),
	.of=xhci_platform_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(xhci_platform_driver);
