/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * VirtIO MMIO 1.x transport
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/irq.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<kernel/virtio/virtio.h>
#include<platform.h>

#define VIRTIO_MMIO_MAGIC             0x000
#define VIRTIO_MMIO_VERSION           0x004
#define VIRTIO_MMIO_DEVICE_ID         0x008
#define VIRTIO_MMIO_VENDOR_ID         0x00c
#define VIRTIO_MMIO_DEVICE_FEATURES   0x010
#define VIRTIO_MMIO_DEVICE_FEATURES_SEL 0x014
#define VIRTIO_MMIO_DRIVER_FEATURES   0x020
#define VIRTIO_MMIO_DRIVER_FEATURES_SEL 0x024
#define VIRTIO_MMIO_GUEST_PAGE_SIZE   0x028
#define VIRTIO_MMIO_QUEUE_SEL         0x030
#define VIRTIO_MMIO_QUEUE_NUM_MAX     0x034
#define VIRTIO_MMIO_QUEUE_NUM         0x038
#define VIRTIO_MMIO_QUEUE_ALIGN       0x03c
#define VIRTIO_MMIO_QUEUE_PFN         0x040
#define VIRTIO_MMIO_QUEUE_READY       0x044
#define VIRTIO_MMIO_QUEUE_NOTIFY      0x050
#define VIRTIO_MMIO_INTERRUPT_STATUS  0x060
#define VIRTIO_MMIO_INTERRUPT_ACK     0x064
#define VIRTIO_MMIO_STATUS            0x070
#define VIRTIO_MMIO_QUEUE_DESC_LOW    0x080
#define VIRTIO_MMIO_QUEUE_DESC_HIGH   0x084
#define VIRTIO_MMIO_QUEUE_AVAIL_LOW   0x090
#define VIRTIO_MMIO_QUEUE_AVAIL_HIGH  0x094
#define VIRTIO_MMIO_QUEUE_USED_LOW    0x0a0
#define VIRTIO_MMIO_QUEUE_USED_HIGH   0x0a4
#define VIRTIO_MMIO_CONFIG_GENERATION 0x0fc
#define VIRTIO_MMIO_CONFIG            0x100
#define VIRTIO_MMIO_MAGIC_VALUE       0x74726976
#define VIRTIO_MMIO_VERSION_MODERN    2
#define VIRTIO_MMIO_INT_VRING         BIT(0)
#define VIRTIO_MMIO_INT_CONFIG        BIT(1)
#define VMMIO_RESET_TIMEOUT_MS        1000U

typedef struct virtio_mmio{
	virtio_device vdev;
	device*dev;
	uint8_t*base;
	size_t length;
	unsigned irq;
	bool irq_claimed;
	bool legacy;
}virtio_mmio;

static uint32_t vmmio_read(virtio_mmio*vm,unsigned off){
	return mmio_read32(vm->base+off);
}

static void vmmio_write(virtio_mmio*vm,unsigned off,uint32_t val){
	mmio_write32(vm->base+off,val);
}

static uint8_t vmmio_get_status(virtio_device*vdev){
	return (uint8_t)vmmio_read((virtio_mmio*)vdev,VIRTIO_MMIO_STATUS);
}

static void vmmio_set_status(virtio_device*vdev,uint8_t status){
	vmmio_write((virtio_mmio*)vdev,VIRTIO_MMIO_STATUS,status);
}

static uint64_t vmmio_get_features(virtio_device*vdev){
	virtio_mmio*vm=(virtio_mmio*)vdev;
	uint64_t features;
	vmmio_write(vm,VIRTIO_MMIO_DEVICE_FEATURES_SEL,0);
	features=vmmio_read(vm,VIRTIO_MMIO_DEVICE_FEATURES);
	if(!vm->legacy){
		vmmio_write(vm,VIRTIO_MMIO_DEVICE_FEATURES_SEL,1);
		features|=(uint64_t)vmmio_read(vm,VIRTIO_MMIO_DEVICE_FEATURES)<<32;
	}
	dev_debug(vm->dev,"virtio-mmio: read features 0x%"FMT_H64,features);
	return features;
}

