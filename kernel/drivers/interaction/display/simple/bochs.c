/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * QEMU standard VGA (Bochs DISPI) display, adapted from Linux's bochs DRM
 * driver and connected to the common display core.
 */

#define TAG "bochs"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdbool.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/interaction/display/display.h>

#define BOCHS_VENDOR_ID 0x1234U
#define BOCHS_DEVICE_ID 0x1111U
#define BOCHS_SIMICS_VENDOR_ID 0x4321U
#define BOCHS_REDHAT_SUBVENDOR 0x1af4U
#define BOCHS_QEMU_SUBDEVICE 0x1100U

#define BOCHS_FB_BAR 0U
#define BOCHS_MMIO_BAR 2U
#define BOCHS_MMIO_MIN_SIZE 0x510U
#define BOCHS_DISPI_BASE 0x500U
#define BOCHS_DISPI_ID 0x00U
#define BOCHS_DISPI_XRES 0x01U
#define BOCHS_DISPI_YRES 0x02U
#define BOCHS_DISPI_BPP 0x03U
#define BOCHS_DISPI_ENABLE 0x04U
#define BOCHS_DISPI_BANK 0x05U
#define BOCHS_DISPI_VIRT_WIDTH 0x06U
#define BOCHS_DISPI_VIRT_HEIGHT 0x07U
#define BOCHS_DISPI_X_OFFSET 0x08U
#define BOCHS_DISPI_Y_OFFSET 0x09U
#define BOCHS_DISPI_VIDEO_MEMORY_64K 0x0aU
#define BOCHS_DISPI_ID_MASK 0xfff0U
#define BOCHS_DISPI_ID_BASE 0xb0c0U
#define BOCHS_DISPI_ENABLED BIT(0)
#define BOCHS_DISPI_LFB_ENABLED BIT(6)
#define BOCHS_BYTES_PER_PIXEL 4U
#define BOCHS_BPP 32U

typedef struct bochs_display bochs_display;

struct bochs_display{
	display_device display;
	pci_dev*pdev;
	void*mmio;
	void*framebuffer;
	size_t framebuffer_size;
	spinlock hw_lock;
	display_mode modes[5];
	size_t mode_count;
};

static const struct{
	size_t width;
	size_t height;
}bochs_mode_sizes[]={
	{640,480},
	{800,600},
	{1024,768},
	{1280,720},
	{1920,1080},
};

static uint16_t bochs_dispi_read(bochs_display*bochs,unsigned reg){
	return mmio_read16((uint8_t*)bochs->mmio+BOCHS_DISPI_BASE+(reg<<1));
}

static void bochs_dispi_write(bochs_display*bochs,unsigned reg,uint16_t value){
	mmio_write16((uint8_t*)bochs->mmio+BOCHS_DISPI_BASE+(reg<<1),value);
}

static int bochs_set_mode(device*dev,const display_mode*mode){
	bochs_display*bochs=dev?dev->data:NULL;
	uintn_t flags;
	if(unlikely(!bochs||!bochs->mmio||!mode))RET(EINVAL);
	if(unlikely(mode->format!=FORMAT_BGRA8888||mode->width>UINT16_MAX||
		mode->height>UINT16_MAX||mode->buffer_length>bochs->framebuffer_size))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&bochs->hw_lock);
	bochs_dispi_write(bochs,BOCHS_DISPI_ENABLE,0);
	bochs_dispi_write(bochs,BOCHS_DISPI_BPP,BOCHS_BPP);
	bochs_dispi_write(bochs,BOCHS_DISPI_XRES,(uint16_t)mode->width);
	bochs_dispi_write(bochs,BOCHS_DISPI_YRES,(uint16_t)mode->height);
	bochs_dispi_write(bochs,BOCHS_DISPI_BANK,0);
	bochs_dispi_write(bochs,BOCHS_DISPI_VIRT_WIDTH,(uint16_t)mode->width);
	bochs_dispi_write(bochs,BOCHS_DISPI_VIRT_HEIGHT,(uint16_t)mode->height);
	bochs_dispi_write(bochs,BOCHS_DISPI_X_OFFSET,0);
	bochs_dispi_write(bochs,BOCHS_DISPI_Y_OFFSET,0);
	bochs_dispi_write(
		bochs,BOCHS_DISPI_ENABLE,BOCHS_DISPI_ENABLED|BOCHS_DISPI_LFB_ENABLED
	);
	spinlock_unlock_irqrestore(&bochs->hw_lock,flags);
	return 0;
}

static int bochs_flush(device*dev,const area*dirty){
	if(unlikely(!dev||!dirty))RET(EINVAL);
	/* The scanout reads BAR0 directly; no transfer command is required. */
	return 0;
}

static int bochs_add_modes(bochs_display*bochs){
	size_t count=0;
	if(unlikely(!bochs))RET(EINVAL);
	for(size_t i=0;i<ARRAYLEN(bochs_mode_sizes);i++){
		display_mode*mode=&bochs->modes[count];
		size_t required;
		mode->id=(uint32_t)count;
		mode->refresh_millihz=60000;
		mode->width=bochs_mode_sizes[i].width;
		mode->height=bochs_mode_sizes[i].height;
		mode->stride=mode->width*BOCHS_BYTES_PER_PIXEL;
		mode->format=FORMAT_BGRA8888;
		mode->flags=count?0:DISPLAY_MODE_PREFERRED;
		if(display_mode_required_size(mode,&required)!=0||required>bochs->framebuffer_size)
			continue;
		mode->buffer_length=required;
		count++;
	}
	if(unlikely(!count))RET(ENOSPC);
	bochs->mode_count=count;
	return 0;
}

