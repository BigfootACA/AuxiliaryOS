/* SPDX-License-Identifier: GPL-2.0 */
/* Linux UHCI PCI class binding adapted to the local PCI and HCD cores. */

#define TAG "uhci-pci"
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
#include"uhci.h"

#define PCI_CLASS_SERIAL_USB_UHCI 0x0c0300U
#define UHCI_PCI_MIN_IO_SIZE      0x14U

static int uhci_pci_bar(pci_dev*pdev,unsigned*bar){
	if(unlikely(!pdev||!bar))RET(EINVAL);
	for(unsigned index=0;index<PCI_NUM_BARS;index++){
		const struct pci_resource*resource=&pdev->resource[index];
		if(!resource->size||!(resource->flags&PCI_RESOURCE_IO))continue;
		if(!resource->assigned||!resource->virt||resource->size<UHCI_PCI_MIN_IO_SIZE)RET(ENODEV);
		*bar=index;
		return 0;
	}
	RET(ENODEV);
}

static int uhci_pci_probe(pci_dev*pdev,const struct pci_device_id*id){
	uhci_controller*uhci;
	device*dma_dev;
	unsigned bar=0;
	void*base;
	size_t length;
	int r;
	(void)id;
	if(unlikely(!pdev||!(uhci=zalloc(sizeof(*uhci)))))RET(ENOMEM);
	if((r=pci_enable_device(pdev))!=0)goto fail;
	pci_set_master(pdev);
	if(!(dma_dev=pci_dma_device(pdev))){
		r=ENODEV;
		goto disable;
	}
	if((r=dma_set_mask_and_coherent(dma_dev,UINT32_MAX))!=0)goto disable;
	if((r=uhci_pci_bar(pdev,&bar))!=0)goto disable;
	base=pci_iomap(pdev,bar);
	length=(size_t)pci_resource_len(pdev,bar);
	r=uhci_controller_init(uhci,dma_dev,pdev,base,length,"uhci-pci");
	if(r)goto disable;
	uhci->pci_enabled=true;
	pci_set_drvdata(pdev,uhci);
	(void)usb_rescan_hcd(&uhci->hcd);
	log_info("%s: UHCI with %u ports",pdev->name,uhci->max_ports);
	return 0;
disable:
	pci_clear_master(pdev);
	pci_disable_device(pdev);
fail:
	free(uhci);
	return r;
}

static int uhci_pci_quiesce(pci_dev*pdev){
	uhci_controller*uhci=pci_get_drvdata(pdev);
	if(uhci)return uhci_controller_destroy(uhci);
	return 0;
}

static void uhci_pci_remove(pci_dev*pdev){
	uhci_controller*uhci=pci_get_drvdata(pdev);
	if(!uhci)return;
	pci_set_drvdata(pdev,NULL);
	if(uhci->hcd.bus.registered||uhci->running||uhci->pci_enabled)
		WARN_ON(uhci_controller_destroy(uhci)!=0);
	free(uhci);
}

static const struct pci_device_id uhci_pci_ids[]={
	{
		.vendor=PCI_ANY_ID,
		.device=PCI_ANY_ID,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
		.class=PCI_CLASS_SERIAL_USB_UHCI,
		.class_mask=0xffffffU,
	},
	{},
};

static pci_driver uhci_pci_driver={
	.name="uhci-pci",
	.id_table=uhci_pci_ids,
	.probe=uhci_pci_probe,
	.quiesce=uhci_pci_quiesce,
	.remove=uhci_pci_remove,
};

REGISTER_PCI_DRIVER(uhci_pci_driver);
