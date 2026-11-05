/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * PCI glue for class-compliant and STMicro EHCI controllers
 */

#define TAG "ehci-pci"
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
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/usb/usb.h>
#include<platform.h>
#include"ehci.h"

#define PCI_CLASS_SERIAL_USB_EHCI 0x0c0320
#define PCI_VENDOR_ID_STMICRO     0x104a
#define PCI_DEVICE_ID_STMICRO_EHCI 0xcc00
#define PCI_VENDOR_ID_AMD         0x1022
#define PCI_VENDOR_ID_INTEL       0x8086
#define PCI_VENDOR_ID_LOONGSON    0x0014
#define PCI_VENDOR_ID_TOSHIBA_2   0x102f
#define PCI_VENDOR_ID_VIA         0x1106

#define EHCI_USBLEGSUP_BIOS BIT(16)

static uint32_t ehci_pci_readl(uint8_t*reg,bool big_endian){
	uint32_t value=mmio_read32(reg);
	return big_endian?__builtin_bswap32(value):value;
}

static void ehci_pci_writel(uint8_t*reg,uint32_t value,bool big_endian){
	mmio_write32(reg,big_endian?__builtin_bswap32(value):value);
}

static int ehci_pci_wait(
	uint8_t*reg,uint32_t mask,uint32_t expected,
	unsigned timeout_ms,bool big_endian
){
	for(unsigned elapsed=0;elapsed<=timeout_ms;elapsed++){
		if((ehci_pci_readl(reg,big_endian)&mask)==expected)return 0;
		if(elapsed==timeout_ms)break;
		usb_hcd_delay_ms(1);
	}
	RET(ETIMEDOUT);
}

static int ehci_pci_handoff(
	pci_dev*pdev,uint8_t*base,size_t length,
	bool big_endian
){
	uint64_t seen=0;
	uint32_t cap;
	uint32_t hcc_params;
	unsigned caplength;
	unsigned limit;
	unsigned offset;
	bool handed=false;
	int r;
	if(unlikely(!pdev||!base||length<0x48))RET(EINVAL);
	caplength=mmio_read8(base);
	if(caplength<0x10||caplength>length-0x48)RET(EPROTO);
	hcc_params=ehci_pci_readl(base+8,big_endian);
	offset=(hcc_params>>8)&0xffU;
	if(pdev->vendor==PCI_VENDOR_ID_LOONGSON&&pdev->device==0x7a14)
		offset=0;
	limit=pdev->cfg_size?:PCI_CFG_SPACE_SIZE;
	while(offset){
		offset&=~3U;
		if(offset<0x40||offset>limit-4||offset/4U>=64||(seen&(1ULL<<(offset/4U))))RET(EPROTO);
		seen|=1ULL<<(offset/4U);
		if((r=pci_read_config_dword(pdev,offset,&cap))!=0)return r;
		if((cap&0xffU)==1U){
			if(cap&EHCI_USBLEGSUP_BIOS){
				handed=true;
				CHKRET(pci_write_config_byte(pdev,offset+3,1));
				for(unsigned elapsed=0;elapsed<1000;elapsed+=10){
					usb_hcd_delay_ms(10);
					CHKRET(pci_read_config_dword(pdev,offset,&cap));
					if(!(cap&EHCI_USBLEGSUP_BIOS))break;
				}
				if(cap&EHCI_USBLEGSUP_BIOS)
					CHKRET(pci_write_config_byte(pdev,offset+2,0));
			}
			if(offset<=limit-8)
				CHKRET(pci_write_config_dword(pdev,offset+4,0));
		}
		offset=(cap>>8)&0xffU;
	}
	if(handed)ehci_pci_writel(base+caplength+0x40,0,big_endian);
	ehci_pci_writel(base+caplength+0x08,0,big_endian);
	ehci_pci_writel(base+caplength+0x04,0x3fU,big_endian);
	if(!(ehci_pci_readl(base+caplength+0x04,big_endian)&BIT(12))){
		uint32_t command=ehci_pci_readl(base+caplength,big_endian);
		ehci_pci_writel(base+caplength,command&~BIT(0),big_endian);
		CHKRET(ehci_pci_wait(base+caplength+0x04,BIT(12),BIT(12),20,big_endian));
	}
	return 0;
}