static int vmmio_set_features(virtio_device*vdev,uint64_t features){
	virtio_mmio*vm=(virtio_mmio*)vdev;
	vmmio_write(vm,VIRTIO_MMIO_DRIVER_FEATURES_SEL,0);
	vmmio_write(vm,VIRTIO_MMIO_DRIVER_FEATURES,(uint32_t)features);
	if(!vm->legacy){
		vmmio_write(vm,VIRTIO_MMIO_DRIVER_FEATURES_SEL,1);
		vmmio_write(vm,VIRTIO_MMIO_DRIVER_FEATURES,(uint32_t)(features>>32));
	}
	return 0;
}

static uint16_t vmmio_get_queue_size(virtio_device*vdev,uint16_t index){
	virtio_mmio*vm=(virtio_mmio*)vdev;
	vmmio_write(vm,VIRTIO_MMIO_QUEUE_SEL,index);
	return (uint16_t)vmmio_read(vm,VIRTIO_MMIO_QUEUE_NUM_MAX);
}

static int vmmio_setup_queue(virtio_device*vdev,uint16_t index,uint16_t size,dma_addr_t desc,dma_addr_t avail,dma_addr_t used){
	virtio_mmio*vm=(virtio_mmio*)vdev;
	uint32_t max;
	vmmio_write(vm,VIRTIO_MMIO_QUEUE_SEL,index);
	if(unlikely(vmmio_read(
		vm,vm->legacy?VIRTIO_MMIO_QUEUE_PFN:VIRTIO_MMIO_QUEUE_READY
	)))RET(EBUSY);
	max=vmmio_read(vm,VIRTIO_MMIO_QUEUE_NUM_MAX);
	if(unlikely(!max||!size||size>max))RET(EINVAL);
	vmmio_write(vm,VIRTIO_MMIO_QUEUE_NUM,size);
	if(vm->legacy){
		if(desc>>(PAGE_SIZE_BITS+32U))RET(E2BIG);
		vmmio_write(vm,VIRTIO_MMIO_QUEUE_ALIGN,PAGE_SIZE);
		vmmio_write(vm,VIRTIO_MMIO_QUEUE_PFN,(uint32_t)(desc>>PAGE_SIZE_BITS));
	}else{
		vmmio_write(vm,VIRTIO_MMIO_QUEUE_DESC_LOW,(uint32_t)desc);
		vmmio_write(vm,VIRTIO_MMIO_QUEUE_DESC_HIGH,(uint32_t)(desc>>32));
		vmmio_write(vm,VIRTIO_MMIO_QUEUE_AVAIL_LOW,(uint32_t)avail);
		vmmio_write(vm,VIRTIO_MMIO_QUEUE_AVAIL_HIGH,(uint32_t)(avail>>32));
		vmmio_write(vm,VIRTIO_MMIO_QUEUE_USED_LOW,(uint32_t)used);
		vmmio_write(vm,VIRTIO_MMIO_QUEUE_USED_HIGH,(uint32_t)(used>>32));
	}
	mem_barrier();
	if(!vm->legacy)vmmio_write(vm,VIRTIO_MMIO_QUEUE_READY,1);
	return 0;
}

static void vmmio_del_queue(virtio_device*vdev,uint16_t index){
	virtio_mmio*vm=(virtio_mmio*)vdev;
	vmmio_write(vm,VIRTIO_MMIO_QUEUE_SEL,index);
	vmmio_write(vm,vm->legacy?VIRTIO_MMIO_QUEUE_PFN:VIRTIO_MMIO_QUEUE_READY,0);
}

static void vmmio_notify_queue(virtio_device*vdev,uint16_t index){
	virtio_mmio*vm=(virtio_mmio*)vdev;
	mem_barrier();
	vmmio_write(vm,VIRTIO_MMIO_QUEUE_NOTIFY,index);
}

