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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/core/spinlock.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/display-handoff.h>
#include<kernel/core/device-handoff.h>
#include"../../../soc/firmware/qemu-fwcfg.h"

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

typedef enum ramfb_frame_state{
	RAMFB_FRAME_PREPARED,
	RAMFB_FRAME_SWITCHING,
	RAMFB_FRAME_BOUND,
	RAMFB_FRAME_COMMITTED,
}ramfb_frame_state;

typedef struct ramfb_handoff_frame{
	ramfb_config original;
	ramfb_config target;
	ramfb_frame_state state;
}ramfb_handoff_frame;

typedef struct qemu_ramfb{
	display_device display;
	device*fwcfg;
	void*buffer;
	dma_addr_t dma;
	size_t buffer_size;
	ramfb_config config;
	mutex handoff_lock;
	ramfb_handoff_frame*handoff;
	device_handoff_participant retirement;
	device_handoff_participant*suppliers[1];
}qemu_ramfb;

static qemu_fwcfg_client ramfb_client;
static const device_handoff_ops ramfb_retirement_ops;

static const display_mode ramfb_modes[]={
	{
		.id=0,
		.refresh_millihz=60000,
		.width=640,
		.height=480,
		.stride=640*RAMFB_BYTES_PER_PIXEL,
		.buffer_length=640*480*RAMFB_BYTES_PER_PIXEL,
		.format=FORMAT_BGRA8888,
	},
	{
		.id=1,
		.refresh_millihz=60000,
		.width=800,
		.height=600,
		.stride=800*RAMFB_BYTES_PER_PIXEL,
		.buffer_length=800*600*RAMFB_BYTES_PER_PIXEL,
		.format=FORMAT_BGRA8888,
		.flags=DISPLAY_MODE_PREFERRED,
	},
	{
		.id=2,
		.refresh_millihz=60000,
		.width=1024,
		.height=768,
		.stride=1024*RAMFB_BYTES_PER_PIXEL,
		.buffer_length=1024*768*RAMFB_BYTES_PER_PIXEL,
		.format=FORMAT_BGRA8888,
	},
};

_Static_assert(sizeof(ramfb_config)==28,"QEMU RAMFB config ABI");

static int ramfb_configure(device*dev,const display_mode*mode){
	qemu_ramfb*ramfb=dev?dev->data:NULL;
	ramfb_config config;
	bool invalid=!ramfb||!ramfb->fwcfg||!mode;
	if(!invalid)invalid=mode->width>UINT32_MAX||mode->height>UINT32_MAX||mode->stride>UINT32_MAX;
	if(!invalid)invalid=mode->format!=FORMAT_BGRA8888||mode->buffer_length>ramfb->buffer_size;
	if(unlikely(invalid))RET(EINVAL);
	config=(ramfb_config){
		.address=__builtin_bswap64(ramfb->dma),
		.fourcc=__builtin_bswap32(RAMFB_FOURCC_XRGB8888),
		.flags=0,
		.width=__builtin_bswap32((uint32_t)mode->width),
		.height=__builtin_bswap32((uint32_t)mode->height),
		.stride=__builtin_bswap32((uint32_t)mode->stride),
	};
	mutex_lock_uninterruptible(&ramfb->handoff_lock);
	int error=ramfb->handoff?EBUSY:qemu_fwcfg_write_file(RAMFB_FILE,&config,sizeof(config));
	if(!error)ramfb->config=config;
	mutex_unlock(&ramfb->handoff_lock);
	return error;
}

