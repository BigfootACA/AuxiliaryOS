/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * QEMU fw_cfg RAM framebuffer
 */

#define TAG "qemu-ramfb"
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/dma.h>
#include<kernel/spinlock.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/driver/display.h>
#include<kernel/driver/qemu_fwcfg.h>

#define RAMFB_FILE "etc/ramfb"
#define RAMFB_FOURCC_XRGB8888 UINT32_C(0x34325258)
#define RAMFB_BYTES_PER_PIXEL 4
#define RAMFB_CURRENT_MODE 1

typedef struct cdecl_attr_packed ramfb_config{
	uint64_t address;
	uint32_t fourcc;
	uint32_t flags;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
}ramfb_config;

typedef struct qemu_ramfb{
	display_device display;
	device*fwcfg;
	void*buffer;
	dma_addr_t dma;
	size_t buffer_size;
}qemu_ramfb;

static const display_mode ramfb_modes[]={
	{
		.id=0,.refresh_millihz=60000,.width=640,.height=480,
		.stride=640*RAMFB_BYTES_PER_PIXEL,
		.buffer_length=640*480*RAMFB_BYTES_PER_PIXEL,
		.format=FORMAT_BGRA8888,
	},
	{
		.id=1,.refresh_millihz=60000,.width=800,.height=600,
		.stride=800*RAMFB_BYTES_PER_PIXEL,
		.buffer_length=800*600*RAMFB_BYTES_PER_PIXEL,
		.format=FORMAT_BGRA8888,.flags=DISPLAY_MODE_PREFERRED,
	},
	{
		.id=2,.refresh_millihz=60000,.width=1024,.height=768,
		.stride=1024*RAMFB_BYTES_PER_PIXEL,
		.buffer_length=1024*768*RAMFB_BYTES_PER_PIXEL,
		.format=FORMAT_BGRA8888,
	},
};

_Static_assert(sizeof(ramfb_config)==28,"QEMU RAMFB config ABI");

static int ramfb_configure(device*dev,const display_mode*mode){
	qemu_ramfb*ramfb=dev?dev->data:NULL;
	ramfb_config config;
	if(unlikely(!ramfb||!ramfb->fwcfg||!mode||
	   mode->width>UINT32_MAX||mode->height>UINT32_MAX||
	   mode->stride>UINT32_MAX||mode->format!=FORMAT_BGRA8888||
	   mode->buffer_length>ramfb->buffer_size))RET(EINVAL);
	config=(ramfb_config){
		.address=__builtin_bswap64(ramfb->dma),
		.fourcc=__builtin_bswap32(RAMFB_FOURCC_XRGB8888),
		.flags=0,
		.width=__builtin_bswap32((uint32_t)mode->width),
		.height=__builtin_bswap32((uint32_t)mode->height),
		.stride=__builtin_bswap32((uint32_t)mode->stride),
	};
	return qemu_fwcfg_write_file(RAMFB_FILE,&config,sizeof(config));
}

static void ramfb_release_buffer(qemu_ramfb*ramfb){
	ramfb_config config={0};
	if(unlikely(!ramfb||!ramfb->buffer))return;
	/* Stop QEMU scanning out the allocation before returning it to the heap. */
	qemu_fwcfg_write_file(RAMFB_FILE,&config,sizeof(config));
	dma_free_coherent(
		ramfb->fwcfg,ramfb->buffer_size,ramfb->buffer,ramfb->dma
	);
	ramfb->buffer=NULL,ramfb->dma=UINT64_MAX;
}