static void vmmio_reset(virtio_device*vdev){
	virtio_mmio*vm=(virtio_mmio*)vdev;
	uint64_t started=timer_is_initialized()?timer_read_milliseconds():0;
	unsigned attempts=0;
	vmmio_write(vm,VIRTIO_MMIO_STATUS,0);
	mem_barrier();
	while(vmmio_read(vm,VIRTIO_MMIO_STATUS)){
		if((started&&timer_read_milliseconds()-started>=VMMIO_RESET_TIMEOUT_MS)||
			(!started&&++attempts>=VMMIO_RESET_TIMEOUT_MS)){
			log_error("VirtIO MMIO reset did not complete within %u ms",
				VMMIO_RESET_TIMEOUT_MS);
			return;
		}
		if(sched_is_enabled())task_msleep(1);
		else cpu_relax();
	}
	dev_debug(vm->dev,"virtio-mmio: device reset complete");
}

static int vmmio_read_config(virtio_device*vdev,size_t off,void*buf,size_t len){
	virtio_mmio*vm=(virtio_mmio*)vdev;
	uint8_t*dst=buf;
	uint8_t gen;
	size_t i;
	if(unlikely(!buf||off>vm->length-VIRTIO_MMIO_CONFIG||len>vm->length-VIRTIO_MMIO_CONFIG-off))RET(ERANGE);
	if(vm->legacy){
		for(i=0;i<len;i++)dst[i]=mmio_read8(vm->base+VIRTIO_MMIO_CONFIG+off+i);
		return 0;
	}
	do{
		gen=(uint8_t)vmmio_read(vm,VIRTIO_MMIO_CONFIG_GENERATION);
		mem_barrier();
		for(i=0;i<len;i++)dst[i]=mmio_read8(vm->base+VIRTIO_MMIO_CONFIG+off+i);
		mem_barrier();
	}while(gen!=(uint8_t)vmmio_read(vm,VIRTIO_MMIO_CONFIG_GENERATION));
	return 0;
}

static int vmmio_write_config(
	virtio_device*vdev,size_t off,const void*buf,size_t len
){
	virtio_mmio*vm=(virtio_mmio*)vdev;
	const uint8_t*src=buf;
	if(unlikely(!buf&&len))RET(EINVAL);
	if(unlikely(off>vm->length-VIRTIO_MMIO_CONFIG||len>vm->length-VIRTIO_MMIO_CONFIG-off))RET(ERANGE);
	for(size_t i=0;i<len;i++)mmio_write8(vm->base+VIRTIO_MMIO_CONFIG+off+i,src[i]);
	mem_barrier();
	return 0;
}

static const virtio_transport_ops vmmio_ops={
	.get_status=vmmio_get_status,
	.set_status=vmmio_set_status,
	.get_features=vmmio_get_features,
	.set_features=vmmio_set_features,
	.get_queue_size=vmmio_get_queue_size,
	.setup_queue=vmmio_setup_queue,
	.del_queue=vmmio_del_queue,
	.notify_queue=vmmio_notify_queue,
	.reset=vmmio_reset,
	.read_config=vmmio_read_config,
	.write_config=vmmio_write_config,
};

static bool vmmio_irq(unsigned irq,void*arg){
	virtio_mmio*vm=arg;
	uint32_t status;
	bool handled=false;
	(void)irq;
	status=vmmio_read(vm,VIRTIO_MMIO_INTERRUPT_STATUS);
	/* The MMIO transport owns a dedicated edge-triggered line. QEMU can
	 * leave a second edge pending after the status was consumed by polling;
	 * do not let the generic spurious policy permanently mask the transport. */
	if(!status)return true;
	vmmio_write(vm,VIRTIO_MMIO_INTERRUPT_ACK,status);
	mem_barrier();
	if(status&VIRTIO_MMIO_INT_VRING)
		handled=virtio_interrupt_queues(&vm->vdev);
	if(status&VIRTIO_MMIO_INT_CONFIG){
		(void)virtio_interrupt_config(&vm->vdev);
		handled=true;
	}
	/* A queue interrupt can arrive as soon as the transport is enabled,
	 * before the child driver has installed its queue callback. Claim the
	 * transport status so a shared IRQ is not masked as spurious. */
	if(status&VIRTIO_MMIO_INT_VRING)handled=true;
	return handled;
}

