/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KERNEL_DRIVERS_NET_VIRTIO_VIRTIO_NET_PRIVATE_H
#define KERNEL_DRIVERS_NET_VIRTIO_VIRTIO_NET_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<linux/if_ether.h>
#include<kernel/soc/dma.h>
#include<kernel/net/netdevice.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/virtio/virtio.h>

#define VIRTIO_ID_NET 1
#define VIRTIO_NET_F_MAC 5
#define VIRTIO_NET_F_MTU 3
#define VIRTIO_NET_F_MRG_RXBUF 15
#define VIRTIO_NET_F_STATUS 16
#define VIRTIO_NET_F_CTRL_VQ 17
#define VIRTIO_NET_F_CTRL_RX 18
#define VIRTIO_NET_F_CTRL_MAC_ADDR 23
#define VIRTIO_NET_S_LINK_UP 1U
#define VIRTIO_NET_CTRL_RX 0U
#define VIRTIO_NET_CTRL_RX_PROMISC 0U
#define VIRTIO_NET_CTRL_RX_ALLMULTI 1U
#define VIRTIO_NET_CTRL_MAC 1U
#define VIRTIO_NET_CTRL_MAC_ADDR_SET 1U
#define VIRTIO_NET_OK 0U
#define VIRTIO_NET_ERR 1U
#define VNET_CONFIG_STATUS 6U
#define VNET_HDR_LEN 10U
#define VNET_MRG_HDR_LEN 12U
#define VNET_QUEUE_MAX 256U
#define VNET_DEFAULT_MTU ETH_DATA_LEN
#define VNET_CTRL_TIMEOUT_MS 1000U
#define VNET_RX_KICK_BATCH 8U
#define VNET_TX_KICK_BATCH 8U

typedef struct virtio_net_hdr{
	uint8_t flags;
	uint8_t gso_type;
	uint16_t hdr_len;
	uint16_t gso_size;
	uint16_t csum_start;
	uint16_t csum_offset;
	uint16_t num_buffers;
}cdecl_attr_packed virtio_net_hdr;

typedef struct virtio_net_ctrl_hdr{
	uint8_t class;
	uint8_t command;
}cdecl_attr_packed virtio_net_ctrl_hdr;

typedef struct vnet_buffer{
	list node;
	uint8_t*data;
	dma_addr_t dma;
	size_t size;
	uint32_t used_length;
	bool completed;
	bool busy;
}vnet_buffer;

typedef struct virtio_net{
	virtio_device*vdev;
	virtio_queue*rxq;
	virtio_queue*txq;
	virtio_queue*ctrlq;
	net_device*netdev;
	spinlock lock;
	mutex ctrl_lock;
	list_queue rx_completed;
	vnet_buffer*rx;
	vnet_buffer*tx;
	uint8_t*rx_frame;
	size_t rx_frame_size;
	uint16_t rx_count;
	uint16_t tx_count;
	uint16_t tx_scan;
	uint16_t rx_pending_kicks;
	uint16_t tx_pending_kicks;
	uint16_t mtu;
	size_t header_length;
	size_t buffer_size;
	uint8_t mac[ETH_ALEN];
	virtio_net_ctrl_hdr ctrl_header;
	uint8_t ctrl_payload[ETH_ALEN];
	uint8_t ctrl_ack;
	wait_queue rx_wait;
	task*rx_worker;
	bool ctrl_broken;
	bool host_promisc;
	bool host_allmulti;
	bool admin_up;
	bool mergeable_rx;
	bool stopping;
}virtio_net;

static_assert(sizeof(virtio_net_hdr)==VNET_MRG_HDR_LEN,"VirtIO net header layout mismatch");
static_assert(sizeof(virtio_net_ctrl_hdr)==2,"VirtIO net control header layout mismatch");

extern virtio_net*vnet_from_dev(net_device*dev);
extern int vnet_set_mac_address(net_device*dev,const void*address,size_t length);
extern int vnet_set_rx_mode(net_device*dev,uint32_t flags);
extern uint16_t vnet_le16(uint16_t value);
extern void vnet_make_local_mac(uint8_t mac[ETH_ALEN]);
extern uint16_t vnet_queue_size(virtio_device*vdev,uint16_t index);
extern int vnet_alloc_buffers(virtio_net*net,vnet_buffer**out,uint16_t count);
extern void vnet_free_buffers(virtio_net*net,vnet_buffer*buffers,uint16_t count);
extern int vnet_read_config(virtio_device*vdev,size_t off,void*buf,size_t len);

#endif