static int bochs_display_probe(device*dev){
	bochs_display*bochs=dev?dev->data:NULL;
	uint16_t id,memory_64k;
	uint64_t expected_size;
	int r;
	if(unlikely(!bochs||!bochs->pdev||!bochs->mmio||!bochs->framebuffer))RET(EINVAL);
	id=bochs_dispi_read(bochs,BOCHS_DISPI_ID);
	if(unlikely((id&BOCHS_DISPI_ID_MASK)!=BOCHS_DISPI_ID_BASE))RET(ENODEV);
	memory_64k=bochs_dispi_read(bochs,BOCHS_DISPI_VIDEO_MEMORY_64K);
	if(unlikely(!memory_64k||(uint64_t)memory_64k>SIZE_MAX/65536U))RET(ERANGE);
	expected_size=(uint64_t)memory_64k*65536U;
	if(expected_size<bochs->framebuffer_size)bochs->framebuffer_size=(size_t)expected_size;
	if(unlikely(expected_size>SIZE_MAX&&bochs->framebuffer_size==0))RET(EOVERFLOW);
	CHKRET(bochs_add_modes(bochs));
	CHKRET(bochs_set_mode(dev,&bochs->modes[0]));
	if((r=display_device_init(
		&bochs->display,dev,bochs->framebuffer,bochs->framebuffer_size,
		bochs->modes,bochs->mode_count,0
	))!=0)return r;
	dev_info(
		dev,"Bochs VGA 0x%04x framebuffer %zux%zu at 0x%"FMT_H64,
		id,bochs->modes[0].width,bochs->modes[0].height,
		pci_resource_start(bochs->pdev,BOCHS_FB_BAR)
	);
	return screen_clear(&bochs->display.screen);
}

static int bochs_display_remove(device*dev){
	bochs_display*bochs=dev?dev->data:NULL;
	if(!bochs)return 0;
	return display_device_unregister(&bochs->display);
}

static const display_ops bochs_display_ops={
	.set_mode=bochs_set_mode,
	.flush=bochs_flush,
};

static display_driver bochs_display_driver={
	.driver={
		.id="bochs-display",
		.name="QEMU Bochs VGA display",
		.type=DRIVER_DISPLAY,
		.data_size=sizeof(bochs_display),
		.probe=bochs_display_probe,
		.remove=bochs_display_remove,
		.features={.console=true},
	},
	.ops=&bochs_display_ops,
};

static const struct pci_device_id bochs_pci_ids[]={
	{
		.vendor=BOCHS_VENDOR_ID,
		.device=BOCHS_DEVICE_ID,
		.subvendor=BOCHS_REDHAT_SUBVENDOR,
		.subdevice=BOCHS_QEMU_SUBDEVICE,
		.driver_data=0,
	},
	{
		.vendor=BOCHS_VENDOR_ID,
		.device=BOCHS_DEVICE_ID,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
		.driver_data=1,
	},
	{
		.vendor=BOCHS_SIMICS_VENDOR_ID,
		.device=BOCHS_DEVICE_ID,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
		.driver_data=2,
	},
	{},
};

static int bochs_pci_probe(pci_dev*pdev,const struct pci_device_id*id){
	device*dev;
	bochs_display*bochs;
	int r;
	(void)id;
	if(unlikely(!pdev||!pdev->dev))RET(EINVAL);
	if((r=pci_enable_device(pdev))!=0)return r;
	if(unlikely(!(pdev->resource[BOCHS_FB_BAR].flags&PCI_RESOURCE_MEM)||
		!(pdev->resource[BOCHS_MMIO_BAR].flags&PCI_RESOURCE_MEM)||
		pci_resource_len(pdev,BOCHS_MMIO_BAR)<BOCHS_MMIO_MIN_SIZE)){
		r=ENODEV;
		goto fail_disable;
	}
	if(unlikely(!(dev=device_create_by_driver(&bochs_display_driver.driver)))){
		r=errno?:ENOMEM;
		goto fail_disable;
	}
	bochs=dev->data;
	bochs->pdev=pdev;
	bochs->mmio=pci_iomap(pdev,BOCHS_MMIO_BAR);
	bochs->framebuffer=pci_iomap(pdev,BOCHS_FB_BAR);
	bochs->framebuffer_size=pci_resource_len(pdev,BOCHS_FB_BAR);
	spinlock_init(&bochs->hw_lock);
	snprintf(dev->id,sizeof(dev->id),"bochs-display-%u",pdev->devfn);
	if((r=device_register(drv_system,dev))!=0)goto fail_device;
	if((r=driver_call_probe(dev))!=0)goto fail_unregister;
	pci_set_drvdata(pdev,dev);
	return 0;
fail_unregister:
	{
		int cleanup=device_unregister(dev);
		if(cleanup)return cleanup;
	}
fail_device:
	free(dev->data);
	free(dev);
fail_disable:
	pci_disable_device(pdev);
	return r;
}

static void bochs_pci_remove(pci_dev*pdev){
	device*dev=pci_get_drvdata(pdev);
	int r;
	if(!dev)return;
	if((r=device_unregister(dev))!=0){
		log_warn("%s: display unregister failed: %s",pdev->name,strerror(r));
		return;
	}
	pci_set_drvdata(pdev,NULL);
	free(dev->data);
	free(dev);
	pci_disable_device(pdev);
}

static pci_driver bochs_pci_driver={
	.name="bochs-display-pci",
	.id_table=bochs_pci_ids,
	.probe=bochs_pci_probe,
	.remove=bochs_pci_remove,
};

REGISTER_DRIVER(bochs_display_driver);
REGISTER_PCI_DRIVER(bochs_pci_driver);