static int ehci_pci_quirks(pci_dev*pdev){
	uint8_t value;
	if(pdev->vendor==PCI_VENDOR_ID_VIA&&pdev->device==0x3104&&(pdev->revision&0xf0U)==0x60U){
		CHKRET(pci_read_config_byte(pdev,0x4b,&value));
		if(!(value&BIT(5)))
			CHKRET(pci_write_config_byte(pdev,0x4b,value|BIT(5)));
	}
	return 0;
}

static bool ehci_pci_bar_valid(const pci_dev*pdev){
	const struct pci_resource*bar=pdev?&pdev->resource[0]:NULL;
	return bar&&bar->assigned&&(bar->flags&PCI_RESOURCE_MEM)&&bar->virt&&bar->size>=0x48U;
}

static int ehci_pci_probe(pci_dev*pdev,const struct pci_device_id*id){
	ehci_controller*ehci;
	device*dma_dev;
	void*base;
	size_t length;
	bool big_endian_mmio=false;
	int r;
	(void)id;
	if(unlikely(!pdev))RET(EINVAL);
	if(
		(pdev->vendor==PCI_VENDOR_ID_INTEL&&(pdev->device==0x0811||pdev->device==0x0829||pdev->device==0xe006))||
		(pdev->vendor==PCI_VENDOR_ID_AMD&&pdev->device==0x7463)
	)RET(ENODEV);
	if(unlikely(!(ehci=zalloc(sizeof(*ehci)))))RET(ENOMEM);
	if((r=pci_enable_device(pdev))!=0)goto fail;
	if((r=ehci_pci_quirks(pdev))!=0)goto disable;
	if(pdev->vendor==PCI_VENDOR_ID_TOSHIBA_2&&pdev->device==0x01b5)
		big_endian_mmio=true;
	pci_set_master(pdev);
	dma_dev=pci_dma_device(pdev);
	if(!dma_dev){
		r=ENODEV;
		goto disable;
	}
	if(!ehci_pci_bar_valid(pdev)){
		r=ENODEV;
		goto disable;
	}
	length=(size_t)pci_resource_len(pdev,0);
	base=pci_iomap(pdev,0);
	if((r=ehci_pci_handoff(pdev,base,length,big_endian_mmio))!=0)goto disable;
	r=ehci_controller_init(ehci,dma_dev,pdev,base,length,"ehci-pci",big_endian_mmio,false,false,false,NULL,NULL);
	if(r!=0)goto disable;
	ehci->pci_enabled=true;
	pci_set_drvdata(pdev,ehci);
	(void)usb_rescan_hcd(&ehci->hcd);
	log_info("%s: EHCI %x.%02x, %u ports",pdev->name,ehci->version>>8,ehci->version&0xff,ehci->max_ports);
	return 0;
disable:
	ehci->pdev=pdev;
	ehci->pci_enabled=true;
	(void)ehci_controller_destroy(ehci);
fail:
	free(ehci);
	return r;
}

static int ehci_pci_quiesce(pci_dev*pdev){
	ehci_controller*ehci=pci_get_drvdata(pdev);
	if(ehci)return ehci_controller_destroy(ehci);
	return 0;
}

static void ehci_pci_remove(pci_dev*pdev){
	ehci_controller*ehci=pci_get_drvdata(pdev);
	if(!ehci)return;
	pci_set_drvdata(pdev,NULL);
	if(ehci->hcd.bus.registered||ehci->running||ehci->pci_enabled||ehci->platform_resources)
		WARN_ON(ehci_controller_destroy(ehci)!=0);
	free(ehci);
}

static const struct pci_device_id ehci_pci_ids[]={
	{
		.vendor=PCI_ANY_ID,
		.device=PCI_ANY_ID,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
		.class=PCI_CLASS_SERIAL_USB_EHCI,
		.class_mask=0xffffff,
	},
	{
		.vendor=PCI_VENDOR_ID_STMICRO,
		.device=PCI_DEVICE_ID_STMICRO_EHCI,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
	},
	{},
};

static pci_driver ehci_pci_driver={
	.name="ehci-pci",
	.id_table=ehci_pci_ids,
	.probe=ehci_pci_probe,
	.quiesce=ehci_pci_quiesce,
	.remove=ehci_pci_remove,
};

REGISTER_PCI_DRIVER(ehci_pci_driver);