static int vmmio_probe(device*dev){
	virtio_mmio*vm;
	irq_type type=IRQ_TYPE_LEVEL_HIGH;
	int r;
	if(unlikely(!dev||!dev->driver||!(vm=dev->data)))RET(EINVAL);
	if(unlikely(!dev->res))RET(ENODEV);
	if(unlikely(dev->res->length<VIRTIO_MMIO_CONFIG))RET(ERANGE);
	vm->dev=dev;
	vm->base=(uint8_t*)(uintn_t)dev->res->base;
	vm->length=dev->res->length;
	if(vmmio_read(vm,VIRTIO_MMIO_MAGIC)!=VIRTIO_MMIO_MAGIC_VALUE)RET(ENODEV);
	/* QEMU describes unused transport slots with DeviceID zero. */
	if(!vmmio_read(vm,VIRTIO_MMIO_DEVICE_ID))return 0;
	if(vmmio_read(vm,VIRTIO_MMIO_VERSION)==1)vm->legacy=true;
	else if(unlikely(vmmio_read(vm,VIRTIO_MMIO_VERSION)!=VIRTIO_MMIO_VERSION_MODERN)){
		dev_warn(
			dev,
			"virtio-mmio: unsupported version %u for device %u",
			vmmio_read(vm,VIRTIO_MMIO_VERSION),vmmio_read(vm,VIRTIO_MMIO_DEVICE_ID)
		);
		RET(ENOTSUP);
	}
	vm->vdev.dev=dev;
	vm->vdev.ops=&vmmio_ops;
	vm->vdev.device_id=vmmio_read(vm,VIRTIO_MMIO_DEVICE_ID);
	vm->vdev.vendor_id=vmmio_read(vm,VIRTIO_MMIO_VENDOR_ID);
	vm->vdev.legacy=vm->legacy;
	if(vm->legacy)vmmio_write(vm,VIRTIO_MMIO_GUEST_PAGE_SIZE,PAGE_SIZE);
	if(unlikely((r=of_irq_get(&dev->of,0,&vm->irq,&type))!=0))return r;
	if(unlikely((r=irq_register(vm->irq,vmmio_irq,vm,"virtio-mmio"))!=0))return r;
	vm->irq_claimed=true;
	if(unlikely((r=irq_set_type(vm->irq,type))!=0))goto fail_irq;
	irq_enable(vm->irq);
	dev_debug(
		dev,
		"virtio-mmio: registering device %u version %u features 0x%"FMT_H64,
		vm->vdev.device_id,vmmio_read(vm,VIRTIO_MMIO_VERSION),vmmio_get_features(&vm->vdev)
	);
	if(unlikely((r=virtio_register_device(&vm->vdev))!=0))goto fail_irq;
	dev_info(dev,"VirtIO MMIO device %u vendor 0x%08x at 0x%"FMT_HN,vm->vdev.device_id,vm->vdev.vendor_id,(uintn_t)vm->base);
	return 0;
fail_irq:
	irq_unregister_handler(vm->irq,vmmio_irq,vm);
	virtio_synchronize_interrupts(&vm->vdev);
	vm->irq_claimed=false;
	return r;
}

static of_match vmmio_of_match[]={
	{"virtio,mmio",NULL},
	{NULL,NULL},
};

static driver vmmio_driver={
	.id="virtio-mmio",
	.name="VirtIO MMIO transport",
	.type=DRIVER_GENERIC,
	.probe=vmmio_probe,
	.data_size=sizeof(virtio_mmio),
	.of=vmmio_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(vmmio_driver);
