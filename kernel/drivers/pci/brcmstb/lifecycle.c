/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Broadcom BCM2711 STB PCIe probe and removal.
 */

#include "brcmstb-pcie.h"

static bool brcmstb_property_present(fdt tree,int node,const char*name){
	return tree&&name&&fdt_getprop(tree,node,name,NULL)!=NULL;
}

static int brcmstb_probe(device*dev){
	brcmstb_pcie*pcie;
	fdt tree;
	uint32_t revision;
	uint32_t status;
	int r;
	if(unlikely(!dev||!dev->data||!dev->res))return EINVAL;
	pcie=dev->data;
	memzero(pcie,sizeof(*pcie));
	tree=of_node_get_fdt(&dev->of);
	if(unlikely(!tree))return ENODEV;
	pcie->base=(uint8_t*)(uintptr_t)dev->res->base;
	pcie->mmio_size=dev->res->length;
	if(!pcie->base||pcie->mmio_size<0x9310)return EINVAL;
	spinlock_init(&pcie->config_lock);
	pcie->enable_ssc=brcmstb_property_present(tree,dev->of.node,"brcm,enable-ssc");
	if((r=brcmstb_parse_bus_and_domain(pcie,tree,dev->of.node))!=0)return r;
	if((r=brcmstb_parse_ranges(pcie,tree,dev->of.node))!=0)return r;
	if((r=brcmstb_parse_dma_ranges(pcie,tree,dev->of.node))!=0)return r;
	pcie->host.dev=dev;
	pcie->host.sysdata=pcie;
	pcie->host.ops.read=brcmstb_config_read;
	pcie->host.ops.write=brcmstb_config_write;
	pcie->host.of_fdt=tree;
	pcie->host.of_node=dev->of.node;
	pcie->controller_enabled=true;
	if((r=brcmstb_setup_controller(pcie))!=0)goto fail;
	if((r=brcmstb_start_link(pcie))!=0){
		dev_warn(dev,"PCIe link did not come up");
		goto fail;
	}
	revision=mmio_read32(pcie->base+PCIE_MISC_REVISION)&0xffff;
	status=mmio_read16(pcie->base+0x00ac+0x12);
	if((r=pci_register_host_bridge(&pcie->host))!=0)goto fail;
	pcie->host_registered=true;
	dev_info(
		dev,"BCM2711 PCIe rev %x link up, gen %u x%u, domain %u",
		revision,status&0xf,(status>>4)&0x3f,pcie->host.domain.number
	);
	return 0;
fail:
	brcmstb_stop_controller(pcie);
	return r?:EIO;
}

static int brcmstb_remove(device*dev){
	brcmstb_pcie*pcie;
	int r;
	if(unlikely(!dev||!(pcie=dev->data)))return EINVAL;
	if(pcie->host_registered){
		if((r=pci_unregister_host_bridge(&pcie->host))!=0)return r;
		pcie->host_registered=false;
	}
	brcmstb_stop_controller(pcie);
	return 0;
}

static of_match brcmstb_pcie_of_match[]={
	{"brcm,bcm2711-pcie",NULL},
	{NULL,NULL},
};

static driver brcmstb_pcie_driver={
	.id="brcmstb-pcie",
	.name="Broadcom BCM2711 PCIe host bridge",
	.type=DRIVER_BUS,
	.data_size=sizeof(brcmstb_pcie),
	.probe=brcmstb_probe,
	.remove=brcmstb_remove,
	.of=brcmstb_pcie_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(brcmstb_pcie_driver);