static int ramfb_prepare_handoff(device*dev,const display_handoff_frame*frame,void**prepared){
	qemu_ramfb*ramfb=dev?dev->data:NULL;
	if(!ramfb||!frame||!frame->memory||!prepared)return EINVAL;
	*prepared=NULL;
	const display_mode*mode=&frame->mode;
	bool supported=false;
	for(size_t i=0;i<ARRAY_SIZE(ramfb_modes);i++){
		const display_mode*candidate=&ramfb_modes[i];
		if(mode->width==candidate->width&&mode->height==candidate->height&&mode->stride==candidate->stride&&mode->format==candidate->format)
			supported=true;
	}
	if(!supported)return ENOTSUP;
	ramfb_handoff_frame*snapshot=zalloc(sizeof(*snapshot));
	if(!snapshot)return ENOMEM;
	snapshot->target=(ramfb_config){
		.address=__builtin_bswap64(mm_pinned_phys(frame->memory)),
		.fourcc=__builtin_bswap32(RAMFB_FOURCC_XRGB8888),
		.width=__builtin_bswap32((uint32_t)mode->width),
		.height=__builtin_bswap32((uint32_t)mode->height),
		.stride=__builtin_bswap32((uint32_t)mode->stride),
	};
	mutex_lock_uninterruptible(&ramfb->handoff_lock);
	int error=ramfb->handoff?EBUSY:0;
	if(!error){
		snapshot->original=ramfb->config;
		ramfb->handoff=snapshot;
		*prepared=snapshot;
	}
	mutex_unlock(&ramfb->handoff_lock);
	if(error)free(snapshot);
	return error;
}

static int ramfb_drain_handoff(device*dev,void*prepared){
	qemu_ramfb*ramfb=dev?dev->data:NULL;
	ramfb_handoff_frame*snapshot=prepared;
	if(!ramfb||!snapshot)return EINVAL;
	mutex_lock_uninterruptible(&ramfb->handoff_lock);
	int error=ramfb->handoff!=snapshot||snapshot->state!=RAMFB_FRAME_PREPARED?EBUSY:0;
	if(!error){
		/* A failed control transfer may still have changed hardware. Keep the
		 * framebuffer pinned until the original configuration is confirmed. */
		snapshot->state=RAMFB_FRAME_SWITCHING;
		error=qemu_fwcfg_write_file(RAMFB_FILE,&snapshot->target,sizeof(snapshot->target));
	}
	if(!error){
		ramfb->config=snapshot->target;
		snapshot->state=RAMFB_FRAME_BOUND;
	}
	mutex_unlock(&ramfb->handoff_lock);
	return error;
}

static int ramfb_rollback_handoff(device*dev,void*prepared){
	qemu_ramfb*ramfb=dev?dev->data:NULL;
	ramfb_handoff_frame*snapshot=prepared;
	if(!ramfb||!snapshot)return EINVAL;
	mutex_lock_uninterruptible(&ramfb->handoff_lock);
	int error=ramfb->handoff!=snapshot||snapshot->state==RAMFB_FRAME_COMMITTED?EBUSY:0;
	if(!error&&snapshot->state!=RAMFB_FRAME_PREPARED)error=qemu_fwcfg_write_file(RAMFB_FILE,&snapshot->original,sizeof(snapshot->original));
	if(!error){
		ramfb->config=snapshot->original;
		snapshot->state=RAMFB_FRAME_PREPARED;
	}
	mutex_unlock(&ramfb->handoff_lock);
	return error;
}

static void ramfb_release_handoff(device*dev,void*prepared){
	qemu_ramfb*ramfb=dev?dev->data:NULL;
	ramfb_handoff_frame*snapshot=prepared;
	if(!ramfb||!snapshot)return;
	mutex_lock_uninterruptible(&ramfb->handoff_lock);
	if(ramfb->handoff==snapshot&&snapshot->state==RAMFB_FRAME_PREPARED){
		ramfb->handoff=NULL;
		free(snapshot);
	}
	mutex_unlock(&ramfb->handoff_lock);
}

static int ramfb_commit_handoff(device*dev,void*prepared){
	qemu_ramfb*ramfb=dev?dev->data:NULL;
	ramfb_handoff_frame*snapshot=prepared;
	if(!ramfb||!snapshot||ramfb->handoff!=snapshot||snapshot->state!=RAMFB_FRAME_BOUND)return EINVAL;
	/* Every task has retired. Hardware now scans the caller's retained
	 * framebuffer directly, with its already published PA and stride. */
	snapshot->state=RAMFB_FRAME_COMMITTED;
	return 0;
}

