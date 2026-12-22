/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * VirtIO 1.x transport-independent interface
 */

#ifndef _KERNEL_VIRTIO_H
#define _KERNEL_VIRTIO_H
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<limits.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#ifdef __cplusplus
extern "C"{
#endif

typedef struct virtio_device virtio_device;
typedef struct virtio_driver virtio_driver;
typedef struct virtio_queue virtio_queue;
typedef struct virtio_transport_ops virtio_transport_ops;
typedef struct virtio_device_id virtio_device_id;
typedef struct virtio_sg virtio_sg;

#define VIRTIO_VENDOR_ANY 0xffffffffU
#define VIRTIO_ID_NONE 0
#define VIRTIO_F_VERSION_1 32
#define VIRTIO_F_RING_INDIRECT_DESC 28
#define VIRTIO_F_RING_EVENT_IDX 29
#define VIRTIO_F_ACCESS_PLATFORM 33

#define VIRTIO_STATUS_ACKNOWLEDGE 0x01
#define VIRTIO_STATUS_DRIVER      0x02
#define VIRTIO_STATUS_DRIVER_OK   0x04
#define VIRTIO_STATUS_FEATURES_OK 0x08
#define VIRTIO_STATUS_NEEDS_RESET 0x40
#define VIRTIO_STATUS_FAILED      0x80

#define VIRTIO_DESC_F_NEXT     1
#define VIRTIO_DESC_F_WRITE    2
#define VIRTIO_DESC_F_INDIRECT 4
#define VIRTIO_AVAIL_F_NO_INTERRUPT 1
#define VIRTIO_USED_F_NO_NOTIFY 1

struct virtio_device_id{
	uint32_t device;
	uint32_t vendor;
};

struct virtio_sg{
	void*addr;
	size_t length;
	bool device_writes;
	/* Set for a buffer whose DMA address is owned by the caller. */
	dma_addr_t dma;
	bool dma_mapped;
};

/*
 * Transport callbacks operate on host-endian values. setup_queue receives
 * three independently usable DMA addresses and must enable queue index only
 * after programming all of them. A failed setup must leave the queue disabled.
 */
struct virtio_transport_ops{
	uint8_t(*get_status)(virtio_device*vdev);
	void(*set_status)(virtio_device*vdev,uint8_t status);
	uint64_t(*get_features)(virtio_device*vdev);
	int(*set_features)(virtio_device*vdev,uint64_t features);
	uint16_t(*get_queue_size)(virtio_device*vdev,uint16_t index);
	int(*setup_queue)(
		virtio_device*vdev,uint16_t index,uint16_t size,
		dma_addr_t desc,dma_addr_t avail,dma_addr_t used
	);
	void(*del_queue)(virtio_device*vdev,uint16_t index);
	void(*notify_queue)(virtio_device*vdev,uint16_t index);
	void(*reset)(virtio_device*vdev);
	int(*read_config)(virtio_device*vdev,size_t off,void*buf,size_t len);
	int(*write_config)(virtio_device*vdev,size_t off,const void*buf,size_t len);
};

struct virtio_device{
	device*dev;
	const virtio_transport_ops*ops;
	uint32_t device_id;
	uint32_t vendor_id;
	uint64_t device_features;
	uint64_t features;
	uint8_t status;
	bool legacy;
	virtio_driver*driver;
	virtio_queue*queues;
	void*priv;
	void*driver_data;
	void(*config_changed)(virtio_device*vdev);
	virtio_device*next;
	unsigned interrupt_readers;
	bool removing;
	bool remove_prepared;
	bool handoff_closed;
};

struct virtio_driver{
	const char*name;
	const virtio_device_id*ids;
	uint64_t features;
	int(*probe)(virtio_device*vdev);
	int(*prepare_remove)(virtio_device*vdev);
	void(*cancel_remove)(virtio_device*vdev);
	void(*remove)(virtio_device*vdev);
	virtio_driver*next;
};

struct virtio_queue{
	virtio_device*vdev;
	uint16_t index;
	uint16_t size;
	bool(*callback)(virtio_queue*vq);
	void*priv;
	virtio_queue*next;
};

extern int virtio_register_device(virtio_device*vdev);
extern int virtio_prepare_remove_device(virtio_device*vdev);
extern int virtio_unregister_device(virtio_device*vdev);
extern int virtio_register_driver(virtio_driver*vdrv);
extern int virtio_try_unregister_driver(virtio_driver*vdrv);
extern void virtio_unregister_driver(virtio_driver*vdrv);
extern int virtio_negotiate_features(virtio_device*vdev,uint64_t wanted);
extern int virtio_set_status(virtio_device*vdev,uint8_t status);
extern void virtio_reset_device(virtio_device*vdev);
extern bool virtio_interrupt_begin(virtio_device*vdev);
extern void virtio_interrupt_end(virtio_device*vdev);
extern void virtio_synchronize_interrupts(virtio_device*vdev);
extern int virtio_handoff_drain(virtio_device*vdev,uint64_t timeout_ms);
extern void virtio_handoff_resume(virtio_device*vdev);
extern int virtio_handoff_stop(virtio_device*vdev,uint64_t timeout_ms);
extern bool virtio_interrupt_queues(virtio_device*vdev);
extern bool virtio_interrupt_config(virtio_device*vdev);

extern virtio_queue*virtio_queue_create(virtio_device*vdev,uint16_t index,uint16_t size);
extern void virtio_queue_delete(virtio_queue*vq);
extern int virtio_queue_add(virtio_queue*vq,const virtio_sg*sg,size_t count,void*cookie);
extern bool virtio_queue_kick(virtio_queue*vq);
extern void*virtio_queue_get_buf(virtio_queue*vq,uint32_t*length);
/*
 * Unmap a buffer the device never returned and give back its cookie, NULL
 * when none is left. Only after a reset; the queue takes no more buffers.
 */
extern void*virtio_queue_detach_unused(virtio_queue*vq);
extern void virtio_queue_set_callback(virtio_queue*vq,bool(*callback)(virtio_queue*vq));
extern void virtio_queue_disable_cb(virtio_queue*vq);
extern bool virtio_queue_enable_cb(virtio_queue*vq);
extern bool virtio_queue_interrupt(virtio_queue*vq);
extern size_t virtio_queue_num_free(virtio_queue*vq);
extern bool virtio_queue_is_broken(virtio_queue*vq);

#ifdef __cplusplus
}
#endif
#endif
