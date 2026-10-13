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

static const char*const ehci_phy_names[]={"usb","usb2-phy"};

static bool ehci_of_bool(device*dev,const char*name){
	fdt tree=of_node_get_fdt(&dev->of);
	int length;
	return tree&&fdt_getprop(tree,dev->of.node,name,&length)!=NULL;
}

static int ehci_platform_probe(device*dev){
	ehci_controller*ehci;
	usb_hcd_resources resources;
	bool big_endian;
	bool big_regs;
	bool big_desc;
	bool has_tt;
	bool is_aspeed;
	int r;
	if(unlikely(!dev||!dev->res||!(ehci=dev->data)))RET(EINVAL);
	if((r=usb_hcd_resources_prepare(dev,&resources,ehci_phy_names,ARRAY_SIZE(ehci_phy_names)))!=0)return r;
	big_endian=ehci_of_bool(dev,"big-endian");
	big_regs=big_endian||ehci_of_bool(dev,"big-endian-regs");
	big_desc=big_endian||ehci_of_bool(dev,"big-endian-desc");
	has_tt=ehci_of_bool(dev,"has-transaction-translator");
	is_aspeed=of_is_compatible(&dev->of,"aspeed,ast2500-ehci")||
		of_is_compatible(&dev->of,"aspeed,ast2600-ehci")||of_is_compatible(&dev->of,"aspeed,ast2700-ehci");
	r=ehci_controller_init(
		ehci,dev,NULL,(void*)(uintn_t)dev->res->base,(size_t)dev->res->length,dev->id,
		big_regs,big_desc,has_tt,is_aspeed
	);
	if(r!=0){
		ehci->resources=resources;
		ehci->platform_resources=true;
		(void)ehci_controller_destroy(ehci);
		return r;
	}
	ehci->resources=resources;
	ehci->platform_resources=true;
	(void)usb_rescan_hcd(&ehci->hcd);
	dev_info(dev,"EHCI %x.%02x, %u ports",ehci->version>>8,ehci->version&0xff,ehci->max_ports);
	return 0;
}

static int ehci_platform_remove(device*dev){
	ehci_controller*ehci=dev?dev->data:NULL;
	if(ehci)return ehci_controller_destroy(ehci);
	return EINVAL;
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
	.data_size=sizeof(ehci_controller),
	.of=ehci_platform_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(ehci_platform_driver);