static const display_handoff_ops ramfb_display_handoff_ops={
	.prepare=ramfb_prepare_handoff,
	.drain=ramfb_drain_handoff,
	.rollback=ramfb_rollback_handoff,
	.release=ramfb_release_handoff,
	.commit=ramfb_commit_handoff,
};

typedef struct ramfb_retirement_snapshot{
	qemu_ramfb*ramfb;
	ramfb_handoff_frame*frame;
	ramfb_config original;
	bool disable_started;
}ramfb_retirement_snapshot;

static int ramfb_retirement_prepare(device_handoff_participant*participant,void**prepared){
	qemu_ramfb*ramfb=participant->context;
	ramfb_retirement_snapshot*snapshot=zalloc(sizeof(*snapshot));
	if(!snapshot)return ENOMEM;
	snapshot->ramfb=ramfb;
	mutex_lock_uninterruptible(&ramfb->handoff_lock);
	snapshot->frame=ramfb->handoff;
	snapshot->original=ramfb->config;
	mutex_unlock(&ramfb->handoff_lock);
	*prepared=snapshot;
	return 0;
}

static int ramfb_retirement_drain(device_handoff_participant*participant,void*prepared){
	(void)participant;
	ramfb_retirement_snapshot*snapshot=prepared;
	if(!snapshot)return EINVAL;
	qemu_ramfb*ramfb=snapshot->ramfb;
	mutex_lock_uninterruptible(&ramfb->handoff_lock);
	int error=ramfb->handoff!=snapshot->frame?ESTALE:0;
	if(!error&&snapshot->frame){
		/* A generic display transaction must have installed its preserved
		 * scanout before this consumer allows fw_cfg to close control DMA. */
		if(snapshot->frame->state!=RAMFB_FRAME_BOUND)error=EBUSY;
	}else if(!error){
		ramfb_config disabled={0};
		snapshot->disable_started=true;
		error=qemu_fwcfg_write_file(RAMFB_FILE,&disabled,sizeof(disabled));
		if(!error)ramfb->config=disabled;
	}
	mutex_unlock(&ramfb->handoff_lock);
	return error;
}

static void ramfb_retirement_rollback(device_handoff_participant*participant,void*prepared){
	(void)participant;
	ramfb_retirement_snapshot*snapshot=prepared;
	if(!snapshot)return;
	qemu_ramfb*ramfb=snapshot->ramfb;
	/* Suppliers roll back first, so the synchronous control channel is open.
	 * A selected display lease restores itself and retains memory on failure. */
	if(snapshot->frame)return;
	if(!snapshot->disable_started)return;
	mutex_lock_uninterruptible(&ramfb->handoff_lock);
	int error=qemu_fwcfg_write_file(RAMFB_FILE,&snapshot->original,sizeof(snapshot->original));
	if(!error){
		ramfb->config=snapshot->original;
		snapshot->disable_started=false;
	}
	mutex_unlock(&ramfb->handoff_lock);
	if(error)log_warn("RAMFB scanout rollback failed: %s",strerror(error));
}

static void ramfb_retirement_release(device_handoff_participant*participant,void*prepared){
	(void)participant;
	free(prepared);
}

static int ramfb_retirement_stop(device_handoff_participant*participant,void*prepared){
	(void)participant;
	ramfb_retirement_snapshot*snapshot=prepared;
	if(!snapshot)return EINVAL;
	if(snapshot->ramfb->handoff!=snapshot->frame)return ESTALE;
	if(snapshot->frame){
		/* The scanout memory now belongs to the new OS. Only fw_cfg's old
		 * control DMA and the replaced kernel buffer are being retired. */
		if(snapshot->frame->state!=RAMFB_FRAME_COMMITTED)return EBUSY;
	}else if(!snapshot->disable_started||snapshot->ramfb->config.address)return EBUSY;
	return 0;
}

