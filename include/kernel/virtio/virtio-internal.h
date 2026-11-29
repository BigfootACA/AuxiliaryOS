/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * VirtIO split ring internals
 */

#ifndef _KERNEL_VIRTIO_INTERNAL_H
#define _KERNEL_VIRTIO_INTERNAL_H
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<limits.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/dma.h>
#include<kernel/virtio/virtio.h>

#define VIRTIO_RING_ALIGN_DESC 16U
#define VIRTIO_RING_ALIGN_AVAIL 2U
#define VIRTIO_RING_ALIGN_USED 4U
#define VIRTIO_QUEUE_NO_DESC UINT16_MAX

#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
#define virtio_bswap16(v) __builtin_bswap16(v)
#define virtio_bswap32(v) __builtin_bswap32(v)
#define virtio_bswap64(v) __builtin_bswap64(v)
#else
#define virtio_bswap16(v) (v)
#define virtio_bswap32(v) (v)
#define virtio_bswap64(v) (v)
#endif

#define virtio_cpu_to_le16(v) ((uint16_t)virtio_bswap16((uint16_t)(v)))
#define virtio_cpu_to_le32(v) ((uint32_t)virtio_bswap32((uint32_t)(v)))
#define virtio_cpu_to_le64(v) ((uint64_t)virtio_bswap64((uint64_t)(v)))
#define virtio_le16_to_cpu(v) virtio_cpu_to_le16(v)
#define virtio_le32_to_cpu(v) virtio_cpu_to_le32(v)
#define virtio_le64_to_cpu(v) virtio_cpu_to_le64(v)

struct virtio_vring_desc{
	uint64_t addr;
	uint32_t len;
	uint16_t flags;
	uint16_t next;
}cdecl_attr_packed;

struct virtio_vring_avail{
	uint16_t flags;
	uint16_t idx;
	uint16_t ring[];
}cdecl_attr_packed;

struct virtio_vring_used_elem{
	uint32_t id;
	uint32_t len;
}cdecl_attr_packed;

struct virtio_vring_used{
	uint16_t flags;
	uint16_t idx;
	struct virtio_vring_used_elem ring[];
}cdecl_attr_packed;

static_assert(sizeof(struct virtio_vring_desc)==16,"VirtIO descriptor layout mismatch");
static_assert(offsetof(struct virtio_vring_desc,next)==14,"VirtIO descriptor offset mismatch");
static_assert(sizeof(struct virtio_vring_used_elem)==8,"VirtIO used element layout mismatch");
static_assert(offsetof(struct virtio_vring_avail,ring)==4,"VirtIO available ring offset mismatch");
static_assert(offsetof(struct virtio_vring_used,ring)==4,"VirtIO used ring offset mismatch");

struct virtio_desc_state{
	void*cookie;
	dma_addr_t dma;
	size_t length;
	uint16_t chain_head;
	uint16_t chain_next;
	uint16_t chain_length;
	dma_direction dir;
	bool mapped;
	bool owned_mapping;
	bool head;
};

struct virtio_split_queue{
	virtio_queue pub;
	spinlock lock;
	struct virtio_vring_desc*desc;
	struct virtio_vring_avail*avail;
	struct virtio_vring_used*used;
	dma_addr_t desc_dma;
	dma_addr_t avail_dma;
	dma_addr_t used_dma;
	void*ring;
	dma_addr_t ring_dma;
	size_t ring_size;
	size_t desc_size;
	size_t avail_size;
	size_t used_size;
	struct virtio_desc_state*state;
	uint16_t size;
	uint16_t free_head;
	uint16_t num_free;
	uint16_t avail_idx;
	uint16_t last_used_idx;
	/* Ring memory comes from dma_alloc_coherent(); cache maintenance is
	 * therefore needed only for transports which failed to retain that map. */
	bool rings_coherent;
	bool callback_disabled;
	bool broken;
};

static inline struct virtio_split_queue*virtio_split(virtio_queue*vq){
	return vq?(struct virtio_split_queue*)vq->priv:NULL;
}

/*
 * The PCI transport's per-queue notify cache, from pci.c: set up queues
 * over a RAM notify region and notify them concurrently. 0, or EIO after
 * logging what failed.
 */
extern int virtio_pci_notify_selftest(void);
struct bio;
extern int virtio_blk_submit_selftest(virtio_queue*vq,struct bio*b,bool polling);

#endif
