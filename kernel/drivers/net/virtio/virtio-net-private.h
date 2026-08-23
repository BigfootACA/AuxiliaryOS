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
#define VIRTIO_NET_F_CSUM 0
#define VIRTIO_NET_F_GUEST_CSUM 1
#define VIRTIO_NET_F_CTRL_GUEST_OFFLOADS 2
#define VIRTIO_NET_F_MAC 5
#define VIRTIO_NET_F_MTU 3
#define VIRTIO_NET_F_GUEST_TSO4 7
#define VIRTIO_NET_F_GUEST_TSO6 8
#define VIRTIO_NET_F_GUEST_ECN 9
#define VIRTIO_NET_F_HOST_TSO4 11
#define VIRTIO_NET_F_HOST_TSO6 12
#define VIRTIO_NET_F_HOST_ECN 13
#define VIRTIO_NET_F_MRG_RXBUF 15
#define VIRTIO_NET_F_STATUS 16
#define VIRTIO_NET_F_CTRL_VQ 17
#define VIRTIO_NET_F_CTRL_RX 18
#define VIRTIO_NET_F_CTRL_VLAN 19
#define VIRTIO_NET_F_GUEST_ANNOUNCE 21
#define VIRTIO_NET_F_MQ 22
#define VIRTIO_NET_F_CTRL_MAC_ADDR 23
#define VNET_F_ANY_LAYOUT 27
#define VIRTIO_NET_F_GUEST_USO4 54
#define VIRTIO_NET_F_GUEST_USO6 55
#define VIRTIO_NET_F_HOST_USO 56
#define VIRTIO_NET_F_HASH_REPORT 57
#define VIRTIO_NET_F_GUEST_HDRLEN 59
#define VIRTIO_NET_F_RSS 60
#define VIRTIO_NET_F_SPEED_DUPLEX 63
#define VIRTIO_NET_S_LINK_UP 1U
#define VIRTIO_NET_S_ANNOUNCE 2U
#define VIRTIO_NET_CTRL_RX 0U
#define VIRTIO_NET_CTRL_RX_PROMISC 0U
#define VIRTIO_NET_CTRL_RX_ALLMULTI 1U
#define VIRTIO_NET_CTRL_MAC 1U
#define VIRTIO_NET_CTRL_MAC_ADDR_SET 1U
#define VIRTIO_NET_CTRL_VLAN 2U
#define VIRTIO_NET_CTRL_VLAN_ADD 0U
#define VIRTIO_NET_CTRL_VLAN_DEL 1U
#define VIRTIO_NET_CTRL_ANNOUNCE 3U
#define VIRTIO_NET_CTRL_ANNOUNCE_ACK 0U
#define VIRTIO_NET_CTRL_MQ 4U
#define VIRTIO_NET_CTRL_MQ_VQ_PAIRS_SET 0U
#define VIRTIO_NET_CTRL_MQ_RSS_CONFIG 1U
#define VIRTIO_NET_CTRL_MQ_HASH_CONFIG 2U
#define VIRTIO_NET_CTRL_GUEST_OFFLOADS 5U
#define VIRTIO_NET_CTRL_GUEST_OFFLOADS_SET 0U
#define VIRTIO_NET_CTRL_MQ_VQ_PAIRS_MAX 0x8000U
#define VIRTIO_NET_RSS_HASH_TYPES 0x3fU
#define VIRTIO_NET_HDR_F_NEEDS_CSUM 1U
#define VIRTIO_NET_HDR_F_DATA_VALID 2U
#define VIRTIO_NET_HDR_GSO_NONE 0U
#define VIRTIO_NET_HDR_GSO_TCPV4 1U
#define VIRTIO_NET_HDR_GSO_TCPV6 4U
#define VIRTIO_NET_HDR_GSO_UDP_L4 5U
#define VIRTIO_NET_HDR_GSO_ECN 0x80U
#define VIRTIO_NET_HASH_REPORT_NONE 0U
#define VIRTIO_NET_HASH_REPORT_IPV4 1U
#define VIRTIO_NET_HASH_REPORT_TCPV4 2U
#define VIRTIO_NET_HASH_REPORT_UDPV4 3U
#define VIRTIO_NET_HASH_REPORT_IPV6 4U
#define VIRTIO_NET_HASH_REPORT_TCPV6 5U
#define VIRTIO_NET_HASH_REPORT_UDPV6 6U
#define VIRTIO_NET_HASH_REPORT_IPV6_EX 7U
#define VIRTIO_NET_HASH_REPORT_TCPV6_EX 8U
#define VIRTIO_NET_HASH_REPORT_UDPV6_EX 9U
#define VIRTIO_NET_OK 0U
#define VIRTIO_NET_ERR 1U
#define VNET_CONFIG_STATUS 6U
#define VNET_CONFIG_SPEED 12U
#define VNET_CONFIG_DUPLEX 16U
#define VNET_CONFIG_RSS_KEY_SIZE 17U
#define VNET_CONFIG_RSS_TABLE_SIZE 18U
#define VNET_CONFIG_RSS_HASH_TYPES 20U
#define VNET_HDR_LEN 10U
#define VNET_MRG_HDR_LEN 12U
#define VNET_HASH_HDR_LEN 20U
#define VNET_QUEUE_MAX 256U
#define VNET_DEFAULT_MTU ETH_DATA_LEN
#define VNET_CTRL_TIMEOUT_MS 1000U
#define VNET_RSS_TABLE_MAX 128U
#define VNET_RSS_KEY_MAX 40U
#define VNET_RSS_CONFIG_MAX (11U+2U*VNET_RSS_TABLE_MAX+VNET_RSS_KEY_MAX)
#define VNET_CTRL_PAYLOAD_MAX VNET_RSS_CONFIG_MAX
#define VNET_RX_KICK_BATCH 8U
#define VNET_TX_KICK_BATCH 8U
#define VNET_GSO_TX_BUFFERS 2U
#define VNET_GSO_MAX_SIZE UINT16_MAX

