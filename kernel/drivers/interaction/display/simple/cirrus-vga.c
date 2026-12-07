/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * QEMU Cirrus VGA framebuffer, adapted from Linux's cirrusfb frontend and
 * connected to the common display core.
 */

#define TAG "cirrus-vga"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/interaction/display/display.h>

#define CIRRUS_VENDOR_ID 0x1013U
#define CIRRUS_DEVICE_ID 0x00b8U
#define CIRRUS_FB_BAR 0U
#define CIRRUS_IO_BAR 1U
#define CIRRUS_IO_SIZE 0x20U
#define CIRRUS_WIDTH 640U
#define CIRRUS_HEIGHT 480U
#define CIRRUS_BPP 16U
#define CIRRUS_BYTES_PER_PIXEL (CIRRUS_BPP/8U)
#define CIRRUS_STRIDE (CIRRUS_WIDTH*CIRRUS_BYTES_PER_PIXEL)
#define CIRRUS_REQUIRED (CIRRUS_STRIDE*CIRRUS_HEIGHT)

#define VGA_ATTR 0x00U
#define VGA_MISC_WRITE 0x02U
#define VGA_PEL_MASK 0x06U
#define VGA_INPUT_STATUS1 0x1aU
#define VGA_SEQ_INDEX 0x04U
#define VGA_SEQ_DATA 0x05U
#define VGA_CRTC_INDEX 0x14U
#define VGA_CRTC_DATA 0x15U
#define VGA_GFX_INDEX 0x0eU
#define VGA_GFX_DATA 0x0fU

#define VGA_SEQ_RESET 0x00U
#define VGA_SEQ_CLOCK_MODE 0x01U
#define VGA_SEQ_PLANE_WRITE 0x02U
#define VGA_SEQ_CHARACTER_MAP 0x03U
#define VGA_SEQ_MEMORY_MODE 0x04U
#define CIRRUS_SEQ_UNLOCK 0x06U
#define CIRRUS_SEQ_MODE 0x07U

#define VGA_CRTC_H_TOTAL 0x00U
#define VGA_CRTC_H_DISP 0x01U
#define VGA_CRTC_H_BLANK_START 0x02U
#define VGA_CRTC_H_BLANK_END 0x03U
#define VGA_CRTC_H_SYNC_START 0x04U
#define VGA_CRTC_H_SYNC_END 0x05U
#define VGA_CRTC_V_TOTAL 0x06U
#define VGA_CRTC_OVERFLOW 0x07U
#define VGA_CRTC_PRESET_ROW 0x08U
#define VGA_CRTC_MAX_SCAN 0x09U
#define VGA_CRTC_CURSOR_START 0x0aU
#define VGA_CRTC_CURSOR_END 0x0bU
#define VGA_CRTC_START_HI 0x0cU
#define VGA_CRTC_START_LO 0x0dU
#define VGA_CRTC_V_SYNC_START 0x10U
#define VGA_CRTC_V_SYNC_END 0x11U
#define VGA_CRTC_V_DISP_END 0x12U
#define VGA_CRTC_OFFSET 0x13U
#define VGA_CRTC_UNDERLINE 0x14U
#define VGA_CRTC_V_BLANK_START 0x15U
#define VGA_CRTC_V_BLANK_END 0x16U
#define VGA_CRTC_MODE 0x17U
#define VGA_CRTC_LINE_COMPARE 0x18U

#define VGA_GFX_SET_RESET 0x00U
#define VGA_GFX_ENABLE_SET_RESET 0x01U
#define VGA_GFX_COMPARE 0x02U
#define VGA_GFX_ROTATE 0x03U
#define VGA_GFX_PLANE_READ 0x04U
#define VGA_GFX_MODE 0x05U
#define VGA_GFX_MISC 0x06U
#define VGA_GFX_COMPARE_MASK 0x07U
#define VGA_GFX_BIT_MASK 0x08U
#define CIRRUS_GFX_MODE_256 0x40U

typedef struct cirrus_vga cirrus_vga;

struct cirrus_vga{
	display_device display;
	pci_dev*pdev;
	uint8_t*io;
	void*framebuffer;
	size_t framebuffer_size;
	spinlock lock;
	display_mode mode;
};

static uint8_t cirrus_io_read(cirrus_vga*cirrus,unsigned offset){
	return mmio_read8(cirrus->io+offset);
}

static void cirrus_io_write(cirrus_vga*cirrus,unsigned offset,uint8_t value){
	mmio_write8(cirrus->io+offset,value);
}

static void cirrus_seq_write(cirrus_vga*cirrus,unsigned index,uint8_t value){
	cirrus_io_write(cirrus,VGA_SEQ_INDEX,(uint8_t)index);
	cirrus_io_write(cirrus,VGA_SEQ_DATA,value);
}

static void cirrus_crtc_write(cirrus_vga*cirrus,unsigned index,uint8_t value){
	cirrus_io_write(cirrus,VGA_CRTC_INDEX,(uint8_t)index);
	cirrus_io_write(cirrus,VGA_CRTC_DATA,value);
}