static const device_handoff_ops ramfb_retirement_ops={
	.prepare=ramfb_retirement_prepare,
	.drain=ramfb_retirement_drain,
	.rollback=ramfb_retirement_rollback,
	.release=ramfb_retirement_release,
	.stop=ramfb_retirement_stop,
};

static void ramfb_release_buffer(qemu_ramfb*ramfb){
	ramfb_config config={0};
	if(unlikely(!ramfb||!ramfb->buffer))return;
	/* Stop QEMU scanning out the allocation before returning it to the heap. */
	qemu_fwcfg_write_file(RAMFB_FILE,&config,sizeof(config));
	dma_free_coherent(
		ramfb->fwcfg,ramfb->buffer_size,ramfb->buffer,ramfb->dma
	);
	ramfb->buffer=NULL;
	ramfb->dma=UINT64_MAX;
}

static int ramfb_flush(device*dev,const area*dirty){
	qemu_ramfb*ramfb=dev?dev->data:NULL;
	screen*scr;
	area clipped;
	size_t bytes,offset;
	if(unlikely(!ramfb||!ramfb->fwcfg||!dirty))RET(EINVAL);
	scr=display_get_screen(dev);
	if(unlikely(!scr))RET(EINVAL);
	clipped=*dirty;
	area_fix(&clipped);
	clipped.d.x=MIN(clipped.d.x,scr->width);
	clipped.d.y=MIN(clipped.d.y,scr->height);
	if(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y){
		display_put_screen(scr);
		return 0;
	}
	bytes=(clipped.d.x-clipped.s.x)*RAMFB_BYTES_PER_PIXEL;
	for(size_t y=clipped.s.y;y<clipped.d.y;y++){
		offset=y*scr->stride+clipped.s.x*RAMFB_BYTES_PER_PIXEL;
		dma_sync_single_for_device(
			ramfb->fwcfg,ramfb->dma+offset,bytes,DMA_TO_DEVICE
		);
	}
	display_put_screen(scr);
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
	ramfb->suppliers[0]=qemu_fwcfg_handoff_supplier();
	ramfb->retirement=(device_handoff_participant){
		.name=dev->id,
		.ops=&ramfb_retirement_ops,
		.context=ramfb,
		.suppliers=ramfb->suppliers,
		.supplier_count=ARRAY_SIZE(ramfb->suppliers),
	};
	if((r=device_handoff_register(&ramfb->retirement))){
		int cleanup=display_device_unregister(&ramfb->display);
		if(cleanup)return cleanup;
		ramfb_release_buffer(ramfb);
		return r;
	}
	ramfb_client.handoff=&ramfb->retirement;
	dev_info(
		dev,"QEMU RAM framebuffer %zux%zu XRGB8888 at 0x%"FMT_H64,
		mode->width,mode->height,ramfb->dma
	);
	return screen_clear(&ramfb->display.screen);
}

static const display_ops ramfb_ops={
	.set_mode=ramfb_configure,
	.flush=ramfb_flush,
	.handoff=&ramfb_display_handoff_ops,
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
	ramfb=dev->data;
	mutex_init(&ramfb->handoff_lock,"ramfb-handoff");
	ramfb->fwcfg=fwcfg;
	ramfb->dma=UINT64_MAX;
	/* The fwcfg probe holds its device lock, so use the system root as parent. */
	if((r=device_register(drv_system,dev))!=0){
		device_mem_free_all(dev);
		free(dev->data);
		free(dev);
		return r;
	}
	return 0;
}

static qemu_fwcfg_client ramfb_client={.ready=ramfb_fwcfg_ready,.dma_file=RAMFB_FILE};

static void ramfb_init(void){
	int r=qemu_fwcfg_client_register(&ramfb_client);
	if(r&&r!=EALREADY&&r!=ENODEV)
		log_warn("register fw-cfg client failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(ramfb_init);