typedef struct virtio_net_hdr{
	uint8_t flags;
	uint8_t gso_type;
	uint16_t hdr_len;
	uint16_t gso_size;
	uint16_t csum_start;
	uint16_t csum_offset;
	uint16_t num_buffers;
}cdecl_attr_packed virtio_net_hdr;

typedef struct virtio_net_hash_hdr{
	virtio_net_hdr hdr;
	uint16_t hash_value_lo;
	uint16_t hash_value_hi;
	uint16_t hash_report;
	uint16_t padding;
}cdecl_attr_packed virtio_net_hash_hdr;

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

typedef struct virtio_net virtio_net;

typedef struct vnet_queue_pair{
	virtio_net*net;
	virtio_queue*rxq;
	virtio_queue*txq;
	spinlock lock;
	list_queue rx_completed;
	vnet_buffer*rx;
	vnet_buffer*tx;
	vnet_buffer*gso_tx;
	uint8_t*rx_frame;
	size_t rx_frame_size;
	uint16_t rx_count;
	uint16_t tx_count;
	uint16_t gso_tx_count;
	uint16_t tx_scan;
	uint16_t gso_tx_scan;
	uint16_t rx_pending_kicks;
	uint16_t tx_pending_kicks;
	uint16_t index;
	wait_queue rx_wait;
	task*rx_worker;
	bool stopping;
}vnet_queue_pair;

