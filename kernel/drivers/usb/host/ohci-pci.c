/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * PCI glue for class-compliant and STMicro OHCI controllers
 */

#define TAG "ohci-pci"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/pci/pci.h>
#include<kernel/usb/usb.h>
#include<platform.h>
#include"ohci.h"

#define PCI_CLASS_SERIAL_USB_OHCI 0x0c0310
#define PCI_VENDOR_ID_STMICRO     0x104a
#define PCI_DEVICE_ID_STMICRO_OHCI 0xcc01
#define PCI_VENDOR_ID_LOONGSON    0x0014
#define PCI_VENDOR_ID_TOSHIBA_2   0x102f

static bool ohci_pci_bar_valid(const pci_dev*pdev,size_t minimum){
	const struct pci_resource*bar=pdev?&pdev->resource[0]:NULL;
	return bar&&bar->assigned&&(bar->flags&PCI_RESOURCE_MEM)&&bar->virt&&bar->size>=minimum;
}

static int ohci_pci_probe(pci_dev*pdev,const struct pci_device_id*id){
	ohci_controller*ohci;
	device*dma_dev;
	void*base;
	size_t length;
	bool big_endian_mmio=false;
	int r;
	(void)id;
	if(unlikely(!pdev||!(ohci=zalloc(sizeof(*ohci)))))RET(ENOMEM);
	if((r=pci_enable_device(pdev))!=0)goto fail;
	pci_set_master(pdev);
	dma_dev=pci_dma_device(pdev);
	if(!dma_dev){
		r=ENODEV;
		goto disable;
	}
	if(!ohci_pci_bar_valid(pdev,0x58U)){
		r=ENODEV;
		goto disable;
	}
	length=(size_t)pci_resource_len(pdev,0);
	base=pci_iomap(pdev,0);
	if(pdev->vendor==PCI_VENDOR_ID_LOONGSON&&pdev->device==0x7a24&&pdev->revision==2){
		if(!ohci_pci_bar_valid(pdev,0x1058U)){
			r=ENODEV;
			goto disable;
		}
		base=(uint8_t*)base+0x1000;
		length-=0x1000;
	}
	if(pdev->vendor==PCI_VENDOR_ID_TOSHIBA_2&&pdev->device==0x01b6)
		big_endian_mmio=true;
	r=ohci_controller_init(ohci,dma_dev,pdev,base,length,"ohci-pci",big_endian_mmio,false,false,0,false);
	if(r!=0)goto disable;
	ohci->pci_enabled=true;
	pci_set_drvdata(pdev,ohci);
	(void)usb_rescan_hcd(&ohci->hcd);
	log_info("%s: OHCI %x.%x, %u ports",pdev->name,ohci->revision>>4,ohci->revision&0xf,ohci->max_ports);
	return 0;
disable:
	ohci->pdev=pdev;
	ohci->pci_enabled=true;
	(void)ohci_controller_destroy(ohci);
fail:
	free(ohci);
	return r;
}

static int ohci_pci_quiesce(pci_dev*pdev){
	ohci_controller*ohci=pci_get_drvdata(pdev);
	if(ohci)return ohci_controller_destroy(ohci);
	return 0;
}

static void ohci_pci_remove(pci_dev*pdev){
	ohci_controller*ohci=pci_get_drvdata(pdev);
	if(!ohci)return;
	pci_set_drvdata(pdev,NULL);
	if(ohci->hcd.bus.registered||ohci->running||ohci->pci_enabled||ohci->platform_resources)
		WARN_ON(ohci_controller_destroy(ohci)!=0);
	free(ohci);
}

static const struct pci_device_id ohci_pci_ids[]={
	{
		.vendor=PCI_ANY_ID,
		.device=PCI_ANY_ID,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
		.class=PCI_CLASS_SERIAL_USB_OHCI,
		.class_mask=0xffffff,
	},
	{
		.vendor=PCI_VENDOR_ID_STMICRO,
		.device=PCI_DEVICE_ID_STMICRO_OHCI,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
	},
	{},
};

static pci_driver ohci_pci_driver={
	.name="ohci-pci",
	.id_table=ohci_pci_ids,
	.probe=ohci_pci_probe,
	.quiesce=ohci_pci_quiesce,
	.remove=ohci_pci_remove,
};

REGISTER_PCI_DRIVER(ohci_pci_driver);