static void cirrus_gfx_write(cirrus_vga*cirrus,unsigned index,uint8_t value){
	cirrus_io_write(cirrus,VGA_GFX_INDEX,(uint8_t)index);
	cirrus_io_write(cirrus,VGA_GFX_DATA,value);
}

static void cirrus_attr_write(cirrus_vga*cirrus,unsigned index,uint8_t value){
	(void)cirrus_io_read(cirrus,VGA_INPUT_STATUS1);
	cirrus_io_write(cirrus,VGA_ATTR,(uint8_t)(index|0x20U));
	cirrus_io_write(cirrus,VGA_ATTR,value);
}

static void cirrus_program_mode(cirrus_vga*cirrus){
	static const uint8_t crtc_values[][2]={
		{VGA_CRTC_H_TOTAL,0x5f},{VGA_CRTC_H_DISP,0x4f},
		{VGA_CRTC_H_BLANK_START,0x50},{VGA_CRTC_H_BLANK_END,0x82},
		{VGA_CRTC_H_SYNC_START,0x54},{VGA_CRTC_H_SYNC_END,0x80},
		{VGA_CRTC_V_TOTAL,0x0b},{VGA_CRTC_OVERFLOW,0x3e},
		{VGA_CRTC_PRESET_ROW,0x00},{VGA_CRTC_MAX_SCAN,0x40},
		{VGA_CRTC_CURSOR_START,0x20},{VGA_CRTC_CURSOR_END,0x00},
		{VGA_CRTC_START_HI,0x00},{VGA_CRTC_START_LO,0x00},
		{VGA_CRTC_V_SYNC_START,0xea},{VGA_CRTC_V_SYNC_END,0x8c},
		{VGA_CRTC_V_DISP_END,0xdf},{VGA_CRTC_OFFSET,0x14},
		{VGA_CRTC_UNDERLINE,0x00},{VGA_CRTC_V_BLANK_START,0xe7},
		{VGA_CRTC_V_BLANK_END,0x04},{VGA_CRTC_MODE,0xc3},
		{VGA_CRTC_LINE_COMPARE,0xff},
	};
	cirrus_seq_write(cirrus,VGA_SEQ_RESET,0x01);
	cirrus_seq_write(cirrus,VGA_SEQ_CLOCK_MODE,0x01);
	cirrus_seq_write(cirrus,VGA_SEQ_PLANE_WRITE,0xff);
	cirrus_seq_write(cirrus,VGA_SEQ_CHARACTER_MAP,0x00);
	cirrus_seq_write(cirrus,VGA_SEQ_MEMORY_MODE,0x0e);
	cirrus_seq_write(cirrus,CIRRUS_SEQ_UNLOCK,0x12);
	cirrus_seq_write(cirrus,CIRRUS_SEQ_MODE,0xa7);
	cirrus_gfx_write(cirrus,VGA_GFX_SET_RESET,0x00);
	cirrus_gfx_write(cirrus,VGA_GFX_ENABLE_SET_RESET,0x00);
	cirrus_gfx_write(cirrus,VGA_GFX_COMPARE,0x00);
	cirrus_gfx_write(cirrus,VGA_GFX_ROTATE,0x00);
	cirrus_gfx_write(cirrus,VGA_GFX_PLANE_READ,0x00);
	cirrus_gfx_write(cirrus,VGA_GFX_MODE,CIRRUS_GFX_MODE_256);
	cirrus_gfx_write(cirrus,VGA_GFX_MISC,0x01);
	cirrus_gfx_write(cirrus,VGA_GFX_COMPARE_MASK,0x0f);
	cirrus_gfx_write(cirrus,VGA_GFX_BIT_MASK,0xff);
	cirrus_crtc_write(cirrus,VGA_CRTC_V_SYNC_END,0x00);
	for(size_t i=0;i<ARRAYLEN(crtc_values);i++)
		cirrus_crtc_write(cirrus,crtc_values[i][0],crtc_values[i][1]);
	cirrus_io_write(cirrus,VGA_MISC_WRITE,0x0f);
	cirrus_attr_write(cirrus,0x10,0x01);
	cirrus_attr_write(cirrus,0x11,0x00);
	cirrus_attr_write(cirrus,0x12,0x0f);
	cirrus_attr_write(cirrus,0x13,0x00);
	cirrus_attr_write(cirrus,0x14,0x00);
	cirrus_io_write(cirrus,VGA_PEL_MASK,0xff);
	cirrus_seq_write(cirrus,VGA_SEQ_RESET,0x03);
}

static int cirrus_set_mode(device*dev,const display_mode*mode){
	cirrus_vga*cirrus=dev?dev->data:NULL;
	uintn_t flags;
	if(unlikely(!cirrus||!mode))RET(EINVAL);
	if(unlikely(mode->width!=CIRRUS_WIDTH||mode->height!=CIRRUS_HEIGHT||
		mode->stride!=CIRRUS_STRIDE||mode->format!=FORMAT_BGR565||
		mode->buffer_length>CIRRUS_REQUIRED||mode->buffer_length>cirrus->framebuffer_size))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&cirrus->lock);
	cirrus_program_mode(cirrus);
	spinlock_unlock_irqrestore(&cirrus->lock,flags);
	return 0;
}