static int ramfb_flush(device*dev,const area*dirty){
	qemu_ramfb*ramfb=dev?dev->data:NULL;
	screen*scr;
	area clipped;
	size_t bytes,offset;
	if(unlikely(!ramfb||!ramfb->fwcfg||!dirty||
	   !(scr=display_get_screen(dev))))RET(EINVAL);
	clipped=*dirty,area_fix(&clipped);
	clipped.d.x=MIN(clipped.d.x,scr->width);
	clipped.d.y=MIN(clipped.d.y,scr->height);
	if(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y)return 0;
	bytes=(clipped.d.x-clipped.s.x)*RAMFB_BYTES_PER_PIXEL;
	for(size_t y=clipped.s.y;y<clipped.d.y;y++){
		offset=y*scr->stride+clipped.s.x*RAMFB_BYTES_PER_PIXEL;
		dma_sync_single_for_device(
			ramfb->fwcfg,ramfb->dma+offset,bytes,DMA_TO_DEVICE
		);
	}
	return 0;
}

static int ramfb_probe(device*dev){
	const qemu_fwcfg_file*file;
	qemu_ramfb*ramfb;
	const display_mode*mode=&ramfb_modes[RAMFB_CURRENT_MODE];
	int r;
	if(unlikely(!dev||!dev->driver||!(ramfb=dev->data)||!ramfb->fwcfg))
		RET(EINVAL);
	if(unlikely(!(file=qemu_fwcfg_find(RAMFB_FILE))))RET(ENODEV);
	if(unlikely(file->size!=sizeof(ramfb_config)))RET(EPROTO);
	ramfb->buffer_size=ramfb_modes[ARRAYLEN(ramfb_modes)-1].buffer_length;
	ramfb->buffer=dma_alloc_coherent(
		ramfb->fwcfg,ramfb->buffer_size,&ramfb->dma
	);
	if(unlikely(!ramfb->buffer))RET(ENOMEM);
	if((r=ramfb_configure(dev,mode))!=0){
		ramfb_release_buffer(ramfb);
		return r;
	}
	if((r=display_device_init(
	   &ramfb->display,dev,ramfb->buffer,ramfb->buffer_size,
	   ramfb_modes,ARRAYLEN(ramfb_modes),RAMFB_CURRENT_MODE
	))!=0){
		ramfb_release_buffer(ramfb);
		return r;
	}
	dev_info(
		dev,"QEMU RAM framebuffer %zux%zu XRGB8888 at 0x%"FMT_H64,
		mode->width,mode->height,ramfb->dma
	);
	return screen_clear(&ramfb->display.screen);
}

static const display_ops ramfb_ops={
	.set_mode=ramfb_configure,
	.flush=ramfb_flush,
};

static display_driver ramfb_driver={
	.driver={
		.id="qemu-ramfb",
		.name="QEMU RAM framebuffer",
		.type=DRIVER_DISPLAY,
		.data_size=sizeof(qemu_ramfb),
		.probe=ramfb_probe,
		.features={.console=true},
	},
	.ops=&ramfb_ops,
};

REGISTER_DRIVER(ramfb_driver);

static int ramfb_fwcfg_ready(device*fwcfg){
	qemu_ramfb*ramfb;
	device*dev;
	int r;
	if(unlikely(!fwcfg||!qemu_fwcfg_find(RAMFB_FILE)))RET(ENODEV);
	if(device_find_by_driver_id(ramfb_driver.driver.id))RET(EALREADY);
	if(unlikely(!(dev=device_create_by_driver(&ramfb_driver.driver))))
		return errno?:ENOMEM;
	strncpy(dev->id,"qemu-ramfb0",sizeof(dev->id)-1);
	ramfb=dev->data,ramfb->fwcfg=fwcfg,ramfb->dma=UINT64_MAX;
	/* The fwcfg probe holds its device lock, so use the system root as parent. */
	if((r=device_register(drv_system,dev))!=0){
		device_mem_free_all(dev);
		free(dev->data);
		free(dev);
		return r;
	}
	return 0;
}

static qemu_fwcfg_client ramfb_client={.ready=ramfb_fwcfg_ready};

static void ramfb_init(void){
	int r=qemu_fwcfg_client_register(&ramfb_client);
	if(r&&r!=EALREADY&&r!=ENODEV)
		log_warn("register fw-cfg client failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(ramfb_init);
