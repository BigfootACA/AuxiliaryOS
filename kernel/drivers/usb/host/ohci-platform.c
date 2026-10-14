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

typedef struct ohci_platform {
	ohci_controller controller;
	usb_hcd_resources pending_resources;
} ohci_platform;

static const char*const ohci_phy_names[]={"usb","usb2-phy"};

static bool ohci_of_bool(device*dev,const char*name){
	fdt tree=of_node_get_fdt(&dev->of);
	int length;
	return tree&&fdt_getprop(tree,dev->of.node,name,&length)!=NULL;
}

static int ohci_platform_probe(device*dev){
	ohci_platform *platform;
	ohci_controller *ohci;
	bool big_endian;
	bool big_regs;
	bool big_desc;
	bool no_big_frame_no;
	bool remote_wakeup_connected;
	uint32_t port_override=0;
	int cleanup, r;

	if (!dev || !dev->res || !dev->data)
		return EINVAL;
	platform = dev->data;
	ohci = &platform->controller;
	r = usb_hcd_resources_prepare(dev, &platform->pending_resources, ohci_phy_names,
				      ARRAY_SIZE(ohci_phy_names));
	if (r)
		return r;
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
		ohci->resources = platform->pending_resources;
		memzero(&platform->pending_resources, sizeof(platform->pending_resources));
		ohci->platform_resources=true;
		cleanup = ohci_controller_destroy(ohci);
		if (cleanup) {
			dev->remove_pending = true;
			return cleanup;
		}
		return r;
	}
	ohci->resources = platform->pending_resources;
	memzero(&platform->pending_resources, sizeof(platform->pending_resources));
	ohci->platform_resources=true;
	(void)usb_rescan_hcd(&ohci->hcd);
	dev_info(dev,"OHCI %x.%x, %u ports",ohci->revision>>4,ohci->revision&0xf,ohci->max_ports);
	return 0;
}

static int ohci_platform_remove(device *dev)
{
	ohci_platform *platform = dev ? dev->data : NULL;

	if (!platform)
		return EINVAL;
	if (platform->pending_resources.dev)
		return usb_hcd_resources_release_checked(&platform->pending_resources);
	return ohci_controller_destroy(&platform->controller);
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
	.data_size = sizeof(ohci_platform),
	.of=ohci_platform_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(ohci_platform_driver);