static int cirrus_flush(device*dev,const area*dirty){
	(void)dev;
	return dirty?0:EINVAL;
}

static int cirrus_probe(device*dev){
	cirrus_vga*cirrus=dev?dev->data:NULL;
	size_t required=CIRRUS_REQUIRED;
	int r;
	if(unlikely(!cirrus||!cirrus->pdev||!cirrus->io||!cirrus->framebuffer))RET(EINVAL);
	if(unlikely(cirrus->framebuffer_size<required))RET(ENOSPC);
	cirrus->mode=(display_mode){
		.id=0,.refresh_millihz=60000,.width=CIRRUS_WIDTH,.height=CIRRUS_HEIGHT,
		.stride=CIRRUS_STRIDE,.buffer_length=required,.format=FORMAT_BGR565,
		.flags=DISPLAY_MODE_PREFERRED,
	};
	CHKRET(cirrus_set_mode(dev,&cirrus->mode));
	CHKRET(display_device_init(
		&cirrus->display,dev,cirrus->framebuffer,required,&cirrus->mode,1,0
	));
	if((r=screen_clear(&cirrus->display.screen))!=0){
		(void)display_device_unregister(&cirrus->display);
		return r;
	}
	dev_info(dev,"Cirrus VGA %ux%u 16bpp framebuffer at 0x%"FMT_H64,
		CIRRUS_WIDTH,CIRRUS_HEIGHT,pci_resource_start(cirrus->pdev,CIRRUS_FB_BAR));
	return 0;
}

static int cirrus_remove(device*dev){
	cirrus_vga*cirrus=dev?dev->data:NULL;
	return cirrus?display_device_unregister(&cirrus->display):0;
}

static const display_ops cirrus_ops={
	.set_mode=cirrus_set_mode,
	.flush=cirrus_flush,
};

static display_driver cirrus_driver={
	.driver={
		.id="cirrus-vga",
		.name="QEMU Cirrus VGA",
		.type=DRIVER_DISPLAY,
		.data_size=sizeof(cirrus_vga),
		.probe=cirrus_probe,
		.remove=cirrus_remove,
		.features={.console=true,.mmio=true},
	},
	.ops=&cirrus_ops,
};

static const struct pci_device_id cirrus_ids[]={
	{
		.vendor=CIRRUS_VENDOR_ID,.device=CIRRUS_DEVICE_ID,
		.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID,
	},
	{},
};

static int cirrus_pci_probe(pci_dev*pdev,const struct pci_device_id*id){
	device*dev;
	cirrus_vga*cirrus;
	int r;
	(void)id;
	if(unlikely(!pdev||!pdev->dev))RET(EINVAL);
	if((r=pci_enable_device(pdev))!=0)return r;
	if(unlikely(!(pdev->resource[CIRRUS_FB_BAR].flags&PCI_RESOURCE_MEM)||
		!(pdev->resource[CIRRUS_IO_BAR].flags&PCI_RESOURCE_IO)||
		pci_resource_len(pdev,CIRRUS_IO_BAR)<CIRRUS_IO_SIZE)){
		r=ENODEV;
		goto fail_disable;
	}
	if(unlikely(!(dev=device_create_by_driver(&cirrus_driver.driver)))){
		r=errno?:ENOMEM;
		goto fail_disable;
	}
	cirrus=dev->data;
	cirrus->pdev=pdev;
	cirrus->io=pci_iomap(pdev,CIRRUS_IO_BAR);
	cirrus->framebuffer=pci_iomap(pdev,CIRRUS_FB_BAR);
	cirrus->framebuffer_size=pci_resource_len(pdev,CIRRUS_FB_BAR);
	spinlock_init(&cirrus->lock);
	snprintf(dev->id,sizeof(dev->id),"cirrus-vga-%u",pdev->devfn);
	if(!cirrus->io||!cirrus->framebuffer){
		r=EFAULT;
		goto fail_device;
	}
	if((r=device_register(drv_system,dev))!=0)goto fail_device;
	if((r=driver_call_probe(dev))!=0){
		int cleanup=device_unregister(dev);
		if(cleanup)return cleanup;
		goto fail_data;
	}
	pci_set_drvdata(pdev,dev);
	return 0;
fail_device:
	free(dev->data);
	free(dev);
fail_disable:
	pci_disable_device(pdev);
	return r;
fail_data:
	free(dev->data);
	free(dev);
	pci_disable_device(pdev);
	return r;
}

static void cirrus_pci_remove(pci_dev*pdev){
	device*dev=pci_get_drvdata(pdev);
	if(!dev)return;
	if(device_unregister(dev)!=0)return;
	pci_set_drvdata(pdev,NULL);
	free(dev->data);
	free(dev);
	pci_disable_device(pdev);
}

static pci_driver cirrus_pci_driver={
	.name="cirrus-vga-pci",
	.id_table=cirrus_ids,
	.probe=cirrus_pci_probe,
	.remove=cirrus_pci_remove,
};

REGISTER_DRIVER(cirrus_driver);
REGISTER_PCI_DRIVER(cirrus_pci_driver);
