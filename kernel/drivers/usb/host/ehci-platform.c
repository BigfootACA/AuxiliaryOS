/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Generic OF platform glue for EHCI controllers
 */

#define TAG "ehci-platform"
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
#include"ehci.h"

typedef struct ehci_platform {
	ehci_controller controller;
	usb_hcd_resources pending_resources;
} ehci_platform;

static const char*const ehci_phy_names[]={"usb","usb2-phy"};

static bool ehci_of_bool(device*dev,const char*name){
	fdt tree=of_node_get_fdt(&dev->of);
	int length;
	return tree&&fdt_getprop(tree,dev->of.node,name,&length)!=NULL;
}

static int ehci_platform_probe(device*dev){
	ehci_platform *platform;
	ehci_controller *ehci;
	bool big_endian;
	bool big_regs;
	bool big_desc;
	bool has_tt;
	bool is_aspeed;
	int cleanup, r;

	if (!dev || !dev->res || !dev->data)
		return EINVAL;
	platform = dev->data;
	ehci = &platform->controller;
	r = usb_hcd_resources_prepare(dev, &platform->pending_resources, ehci_phy_names,
				      ARRAY_SIZE(ehci_phy_names));
	if (r)
		return r;
	big_endian=ehci_of_bool(dev,"big-endian");
	big_regs=big_endian||ehci_of_bool(dev,"big-endian-regs");
	big_desc=big_endian||ehci_of_bool(dev,"big-endian-desc");
	has_tt=ehci_of_bool(dev,"has-transaction-translator");
	is_aspeed=of_is_compatible(&dev->of,"aspeed,ast2500-ehci")||
		of_is_compatible(&dev->of,"aspeed,ast2600-ehci")||of_is_compatible(&dev->of,"aspeed,ast2700-ehci");
	r=ehci_controller_init(
		ehci,dev,NULL,(void*)(uintn_t)dev->res->base,(size_t)dev->res->length,dev->id,
		big_regs,big_desc,has_tt,is_aspeed,NULL,NULL
	);
	if(r!=0){
		ehci->resources = platform->pending_resources;
		memzero(&platform->pending_resources, sizeof(platform->pending_resources));
		ehci->platform_resources=true;
		cleanup = ehci_controller_destroy(ehci);
		if (cleanup) {
			dev->remove_pending = true;
			return cleanup;
		}
		return r;
	}
	ehci->resources = platform->pending_resources;
	memzero(&platform->pending_resources, sizeof(platform->pending_resources));
	ehci->platform_resources=true;
	(void)usb_rescan_hcd(&ehci->hcd);
	dev_info(dev,"EHCI %x.%02x, %u ports",ehci->version>>8,ehci->version&0xff,ehci->max_ports);
	return 0;
}

static int ehci_platform_remove(device *dev)
{
	ehci_platform *platform = dev ? dev->data : NULL;

	if (!platform)
		return EINVAL;
	if (platform->pending_resources.dev)
		return usb_hcd_resources_release_checked(&platform->pending_resources);
	return ehci_controller_destroy(&platform->controller);
}

static of_match ehci_platform_of_match[]={
	{"via,vt8500-ehci",NULL},
	{"wm,prizm-ehci",NULL},
	{"generic-ehci",NULL},
	{"cavium,octeon-6335-ehci",NULL},
	{"aspeed,ast2500-ehci",NULL},
	{"aspeed,ast2600-ehci",NULL},
	{"aspeed,ast2700-ehci",NULL},
	{NULL,NULL},
};

static driver ehci_platform_driver={
	.id="ehci-platform",
	.name="Generic EHCI platform host controller",
	.type=DRIVER_GENERIC,
	.probe=ehci_platform_probe,
	.remove=ehci_platform_remove,
	.data_size = sizeof(ehci_platform),
	.of=ehci_platform_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(ehci_platform_driver);