struct virtio_net{
	virtio_device*vdev;
	virtio_queue*ctrlq;
	net_device*netdev;
	spinlock lock;
	mutex ctrl_lock;
	wait_queue ctrl_wait;
	wait_queue config_wait;
	vnet_queue_pair*pairs;
	task*config_worker;
	uint16_t pair_count;
	uint16_t max_pair_count;
	uint16_t mtu;
	uint16_t rss_table_size;
	uint32_t rss_hash_types;
	uint64_t guest_offloads;
	uint64_t guest_offloads_capable;
	size_t header_length;
	size_t buffer_size;
	size_t gso_buffer_size;
	uint8_t mac[ETH_ALEN];
	uint8_t rss_key[VNET_RSS_KEY_MAX];
	uint8_t rss_key_size;
	virtio_net_ctrl_hdr ctrl_header;
	uint8_t ctrl_payload[VNET_CTRL_PAYLOAD_MAX];
	uint8_t ctrl_ack;
	bool ctrl_broken;
	bool host_promisc;
	bool host_allmulti;
	bool admin_up;
	bool carrier_up;
	bool mergeable_rx;
	bool guest_gso;
	bool rss_enabled;
	bool hash_report;
	bool config_pending;
	bool stopping;
};

static_assert(sizeof(virtio_net_hdr)==VNET_MRG_HDR_LEN,"VirtIO net header layout mismatch");
static_assert(sizeof(virtio_net_hash_hdr)==VNET_HASH_HDR_LEN,"VirtIO net hash header layout mismatch");
static_assert(sizeof(virtio_net_ctrl_hdr)==2,"VirtIO net control header layout mismatch");

extern virtio_net*vnet_from_dev(net_device*dev);
extern int vnet_set_mac_address(net_device*dev,const void*address,size_t length);
extern int vnet_set_rx_mode(net_device*dev,uint32_t flags);
extern int vnet_vlan_rx_add_vid(net_device*dev,uint16_t protocol,uint16_t vid);
extern int vnet_vlan_rx_kill_vid(net_device*dev,uint16_t protocol,uint16_t vid);
extern int vnet_prepare_rss(virtio_net*net,const uint8_t mac[ETH_ALEN]);
extern int vnet_set_queue_pairs(virtio_net*net,uint16_t count);
extern int vnet_set_guest_offloads(virtio_net*net,uint64_t offloads);
extern int vnet_ack_link_announce(virtio_net*net);
extern bool vnet_ctrl_irq(virtio_queue*vq);
extern int vnet_link_up(virtio_net*net,bool*up);
extern int vnet_update_link_settings(virtio_net*net);
extern void vnet_config_changed(virtio_device*vdev);
extern int vnet_config_worker(void*arg);
extern int vnet_start_xmit(net_device*dev,const void*packet,size_t length);
extern int vnet_start_xmit_offload(
	net_device*dev,const void*packet,size_t length,
	const net_packet_offload*offload
);
extern int vnet_rx_worker(void*arg);
extern bool vnet_irq(virtio_queue*vq);
extern void vnet_prepare_tx_checksum(
	const virtio_net*net,virtio_net_hdr*header,uint8_t*packet,size_t length
);
extern int vnet_prepare_tx_offload(
	const virtio_net*net,virtio_net_hdr*header,size_t length,
	const net_packet_offload*offload
);
extern int vnet_prepare_rx_offload(
	const virtio_net*net,const virtio_net_hdr*header,
	uint8_t*packet,size_t length,net_packet_offload*offload
);
extern int vnet_complete_rx_checksum(
	const virtio_net*net,const virtio_net_hdr*header,
	uint8_t*packet,size_t length
);
extern uint16_t vnet_le16(uint16_t value);
extern uint32_t vnet_le32(uint32_t value);
extern uint64_t vnet_le64(uint64_t value);
extern void vnet_make_local_mac(uint8_t mac[ETH_ALEN]);
extern uint16_t vnet_queue_size(virtio_device*vdev,uint16_t index);
extern int vnet_alloc_buffers(
	virtio_net*net,vnet_buffer**out,uint16_t count,size_t size
);
extern void vnet_free_buffers(virtio_net*net,vnet_buffer*buffers,uint16_t count);
extern int vnet_read_config(virtio_device*vdev,size_t off,void*buf,size_t len);

#endif
