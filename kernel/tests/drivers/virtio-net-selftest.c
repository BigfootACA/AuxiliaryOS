/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Synthetic VirtIO network transport test.
 */

#define TAG "virtio-net-test"
#include<kernel/tests/selftest.h>
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<platform.h>
#include<net/if_arp.h>
#include<netinet/in.h>
#include<netinet/tcp.h>
#include<netinet/udp.h>
#include<linux/if_ether.h>
#include<kernel/mm/cache.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/ipv4.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/net/netdevice.h>
#include<kernel/task/task.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/sync.h>
#include<kernel/virtio/virtio.h>
#include"virtio-selftest.h"
#include<kernel/virtio/virtio-internal.h>

#define TEST_VIRTIO_ID_NET 1
#define TEST_VIRTIO_NET_F_CSUM 0
#define TEST_VIRTIO_NET_F_GUEST_CSUM 1
#define TEST_VIRTIO_NET_F_CTRL_GUEST_OFFLOADS 2
#define TEST_VIRTIO_NET_F_MTU 3
#define TEST_VIRTIO_NET_F_MAC 5
#define TEST_VIRTIO_NET_F_GUEST_TSO4 7
#define TEST_VIRTIO_NET_F_GUEST_TSO6 8
#define TEST_VIRTIO_NET_F_GUEST_ECN 9
#define TEST_VIRTIO_NET_F_HOST_TSO4 11
#define TEST_VIRTIO_NET_F_HOST_TSO6 12
#define TEST_VIRTIO_NET_F_HOST_ECN 13
#define TEST_VIRTIO_NET_F_MRG_RXBUF 15
#define TEST_VIRTIO_NET_F_STATUS 16
#define TEST_VIRTIO_NET_F_CTRL_VQ 17
#define TEST_VIRTIO_NET_F_CTRL_RX 18
#define TEST_VIRTIO_NET_F_CTRL_VLAN 19
#define TEST_VIRTIO_NET_F_GUEST_ANNOUNCE 21
#define TEST_VIRTIO_NET_F_MQ 22
#define TEST_VIRTIO_NET_F_CTRL_MAC_ADDR 23
#define TEST_VIRTIO_F_ANY_LAYOUT 27
#define TEST_VIRTIO_NET_F_GUEST_USO4 54
#define TEST_VIRTIO_NET_F_GUEST_USO6 55
#define TEST_VIRTIO_NET_F_HOST_USO 56
#define TEST_VIRTIO_NET_F_HASH_REPORT 57
#define TEST_VIRTIO_NET_F_GUEST_HDRLEN 59
#define TEST_VIRTIO_NET_F_RSS 60
#define TEST_VIRTIO_NET_F_SPEED_DUPLEX 63
#define TEST_VNET_BASE_HDR_LEN 12U
#define TEST_VNET_HDR_LEN 20U
#define TEST_VNET_LEGACY_HDR_LEN 10U
#define TEST_VNET_QUEUE_SIZE 8U
#define TEST_VNET_QUEUE_PAIRS 2U
#define TEST_VNET_QUEUE_COUNT (TEST_VNET_QUEUE_PAIRS*2U+1U)
#define TEST_VNET_CTRL_QUEUE (TEST_VNET_QUEUE_COUNT-1U)
#define TEST_PROTOCOL 0x88b5U
#define TEST_CTRL_RX 0U
#define TEST_CTRL_RX_PROMISC 0U
#define TEST_CTRL_RX_ALLMULTI 1U
#define TEST_CTRL_MAC 1U
#define TEST_CTRL_MAC_ADDR_SET 1U
#define TEST_CTRL_VLAN 2U
#define TEST_CTRL_VLAN_ADD 0U
#define TEST_CTRL_VLAN_DEL 1U
#define TEST_CTRL_ANNOUNCE 3U
#define TEST_CTRL_ANNOUNCE_ACK 0U
#define TEST_CTRL_MQ 4U
#define TEST_CTRL_MQ_VQ_PAIRS_SET 0U
#define TEST_CTRL_MQ_RSS_CONFIG 1U
#define TEST_CTRL_MQ_HASH_CONFIG 2U
#define TEST_CTRL_GUEST_OFFLOADS 5U
#define TEST_CTRL_GUEST_OFFLOADS_SET 0U
#define TEST_GUEST_GRO_FEATURES ( \
	BIT(TEST_VIRTIO_NET_F_GUEST_TSO4)|BIT(TEST_VIRTIO_NET_F_GUEST_TSO6)| \
	BIT(TEST_VIRTIO_NET_F_GUEST_ECN)|BIT(TEST_VIRTIO_NET_F_GUEST_USO4)| \
	BIT(TEST_VIRTIO_NET_F_GUEST_USO6) \
)
#define TEST_GUEST_OFFLOAD_FEATURES ( \
	BIT(TEST_VIRTIO_NET_F_GUEST_CSUM)|TEST_GUEST_GRO_FEATURES| \
	BIT(TEST_VIRTIO_NET_F_GUEST_HDRLEN) \
)
#define TEST_VNET_HDR_F_NEEDS_CSUM 1U
#define TEST_VNET_HDR_GSO_TCPV4 1U
#define TEST_VNET_HDR_GSO_UDP_L4 5U
#define TEST_VNET_HDR_GSO_ECN 0x80U
#define TEST_HASH_REPORT_NONE 0U
#define TEST_HASH_REPORT_IPV4 1U
#define TEST_HASH_REPORT_TCPV4 2U
#define TEST_HASH_REPORT_UDPV4 3U
#define TEST_VNET_STATUS_LINK_UP 1U
#define TEST_VNET_STATUS_ANNOUNCE 2U
#define TEST_RSS_TABLE_SIZE 4U
#define TEST_RSS_KEY_SIZE 16U
#define TEST_RSS_HASH_TYPES 0x3fU
#define TEST_CTRL_PAYLOAD_MAX (11U+2U*128U+40U)
#define TEST_GSO_PAYLOAD_SIZE 2000U
#define TEST_GSO_TCP_OFFSET (ETH_HLEN+20U)
#define TEST_GSO_HEADER_LENGTH (TEST_GSO_TCP_OFFSET+20U)
#define TEST_GSO_FRAME_LENGTH (TEST_GSO_HEADER_LENGTH+TEST_GSO_PAYLOAD_SIZE)
#define TEST_USO_UDP_OFFSET (ETH_HLEN+20U)
#define TEST_USO_HEADER_LENGTH (TEST_USO_UDP_OFFSET+8U)
#define TEST_USO_FRAME_LENGTH (TEST_USO_HEADER_LENGTH+TEST_GSO_PAYLOAD_SIZE)

typedef struct vnet_test_queue{
	struct virtio_vring_desc*desc;
	struct virtio_vring_avail*avail;
	struct virtio_vring_used*used;
	bool ready;
	unsigned notifications;
	uint16_t device_used_idx;
}vnet_test_queue;

typedef struct vnet_test_transport{
	virtio_device vdev;
	uint64_t features;
	uint64_t driver_features;
	uint8_t status;
	uint8_t config[24];
	vnet_test_queue queue[TEST_VNET_QUEUE_COUNT];
	uint16_t ctrl_queue_index;
	uint16_t queue_size;
	uint16_t ctrl_avail_idx;
	uint16_t ctrl_used_idx;
	uint8_t device_mac[ETH_ALEN];
	uint8_t last_ctrl_class;
	uint8_t last_ctrl_command;
	uint8_t last_ctrl_payload[TEST_CTRL_PAYLOAD_MAX];
	size_t last_ctrl_payload_length;
	unsigned ctrl_commands;
	unsigned ctrl_interrupts;
	uint8_t reject_class;
	uint8_t reject_command;
	bool reject_once;
	bool device_promisc;
	bool device_allmulti;
	uint16_t device_queue_pairs;
	uint16_t device_rss_table_size;
	uint32_t device_rss_hash_types;
	uint64_t device_guest_offloads;
	uint8_t device_rss_key_size;
	uint16_t device_vlan;
	unsigned vlan_commands;
	unsigned announce_acks;
	unsigned guest_offload_commands;
	bool device_vlan_present;
	bool rss_configured;
	bool hash_configured;
}vnet_test_transport;

typedef struct vnet_test_ctrl_hdr{
	uint8_t class;
	uint8_t command;
}cdecl_attr_packed vnet_test_ctrl_hdr;

typedef struct vnet_test_hdr{
	uint8_t flags;
	uint8_t gso_type;
	uint16_t hdr_len;
	uint16_t gso_size;
	uint16_t csum_start;
	uint16_t csum_offset;
	uint16_t num_buffers;
}cdecl_attr_packed vnet_test_hdr;

typedef struct vnet_test_hash_hdr{
	vnet_test_hdr hdr;
	uint16_t hash_value_lo;
	uint16_t hash_value_hi;
	uint16_t hash_report;
	uint16_t padding;
}cdecl_attr_packed vnet_test_hash_hdr;

static_assert(sizeof(vnet_test_hdr)==TEST_VNET_BASE_HDR_LEN,"VirtIO net test header layout mismatch");
static_assert(sizeof(vnet_test_hash_hdr)==TEST_VNET_HDR_LEN,"VirtIO net hash header layout mismatch");

typedef struct vnet_test_rx{
	unsigned packets;
	uint8_t payload[16];
	size_t length;
	uint32_t hash;
	net_packet_hash_type hash_type;
	completion done;
}vnet_test_rx;

typedef struct vnet_test_gso_rx{
	uint32_t sequence[2];
	size_t length[2];
	uint8_t flags[2];
	uint8_t first_payload[2];
	uint8_t protocol;
	unsigned packets;
	bool failed;
	completion done;
}vnet_test_gso_rx;

static uint16_t vnet_test_avail(vnet_test_queue*queue);
static void vnet_test_publish_used(vnet_test_queue*queue,uint16_t used);

static uint8_t vnet_test_get_status(virtio_device*vdev){
	return ((vnet_test_transport*)vdev)->status;
}

static void vnet_test_set_status(virtio_device*vdev,uint8_t status){
	((vnet_test_transport*)vdev)->status=status;
}

static uint64_t vnet_test_get_features(virtio_device*vdev){
	return ((vnet_test_transport*)vdev)->features;
}

static void*vnet_test_dma_pointer(dma_addr_t dma){
	uintn_t cpu=mm_phys_to_virt((uintn_t)dma);
	if(cpu==UINTN_MAX)return NULL;
	return (void*)cpu;
}

static uint16_t vnet_test_load_le16(const uint8_t*buffer){
	return (uint16_t)(buffer[0]|(uint16_t)buffer[1]<<8);
}

static uint32_t vnet_test_load_le32(const uint8_t*buffer){
	return (uint32_t)buffer[0]|(uint32_t)buffer[1]<<8|
		(uint32_t)buffer[2]<<16|(uint32_t)buffer[3]<<24;
}

static uint64_t vnet_test_load_le64(const uint8_t*buffer){
	return (uint64_t)vnet_test_load_le32(buffer)|
		(uint64_t)vnet_test_load_le32(buffer+4)<<32;
}

static void vnet_test_store_le32(uint8_t*buffer,uint32_t value){
	buffer[0]=(uint8_t)value;
	buffer[1]=(uint8_t)(value>>8);
	buffer[2]=(uint8_t)(value>>16);
	buffer[3]=(uint8_t)(value>>24);
}

static void vnet_test_control(vnet_test_transport*test){
	vnet_test_queue*queue=&test->queue[test->ctrl_queue_index];
	uint16_t queue_size=test->queue_size?:TEST_VNET_QUEUE_SIZE;
	for(
		unsigned pending=0;
		pending<queue_size&&test->ctrl_avail_idx!=vnet_test_avail(queue);
		pending++
	){
		uint16_t head=virtio_le16_to_cpu(
			queue->avail->ring[test->ctrl_avail_idx%queue_size]
		);
		struct virtio_vring_desc*header_desc;
		struct virtio_vring_desc*body_desc;
		struct virtio_vring_desc*payload_desc=NULL;
		struct virtio_vring_desc*ack_desc;
		vnet_test_ctrl_hdr*header;
		uint8_t*payload=NULL;
		uint8_t*ack;
		size_t payload_length=0;
		bool valid=head<queue_size;
		if(valid){
			header_desc=&queue->desc[head];
			valid=virtio_le16_to_cpu(header_desc->flags)==VIRTIO_DESC_F_NEXT&&
				virtio_le32_to_cpu(header_desc->len)==sizeof(*header);
		}
		if(valid){
			uint16_t body_id=virtio_le16_to_cpu(header_desc->next);
			valid=body_id<queue_size;
			body_desc=valid?&queue->desc[body_id]:NULL;
			if(valid&&virtio_le16_to_cpu(body_desc->flags)==VIRTIO_DESC_F_WRITE)
				ack_desc=body_desc;
			else{
				payload_desc=body_desc;
				valid=valid&&virtio_le16_to_cpu(payload_desc->flags)==VIRTIO_DESC_F_NEXT&&
					virtio_le32_to_cpu(payload_desc->len)<=TEST_CTRL_PAYLOAD_MAX&&
					virtio_le32_to_cpu(payload_desc->len)!=0;
				if(valid){
					uint16_t ack_id=virtio_le16_to_cpu(payload_desc->next);
					valid=ack_id<queue_size;
					ack_desc=valid?&queue->desc[ack_id]:NULL;
				}
			}
		}
		if(valid){
			valid=valid&&virtio_le16_to_cpu(ack_desc->flags)==VIRTIO_DESC_F_WRITE&&
				virtio_le32_to_cpu(ack_desc->len)==1;
		}
		if(!valid)return;
		header=vnet_test_dma_pointer(virtio_le64_to_cpu(header_desc->addr));
		ack=vnet_test_dma_pointer(virtio_le64_to_cpu(ack_desc->addr));
		if(payload_desc){
			payload=vnet_test_dma_pointer(virtio_le64_to_cpu(payload_desc->addr));
			payload_length=virtio_le32_to_cpu(payload_desc->len);
		}
		if(!header||!ack||(payload_length&&!payload))return;
		test->last_ctrl_class=header->class;
		test->last_ctrl_command=header->command;
		test->last_ctrl_payload_length=payload_length;
		if(payload_length)memcpy(test->last_ctrl_payload,payload,payload_length);
		test->ctrl_commands++;
		bool accepted=!(test->reject_once&&test->reject_class==header->class&&test->reject_command==header->command);
		if(test->reject_once&&test->reject_class==header->class&&test->reject_command==header->command)
			test->reject_once=false;
		if(accepted&&header->class==TEST_CTRL_RX&&payload_length==1){
			if(header->command==TEST_CTRL_RX_PROMISC)test->device_promisc=payload[0]!=0;
			else if(header->command==TEST_CTRL_RX_ALLMULTI)test->device_allmulti=payload[0]!=0;
		}else if(accepted&&header->class==TEST_CTRL_MAC&&header->command==TEST_CTRL_MAC_ADDR_SET&&payload_length==ETH_ALEN)
			memcpy(test->device_mac,payload,ETH_ALEN);
		else if(accepted&&header->class==TEST_CTRL_VLAN&&payload_length==2){
			uint16_t vid=vnet_test_load_le16(payload);
			valid=vid<=0x0fffU&&(
				header->command==TEST_CTRL_VLAN_ADD||
				header->command==TEST_CTRL_VLAN_DEL
			);
			if(valid&&header->command==TEST_CTRL_VLAN_ADD){
				test->device_vlan=vid;
				test->device_vlan_present=true;
			}else if(valid&&test->device_vlan_present&&test->device_vlan==vid)
				test->device_vlan_present=false;
			else if(valid&&header->command==TEST_CTRL_VLAN_DEL)valid=false;
			accepted=valid;
			if(valid)test->vlan_commands++;
		}
		else if(accepted&&header->class==TEST_CTRL_ANNOUNCE&&header->command==TEST_CTRL_ANNOUNCE_ACK&&!payload_length){
			test->config[6]&=(uint8_t)~TEST_VNET_STATUS_ANNOUNCE;
			__atomic_add_fetch(&test->announce_acks,1,__ATOMIC_RELEASE);
		}
		else if(accepted&&header->class==TEST_CTRL_MQ&&header->command==TEST_CTRL_MQ_VQ_PAIRS_SET&&payload_length==2)
			test->device_queue_pairs=(uint16_t)(payload[0]|(uint16_t)payload[1]<<8);
		else if(accepted&&header->class==TEST_CTRL_MQ&&header->command==TEST_CTRL_MQ_RSS_CONFIG){
			size_t table_size=payload_length>=8?(size_t)vnet_test_load_le16(payload+4)+1U:0;
			size_t trailer=8U+2U*table_size;
			uint16_t max_tx=0,unclassified=0;
			uint8_t key_size=0;
			valid=table_size&&table_size<=TEST_RSS_TABLE_SIZE&&trailer<=payload_length&&payload_length-trailer>=3U;
			if(valid){
				max_tx=vnet_test_load_le16(payload+trailer);
				key_size=payload[trailer+2U];
				unclassified=vnet_test_load_le16(payload+6);
				valid=trailer+3U+key_size==payload_length&&max_tx&&max_tx<=TEST_VNET_QUEUE_PAIRS&&
					unclassified<max_tx&&vnet_test_load_le32(payload)==TEST_RSS_HASH_TYPES;
			}
			if(valid)for(size_t i=0;i<table_size;i++)
				if(vnet_test_load_le16(payload+8U+2U*i)!=(uint16_t)(i%max_tx))valid=false;
			accepted=valid;
			if(valid){
				test->device_queue_pairs=max_tx;
				test->device_rss_table_size=(uint16_t)table_size;
				test->device_rss_hash_types=vnet_test_load_le32(payload);
				test->device_rss_key_size=key_size;
				test->rss_configured=true;
			}
		}
			else if(accepted&&header->class==TEST_CTRL_MQ&&header->command==TEST_CTRL_MQ_HASH_CONFIG){
				uint8_t key_size=payload_length>=13U?payload[12]:0;
				valid=key_size&&payload_length==13U+key_size&&
					vnet_test_load_le32(payload)==TEST_RSS_HASH_TYPES;
				if(valid)for(size_t i=4;i<12;i++)if(payload[i])valid=false;
				accepted=valid;
				if(valid){
					test->device_rss_hash_types=vnet_test_load_le32(payload);
					test->device_rss_key_size=key_size;
					test->hash_configured=true;
				}
			}
			else if(
				accepted&&header->class==TEST_CTRL_GUEST_OFFLOADS&&
				header->command==TEST_CTRL_GUEST_OFFLOADS_SET&&payload_length==sizeof(uint64_t)
			){
				uint64_t offloads=vnet_test_load_le64(payload);
				valid=(offloads&~(test->driver_features&TEST_GUEST_OFFLOAD_FEATURES))==0;
				accepted=valid;
				if(valid){
					test->device_guest_offloads=offloads;
					test->guest_offload_commands++;
				}
			}
			*ack=accepted?0U:1U;
		cache_wb_data(ack,sizeof(*ack));
		queue->used->ring[test->ctrl_used_idx%queue_size].id=virtio_cpu_to_le32(head);
		queue->used->ring[test->ctrl_used_idx%queue_size].len=virtio_cpu_to_le32(1);
		test->ctrl_used_idx++;
		vnet_test_publish_used(queue,test->ctrl_used_idx);
		test->ctrl_avail_idx++;
	}
}

static int vnet_test_set_features(virtio_device*vdev,uint64_t features){
	vnet_test_transport*test=(vnet_test_transport*)vdev;
	test->driver_features=features;
	test->device_guest_offloads=features&TEST_GUEST_OFFLOAD_FEATURES;
	return 0;
}

static uint16_t vnet_test_get_queue_size(virtio_device*vdev,uint16_t index){
	vnet_test_transport*test=(vnet_test_transport*)vdev;
	return index<TEST_VNET_QUEUE_COUNT?(test->queue_size?:TEST_VNET_QUEUE_SIZE):0;
}

static int vnet_test_setup_queue(
	virtio_device*vdev,uint16_t index,uint16_t size,
	dma_addr_t desc,dma_addr_t avail,dma_addr_t used
){
	vnet_test_transport*test=(vnet_test_transport*)vdev;
	vnet_test_queue*queue;
	uintn_t desc_virt,avail_virt,used_virt;
	uint16_t queue_size=test->queue_size?:TEST_VNET_QUEUE_SIZE;
	if(unlikely(index>=TEST_VNET_QUEUE_COUNT||size!=queue_size))RET(EINVAL);
	queue=&test->queue[index];
	desc_virt=mm_phys_to_virt((uintn_t)desc);
	avail_virt=mm_phys_to_virt((uintn_t)avail);
	used_virt=mm_phys_to_virt((uintn_t)used);
	if(unlikely(desc_virt==UINTN_MAX||avail_virt==UINTN_MAX||used_virt==UINTN_MAX))RET(EFAULT);
	queue->desc=(void*)desc_virt;
	queue->avail=(void*)avail_virt;
	queue->used=(void*)used_virt;
	queue->ready=true;
	return 0;
}

static void vnet_test_del_queue(virtio_device*vdev,uint16_t index){
	vnet_test_transport*test=(vnet_test_transport*)vdev;
	if(index<TEST_VNET_QUEUE_COUNT)test->queue[index].ready=false;
}

static virtio_queue*vnet_test_find_queue(virtio_device*vdev,uint16_t index){
	virtio_queue*queue;
	for(queue=vdev->queues;queue;queue=queue->next)
		if(queue->index==index)return queue;
	return NULL;
}

/*
 * The control queue is answered at once. Deliver its synchronous interrupt
 * through the callback exactly as the production transport would.
 */
static void vnet_test_notify_queue(virtio_device*vdev,uint16_t index){
	vnet_test_transport*test=(vnet_test_transport*)vdev;
	virtio_queue*vq;
	if(index<TEST_VNET_QUEUE_COUNT){
		test->queue[index].notifications++;
		if(
			index>=2&&!(index&1U)&&index==test->ctrl_queue_index&&
			(test->driver_features&BIT(TEST_VIRTIO_NET_F_CTRL_VQ))
		){
			vnet_test_control(test);
			vq=vnet_test_find_queue(vdev,index);
			if(vq&&vq->callback&&virtio_interrupt_begin(vdev)){
				if(vq->callback(vq))test->ctrl_interrupts++;
				virtio_interrupt_end(vdev);
			}
		}
	}
}

static void vnet_test_reset(virtio_device*vdev){
	((vnet_test_transport*)vdev)->status=0;
}

static int vnet_test_read_config(
	virtio_device*vdev,size_t off,void*buffer,size_t length
){
	vnet_test_transport*test=(vnet_test_transport*)vdev;
	if(unlikely(!buffer||off>sizeof(test->config)||length>sizeof(test->config)-off))RET(EINVAL);
	memcpy(buffer,test->config+off,length);
	return 0;
}

static int vnet_test_write_config(
	virtio_device*vdev,size_t off,const void*buffer,size_t length
){
	vnet_test_transport*test=(vnet_test_transport*)vdev;
	if(unlikely(!buffer||off>sizeof(test->config)||length>sizeof(test->config)-off))RET(EINVAL);
	memcpy(test->config+off,buffer,length);
	return 0;
}

static const virtio_transport_ops vnet_test_ops={
	.get_status=vnet_test_get_status,
	.set_status=vnet_test_set_status,
	.get_features=vnet_test_get_features,
	.set_features=vnet_test_set_features,
	.get_queue_size=vnet_test_get_queue_size,
	.setup_queue=vnet_test_setup_queue,
	.del_queue=vnet_test_del_queue,
	.notify_queue=vnet_test_notify_queue,
	.reset=vnet_test_reset,
	.read_config=vnet_test_read_config,
	.write_config=vnet_test_write_config,
};

static void*vnet_test_desc_buffer(vnet_test_queue*queue,uint16_t head,size_t*length){
	dma_addr_t dma;
	uintn_t cpu;
	if(unlikely(!queue||!queue->desc||head>=TEST_VNET_QUEUE_SIZE))return NULL;
	dma=virtio_le64_to_cpu(queue->desc[head].addr);
	cpu=mm_phys_to_virt((uintn_t)dma);
	if(cpu==UINTN_MAX)return NULL;
	if(length)*length=virtio_le32_to_cpu(queue->desc[head].len);
	return (void*)cpu;
}

static uint16_t vnet_test_avail(vnet_test_queue*queue){
	uint16_t available=virtio_le16_to_cpu(queue->avail->idx);
	mem_barrier();
	return available;
}

static void vnet_test_publish_used(vnet_test_queue*queue,uint16_t used){
	/* Publish the entries before advancing the device-owned index. */
	cache_wb_data(queue->used,sizeof(*queue->used)+TEST_VNET_QUEUE_SIZE*sizeof(queue->used->ring[0]));
	mem_barrier();
	queue->used->idx=virtio_cpu_to_le16(used);
	cache_wb_data(&queue->used->idx,sizeof(queue->used->idx));
}

static void vnet_test_raise_irq(vnet_test_transport*test){
	/* A worker may consume the completion before this interrupt runs. */
	(void)virtio_interrupt_queues(&test->vdev);
}

static bool vnet_test_wait_avail(vnet_test_queue*queue,uint16_t available){
	selftest_wait_loop_state("virtio available ring reaches the expected index",
		"available=%u expected=%u",(unsigned)vnet_test_avail(queue),(unsigned)available){
		if(vnet_test_avail(queue)==available)
			return true;
		task_msleep(1);
	}
}

static bool vnet_test_wait_xmit(
	vnet_test_transport*test,const uint16_t before[TEST_VNET_QUEUE_PAIRS],
	uint16_t pair_count,vnet_test_queue**changed
){
	if(unlikely(!test||!before||!changed||!pair_count||pair_count>TEST_VNET_QUEUE_PAIRS))
		return false;
	*changed=NULL;
	/* Transmit submission may be deferred to the netdev worker. */
	selftest_wait_loop_state("virtio TX publishes exactly one request",
		"queue_pairs=%u changed_queue=none",(unsigned)pair_count){
		for(uint16_t i=0;i<pair_count;i++){
			vnet_test_queue*queue=&test->queue[i*2U+1U];
			uint16_t available=vnet_test_avail(queue);
			if(available==before[i])
				continue;
			if(*changed||available!=(uint16_t)(before[i]+1U)){
				*changed=NULL;
				return false;
			}
			*changed=queue;
		}
		if(*changed)
			return true;
		task_msleep(1);
	}
}

static int vnet_test_inject_rx(
	vnet_test_transport*test,vnet_test_queue*queue,
	const uint8_t destination[ETH_ALEN],const uint8_t source[ETH_ALEN],
	const void*payload,size_t length,uint16_t num_buffers,
	uint16_t hash_report,uint32_t hash
){
	vnet_test_hash_hdr*header;
	ethernet_header*ethernet;
	uint8_t*buffer;
	uint16_t available,head,index;
	size_t size,used;
	if(unlikely(!test||!queue||!destination||!source||(!payload&&length)))RET(EINVAL);
	available=vnet_test_avail(queue);
	index=queue->device_used_idx;
	if(index==available)RET(ENOSPC);
	head=virtio_le16_to_cpu(queue->avail->ring[index%TEST_VNET_QUEUE_SIZE]);
	buffer=vnet_test_desc_buffer(queue,head,&size);
	used=TEST_VNET_HDR_LEN+ETH_HLEN+length;
	if(unlikely(!buffer||size<used))RET(ENOSPC);
	memzero(buffer,used);
	header=(vnet_test_hash_hdr*)buffer;
	header->hdr.num_buffers=virtio_cpu_to_le16(num_buffers);
	header->hash_value_lo=virtio_cpu_to_le16((uint16_t)hash);
	header->hash_value_hi=virtio_cpu_to_le16((uint16_t)(hash>>16));
	header->hash_report=virtio_cpu_to_le16(hash_report);
	ethernet=(ethernet_header*)(buffer+TEST_VNET_HDR_LEN);
	memcpy(ethernet->destination,destination,ETH_ALEN);
	memcpy(ethernet->source,source,ETH_ALEN);
	ethernet->protocol=htons(TEST_PROTOCOL);
	if(length)memcpy(buffer+TEST_VNET_HDR_LEN+ETH_HLEN,payload,length);
	queue->used->ring[index%TEST_VNET_QUEUE_SIZE].id=virtio_cpu_to_le32(head);
	queue->used->ring[index%TEST_VNET_QUEUE_SIZE].len=virtio_cpu_to_le32((uint32_t)used);
	cache_wb_data(buffer,used);
	queue->device_used_idx++;
	vnet_test_publish_used(queue,queue->device_used_idx);
	vnet_test_raise_irq(test);
	return 0;
}

static uint16_t vnet_test_online_cpus(void){
	size_t count=0;
	for(size_t i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*processor=cpus_virt_map[i];
		if(processor&&__atomic_load_n(&processor->status,__ATOMIC_ACQUIRE)==CPU_RUNNING)count++;
	}
	if(!count)count=1;
	return (uint16_t)MIN(count,(size_t)TEST_VNET_QUEUE_PAIRS);
}

static bool vnet_test_complete_tx(vnet_test_queue*queue){
	uint16_t available;
	uint16_t head;
	selftest_wait_while(vnet_test_avail(queue)==queue->device_used_idx)
		task_msleep(1);
	available=vnet_test_avail(queue);
	if(queue->device_used_idx==available)return false;
	head=virtio_le16_to_cpu(queue->avail->ring[queue->device_used_idx%TEST_VNET_QUEUE_SIZE]);
	queue->used->ring[queue->device_used_idx%TEST_VNET_QUEUE_SIZE].id=virtio_cpu_to_le32(head);
	queue->used->ring[queue->device_used_idx%TEST_VNET_QUEUE_SIZE].len=0;
	queue->device_used_idx++;
	vnet_test_publish_used(queue,queue->device_used_idx);
	return true;
}

static uint16_t vnet_test_checksum(
	const uint8_t*packet,size_t length,uint32_t sum
){
	while(length>=2){
		sum+=((uint16_t)packet[0]<<8)|packet[1];
		packet+=2;
		length-=2;
	}
	if(length)sum+=(uint16_t)packet[0]<<8;
	while(sum>>16)sum=(sum&0xffffU)+(sum>>16);
	return (uint16_t)~sum;
}

static void vnet_test_write_be16(uint8_t*packet,uint16_t value){
	packet[0]=(uint8_t)(value>>8);
	packet[1]=(uint8_t)value;
}

static uint16_t vnet_test_read_be16(const uint8_t*packet){
	return (uint16_t)((uint16_t)packet[0]<<8|packet[1]);
}

static void vnet_test_make_ipv4_udp(uint8_t packet[48],bool fragment){
	memzero(packet,48);
	packet[0]=0x45;
	packet[2]=0;
	packet[3]=48;
	packet[6]=fragment?0x20:0;
	packet[8]=64;
	packet[9]=IPPROTO_UDP;
	packet[12]=10;
	packet[14]=2;
	packet[15]=15;
	packet[16]=10;
	packet[18]=2;
	packet[19]=2;
	packet[20]=0x12;
	packet[21]=0x34;
	packet[22]=0x56;
	packet[23]=0x78;
	packet[24]=0;
	packet[25]=28;
	for(size_t i=28;i<48;i++)packet[i]=(uint8_t)i;
	vnet_test_write_be16(packet+26,vnet_test_checksum(packet+20,28,0x183eU));
}

static void vnet_test_make_ipv4_udp_padded(uint8_t packet[46]){
	uint16_t adjustment;
	memzero(packet,46);
	packet[0]=0x45;
	packet[3]=30;
	packet[8]=64;
	packet[9]=IPPROTO_UDP;
	packet[12]=10;
	packet[14]=2;
	packet[15]=15;
	packet[16]=10;
	packet[18]=2;
	packet[19]=2;
	packet[20]=0x12;
	packet[21]=0x34;
	packet[22]=0x56;
	packet[23]=0x78;
	packet[25]=10;
	adjustment=vnet_test_checksum(packet+20,10,0x182cU);
	vnet_test_write_be16(packet+28,adjustment);
	vnet_test_write_be16(packet+26,UINT16_MAX);
}

static void vnet_test_make_ipv6_tcp(uint8_t packet[64]){
	memzero(packet,64);
	packet[0]=0x60;
	packet[4]=0;
	packet[5]=24;
	packet[6]=IPPROTO_TCP;
	packet[7]=64;
	packet[8]=0x20;
	packet[9]=0x01;
	packet[10]=0x0d;
	packet[11]=0xb8;
	packet[23]=1;
	packet[24]=0x20;
	packet[25]=0x01;
	packet[26]=0x0d;
	packet[27]=0xb8;
	packet[39]=2;
	packet[40]=0x12;
	packet[41]=0x34;
	packet[42]=0x56;
	packet[43]=0x78;
	packet[52]=0x50;
	packet[60]=0x56;
	packet[61]=0x4e;
	packet[62]=0x45;
	packet[63]=0x54;
	vnet_test_write_be16(packet+56,vnet_test_checksum(packet+40,24,0x5b93U));
}

static int vnet_test_checksum_xmit(
	vnet_test_transport*test,net_device*dev,const uint8_t destination[ETH_ALEN],
	uint16_t protocol,const uint8_t*packet,size_t length,uint16_t pair_count,
	bool offloaded,uint16_t checksum_start,uint16_t checksum_offset,
	uint16_t expected_seed
){
	uint16_t before[TEST_VNET_QUEUE_PAIRS];
	vnet_test_queue*changed=NULL;
	vnet_test_hdr*header;
	uint8_t*buffer;
	uint16_t head;
	size_t size;
	if(unlikely(!test||!dev||!destination||!packet||!pair_count||pair_count>TEST_VNET_QUEUE_PAIRS))RET(EINVAL);
	for(uint16_t i=0;i<pair_count;i++)
		before[i]=vnet_test_avail(&test->queue[i*2U+1U]);
	CHKRET(ethernet_xmit(dev,destination,protocol,packet,length));
	if(!vnet_test_wait_xmit(test,before,pair_count,&changed))
		RET(EIO);
	head=virtio_le16_to_cpu(
		changed->avail->ring[(vnet_test_avail(changed)-1U)%TEST_VNET_QUEUE_SIZE]
	);
	buffer=vnet_test_desc_buffer(changed,head,&size);
	if(!buffer||size!=TEST_VNET_HDR_LEN+ETH_HLEN+length)RET(EIO);
	header=(vnet_test_hdr*)buffer;
	if(offloaded){
		if(
			header->flags!=TEST_VNET_HDR_F_NEEDS_CSUM||header->gso_type!=0||
			virtio_le16_to_cpu(header->csum_start)!=checksum_start||
			virtio_le16_to_cpu(header->csum_offset)!=checksum_offset||
			buffer[TEST_VNET_HDR_LEN+checksum_start+checksum_offset]!=(uint8_t)(expected_seed>>8)||
			buffer[TEST_VNET_HDR_LEN+checksum_start+checksum_offset+1U]!=(uint8_t)expected_seed
		)RET(EIO);
	}else{
		uint8_t zero[TEST_VNET_HDR_LEN]={0};
		if(memcmp(header,zero,sizeof(zero)))RET(EIO);
	}
	if(!vnet_test_complete_tx(changed))
		RET(EIO);
	vnet_test_raise_irq(test);
	return 0;
}

static uint16_t vnet_test_make_gso_frame(
	uint8_t frame[TEST_GSO_FRAME_LENGTH],
	const uint8_t destination[ETH_ALEN],const uint8_t source[ETH_ALEN]
){
	uint8_t pseudo[12];
	uint16_t seed;
	memzero(frame,TEST_GSO_FRAME_LENGTH);
	memcpy(frame,destination,ETH_ALEN);
	memcpy(frame+ETH_ALEN,source,ETH_ALEN);
	vnet_test_write_be16(frame+12,ETH_P_IP);
	frame[ETH_HLEN]=0x45;
	vnet_test_write_be16(
		frame+ETH_HLEN+2,TEST_GSO_FRAME_LENGTH-ETH_HLEN
	);
	frame[ETH_HLEN+8]=64;
	frame[ETH_HLEN+9]=IPPROTO_TCP;
	frame[ETH_HLEN+12]=10;
	frame[ETH_HLEN+14]=2;
	frame[ETH_HLEN+15]=15;
	frame[ETH_HLEN+16]=10;
	frame[ETH_HLEN+18]=2;
	frame[ETH_HLEN+19]=2;
	vnet_test_write_be16(
		frame+ETH_HLEN+10,vnet_test_checksum(frame+ETH_HLEN,20,0)
	);
	frame[TEST_GSO_TCP_OFFSET]=0x12;
	frame[TEST_GSO_TCP_OFFSET+1]=0x34;
	frame[TEST_GSO_TCP_OFFSET+2]=0x56;
	frame[TEST_GSO_TCP_OFFSET+3]=0x78;
	frame[TEST_GSO_TCP_OFFSET+12]=0x50;
	frame[TEST_GSO_TCP_OFFSET+13]=TH_ACK|TH_PUSH|TH_CWR;
	for(size_t i=0;i<TEST_GSO_PAYLOAD_SIZE;i++)
		frame[TEST_GSO_HEADER_LENGTH+i]=(uint8_t)i;
	memcpy(pseudo,frame+ETH_HLEN+12,8);
	pseudo[8]=0;
	pseudo[9]=IPPROTO_TCP;
	vnet_test_write_be16(
		pseudo+10,TEST_GSO_FRAME_LENGTH-TEST_GSO_TCP_OFFSET
	);
	seed=(uint16_t)~vnet_test_checksum(pseudo,sizeof(pseudo),0);
	vnet_test_write_be16(frame+TEST_GSO_TCP_OFFSET+16,seed);
	return seed;
}

static uint16_t vnet_test_make_uso_frame(
	uint8_t frame[TEST_USO_FRAME_LENGTH],
	const uint8_t destination[ETH_ALEN],const uint8_t source[ETH_ALEN]
){
	uint8_t pseudo[12];
	uint16_t seed;
	memzero(frame,TEST_USO_FRAME_LENGTH);
	memcpy(frame,destination,ETH_ALEN);
	memcpy(frame+ETH_ALEN,source,ETH_ALEN);
	vnet_test_write_be16(frame+12,ETH_P_IP);
	frame[ETH_HLEN]=0x45;
	vnet_test_write_be16(
		frame+ETH_HLEN+2,TEST_USO_FRAME_LENGTH-ETH_HLEN
	);
	frame[ETH_HLEN+8]=64;
	frame[ETH_HLEN+9]=IPPROTO_UDP;
	frame[ETH_HLEN+12]=10;
	frame[ETH_HLEN+14]=2;
	frame[ETH_HLEN+15]=15;
	frame[ETH_HLEN+16]=10;
	frame[ETH_HLEN+18]=2;
	frame[ETH_HLEN+19]=2;
	vnet_test_write_be16(
		frame+ETH_HLEN+10,vnet_test_checksum(frame+ETH_HLEN,20,0)
	);
	vnet_test_write_be16(frame+TEST_USO_UDP_OFFSET,0x1234);
	vnet_test_write_be16(frame+TEST_USO_UDP_OFFSET+2,0x5678);
	vnet_test_write_be16(
		frame+TEST_USO_UDP_OFFSET+4,
		TEST_USO_FRAME_LENGTH-TEST_USO_UDP_OFFSET
	);
	for(size_t i=0;i<TEST_GSO_PAYLOAD_SIZE;i++)
		frame[TEST_USO_HEADER_LENGTH+i]=(uint8_t)i;
	memcpy(pseudo,frame+ETH_HLEN+12,8);
	pseudo[8]=0;
	pseudo[9]=IPPROTO_UDP;
	vnet_test_write_be16(
		pseudo+10,TEST_USO_FRAME_LENGTH-TEST_USO_UDP_OFFSET
	);
	seed=(uint16_t)~vnet_test_checksum(pseudo,sizeof(pseudo),0);
	vnet_test_write_be16(frame+TEST_USO_UDP_OFFSET+6,seed);
	return seed;
}

static int vnet_test_offload_xmit(
	vnet_test_transport*test,net_device*dev,const uint8_t*frame,
	size_t frame_length,const net_packet_offload*offload,
	uint8_t expected_gso_type,uint16_t expected_seed,uint16_t pair_count
){
	uint16_t before[TEST_VNET_QUEUE_PAIRS];
	vnet_test_queue*changed=NULL;
	vnet_test_hdr*header;
	uint8_t*buffer;
	uint16_t head;
	size_t size;
	int r;
	if(
		unlikely(
			!test||!dev||!frame||!frame_length||!offload||!pair_count||
			pair_count>TEST_VNET_QUEUE_PAIRS
		)
	)RET(EINVAL);
	for(uint16_t i=0;i<pair_count;i++)
		before[i]=vnet_test_avail(&test->queue[i*2U+1U]);
	r=netdev_xmit_offload(dev,frame,frame_length,offload);
	if(r)return r;
	if(!vnet_test_wait_xmit(test,before,pair_count,&changed))
		RET(EIO);
	head=virtio_le16_to_cpu(
		changed->avail->ring[(vnet_test_avail(changed)-1U)%TEST_VNET_QUEUE_SIZE]
	);
	buffer=vnet_test_desc_buffer(changed,head,&size);
	if(unlikely(!buffer||size!=TEST_VNET_HDR_LEN+frame_length))RET(EIO);
	header=(vnet_test_hdr*)buffer;
	if(
		header->flags!=TEST_VNET_HDR_F_NEEDS_CSUM||
		header->gso_type!=expected_gso_type||
		virtio_le16_to_cpu(header->hdr_len)!=offload->header_length||
		virtio_le16_to_cpu(header->gso_size)!=offload->gso_size||
		virtio_le16_to_cpu(header->csum_start)!=offload->checksum_start||
		virtio_le16_to_cpu(header->csum_offset)!=offload->checksum_offset||
		buffer[TEST_VNET_HDR_LEN+offload->checksum_start+offload->checksum_offset]!=(uint8_t)(expected_seed>>8)||
		buffer[TEST_VNET_HDR_LEN+offload->checksum_start+offload->checksum_offset+1U]!=(uint8_t)expected_seed
	)RET(EIO);
	if(!vnet_test_complete_tx(changed))
		RET(EIO);
	vnet_test_raise_irq(test);
	return 0;
}

static int vnet_test_gso_xmit(
	vnet_test_transport*test,net_device*dev,
	const uint8_t destination[ETH_ALEN],const uint8_t source[ETH_ALEN],
	uint16_t pair_count
){
	net_packet_offload offload={
		.checksum_state=NETDEV_CHECKSUM_PARTIAL,
		.gso_type=NETDEV_GSO_TCPV4,
		.checksum_start=TEST_GSO_TCP_OFFSET,
		.checksum_offset=16,
		.header_length=TEST_GSO_HEADER_LENGTH,
		.gso_size=1460,
		.ecn=true,
	};
	uint8_t*frame;
	uint16_t seed;
	int r;
	if(unlikely(!destination||!source))RET(EINVAL);
	if(unlikely(!(frame=zalloc(TEST_GSO_FRAME_LENGTH))))RET(ENOMEM);
	seed=vnet_test_make_gso_frame(frame,destination,source);
	{
		net_packet_offload invalid=offload;
		invalid.gso_size=TEST_GSO_PAYLOAD_SIZE;
		if(netdev_xmit_offload(dev,frame,TEST_GSO_FRAME_LENGTH,&invalid)!=EINVAL){
			free(frame);
			RET(EIO);
		}
		invalid=offload;
		invalid.checksum_offset=offsetof(struct udphdr,check);
		if(netdev_xmit_offload(dev,frame,TEST_GSO_FRAME_LENGTH,&invalid)!=EINVAL){
			free(frame);
			RET(EIO);
		}
	}
	r=vnet_test_offload_xmit(
		test,dev,frame,TEST_GSO_FRAME_LENGTH,&offload,
		TEST_VNET_HDR_GSO_TCPV4|TEST_VNET_HDR_GSO_ECN,seed,pair_count
	);
	free(frame);
	return r;
}

static int vnet_test_uso_xmit(
	vnet_test_transport*test,net_device*dev,
	const uint8_t destination[ETH_ALEN],const uint8_t source[ETH_ALEN],
	uint16_t pair_count
){
	net_packet_offload offload={
		.checksum_state=NETDEV_CHECKSUM_PARTIAL,
		.gso_type=NETDEV_GSO_UDPV4,
		.checksum_start=TEST_USO_UDP_OFFSET,
		.checksum_offset=offsetof(struct udphdr,check),
		.header_length=TEST_USO_HEADER_LENGTH,
		.gso_size=1460,
	};
	uint8_t*frame;
	uint16_t seed;
	int r;
	if(unlikely(!destination||!source))RET(EINVAL);
	if(unlikely(!(frame=zalloc(TEST_USO_FRAME_LENGTH))))RET(ENOMEM);
	seed=vnet_test_make_uso_frame(frame,destination,source);
	r=vnet_test_offload_xmit(
		test,dev,frame,TEST_USO_FRAME_LENGTH,&offload,
		TEST_VNET_HDR_GSO_UDP_L4,seed,pair_count
	);
	free(frame);
	return r;
}

static int vnet_test_inject_gso_frame(
	vnet_test_transport*test,vnet_test_queue*queue,const uint8_t*frame,
	size_t frame_length,uint8_t gso_type,uint16_t header_length,
	uint16_t checksum_start,uint16_t checksum_offset,uint16_t hash_report
){
	vnet_test_hash_hdr*hash_header;
	vnet_test_hdr*header;
	uint8_t*first,*second;
	uint16_t available,index,first_head,second_head;
	size_t first_size=0,second_size=0,first_length,second_length;
	if(unlikely(!test||!queue||!frame||!frame_length))RET(EINVAL);
	available=vnet_test_avail(queue);
	index=queue->device_used_idx;
	if((uint16_t)(available-index)<2U)RET(ENOSPC);
	first_head=virtio_le16_to_cpu(
		queue->avail->ring[index%TEST_VNET_QUEUE_SIZE]
	);
	second_head=virtio_le16_to_cpu(
		queue->avail->ring[(index+1U)%TEST_VNET_QUEUE_SIZE]
	);
	first=vnet_test_desc_buffer(queue,first_head,&first_size);
	second=vnet_test_desc_buffer(queue,second_head,&second_size);
	if(unlikely(!first||!second||first_size<=TEST_VNET_HDR_LEN))RET(ENOSPC);
	first_length=MIN(frame_length,first_size-TEST_VNET_HDR_LEN);
	second_length=frame_length-first_length;
	if(unlikely(!second_length||second_length>second_size))RET(ENOSPC);
	memzero(first,TEST_VNET_HDR_LEN);
	hash_header=(vnet_test_hash_hdr*)first;
	header=&hash_header->hdr;
	header->flags=TEST_VNET_HDR_F_NEEDS_CSUM;
	header->gso_type=gso_type;
	header->hdr_len=virtio_cpu_to_le16(header_length);
	header->gso_size=virtio_cpu_to_le16(1460);
	header->csum_start=virtio_cpu_to_le16(checksum_start);
	header->csum_offset=virtio_cpu_to_le16(checksum_offset);
	header->num_buffers=virtio_cpu_to_le16(2);
	hash_header->hash_report=virtio_cpu_to_le16(hash_report);
	memcpy(first+TEST_VNET_HDR_LEN,frame,first_length);
	memcpy(second,frame+first_length,second_length);
	queue->used->ring[index%TEST_VNET_QUEUE_SIZE].id=
		virtio_cpu_to_le32(first_head);
	queue->used->ring[index%TEST_VNET_QUEUE_SIZE].len=
		virtio_cpu_to_le32((uint32_t)(TEST_VNET_HDR_LEN+first_length));
	queue->used->ring[(index+1U)%TEST_VNET_QUEUE_SIZE].id=
		virtio_cpu_to_le32(second_head);
	queue->used->ring[(index+1U)%TEST_VNET_QUEUE_SIZE].len=
		virtio_cpu_to_le32((uint32_t)second_length);
	queue->device_used_idx=(uint16_t)(index+2U);
	cache_wb_data(first,TEST_VNET_HDR_LEN+first_length);
	cache_wb_data(second,second_length);
	vnet_test_publish_used(queue,queue->device_used_idx);
	vnet_test_raise_irq(test);
	return 0;
}

static int vnet_test_inject_gso_rx(
	vnet_test_transport*test,vnet_test_queue*queue,
	const uint8_t destination[ETH_ALEN],const uint8_t source[ETH_ALEN]
){
	uint8_t*frame;
	int r;
	if(unlikely(!(frame=zalloc(TEST_GSO_FRAME_LENGTH))))RET(ENOMEM);
	(void)vnet_test_make_gso_frame(frame,destination,source);
	r=vnet_test_inject_gso_frame(
		test,queue,frame,TEST_GSO_FRAME_LENGTH,
		TEST_VNET_HDR_GSO_TCPV4|TEST_VNET_HDR_GSO_ECN,
		TEST_GSO_HEADER_LENGTH,TEST_GSO_TCP_OFFSET,16,
		TEST_HASH_REPORT_TCPV4
	);
	free(frame);
	return r;
}

static int vnet_test_inject_uso_rx(
	vnet_test_transport*test,vnet_test_queue*queue,
	const uint8_t destination[ETH_ALEN],const uint8_t source[ETH_ALEN]
){
	uint8_t*frame;
	int r;
	if(unlikely(!(frame=zalloc(TEST_USO_FRAME_LENGTH))))RET(ENOMEM);
	(void)vnet_test_make_uso_frame(frame,destination,source);
	r=vnet_test_inject_gso_frame(
		test,queue,frame,TEST_USO_FRAME_LENGTH,TEST_VNET_HDR_GSO_UDP_L4,
		TEST_USO_HEADER_LENGTH,TEST_USO_UDP_OFFSET,
		offsetof(struct udphdr,check),TEST_HASH_REPORT_UDPV4
	);
	free(frame);
	return r;
}

static int vnet_test_receive_gso(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	const net_packet_info*info,void*private
){
	vnet_test_gso_rx*rx=private;
	const uint8_t*ip=packet;
	uint8_t pseudo[12];
	uint16_t pseudo_sum,transport_length;
	unsigned index=rx->packets;
	(void)dev;
	if(
		protocol!=ETH_P_IP||index>=ARRAY_SIZE(rx->sequence)||length<28U||
		ip[0]!=0x45||ip[9]!=rx->protocol||
		vnet_test_checksum(ip,20,0)!=0||
		vnet_test_read_be16(ip+2)!=length
	)rx->failed=true;
	else{
		transport_length=(uint16_t)(length-20U);
		memcpy(pseudo,ip+12,8);
		pseudo[8]=0;
		pseudo[9]=rx->protocol;
		vnet_test_write_be16(pseudo+10,transport_length);
		pseudo_sum=(uint16_t)~vnet_test_checksum(pseudo,sizeof(pseudo),0);
		if(
			vnet_test_checksum(ip+20,transport_length,pseudo_sum)!=0||
			!info||info->offload.checksum_state!=NETDEV_CHECKSUM_VALIDATED||
			info->offload.gso_type!=NETDEV_GSO_NONE||
			info->hash_type!=NET_PACKET_HASH_L4
		)rx->failed=true;
		if(rx->protocol==IPPROTO_TCP){
			if(length<40U)rx->failed=true;
			else{
				rx->sequence[index]=(uint32_t)ip[24]<<24|(uint32_t)ip[25]<<16|
					(uint32_t)ip[26]<<8|ip[27];
				rx->flags[index]=ip[33];
			}
		}else if(
			vnet_test_read_be16(ip+24)!=transport_length||
			transport_length<=sizeof(struct udphdr)
		)rx->failed=true;
		else rx->first_payload[index]=ip[20U+sizeof(struct udphdr)];
		rx->length[index]=length;
	}
	rx->packets++;
	if(rx->packets>=ARRAY_SIZE(rx->sequence))complete(&rx->done);
	return 0;
}

static int vnet_test_receive(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	const net_packet_info*info,void*private
){
	vnet_test_rx*rx=private;
	(void)dev;
	if(protocol!=TEST_PROTOCOL)RET(EPROTO);
	rx->packets++;
	rx->length=MIN(length,sizeof(rx->payload));
	memcpy(rx->payload,packet,rx->length);
	rx->hash=info?info->hash:0;
	rx->hash_type=info?info->hash_type:NET_PACKET_HASH_NONE;
	complete(&rx->done);
	return 0;
}

static net_device*vnet_test_find_netdev(const uint8_t mac[ETH_ALEN]){
	char name[NETDEV_NAME_LEN];
	net_device_info info;
	net_device*dev;
	for(unsigned i=0;i<64;i++){
		snprintf(name,sizeof(name),"eth%u",i);
		if(!(dev=netdev_get_by_name(name)))continue;
		if(netdev_get_info(dev,&info)==0&&info.addr_len==ETH_ALEN&&!memcmp(info.dev_addr,mac,ETH_ALEN))return dev;
		netdev_put(dev);
	}
	return NULL;
}

static bool vnet_test_wait_running(net_device*dev,bool running){
	net_device_info info;
	selftest_wait_loop_state("virtio network running flag matches","expected_running=%u matches=0",(unsigned)running){
		if(
			netdev_get_info(dev,&info)==0&&
			((info.flags&NETDEV_F_RUNNING)!=0)==running
		)return true;
		task_msleep(1);
	}
}

static bool vnet_test_wait_settings(
	net_device*dev,uint32_t speed,uint8_t duplex
){
	net_device_info info;
	selftest_wait_loop_state("virtio network speed and duplex match",
		"expected_speed=%u expected_duplex=%u matches=0",speed,(unsigned)duplex){
		if(
			netdev_get_info(dev,&info)==0&&
			info.speed==speed&&info.duplex==duplex
		)return true;
		task_msleep(1);
	}
}

static bool vnet_test_wait_rx_errors(net_device*dev,uint64_t errors){
	net_device_info info;
	selftest_wait_loop_state("virtio RX error count matches","expected_errors=%llu matches=0",(unsigned long long)errors){
		if(netdev_get_info(dev,&info)==0&&info.stats.rx_errors==errors)
			return true;
		task_msleep(1);
	}
}

int virtio_net_selftest(void){
	static const uint8_t mac[ETH_ALEN]={
		0x02,0x00,0x00,0x00,0x00,0x42,
	};
	static const uint8_t changed_mac[ETH_ALEN]={
		0x02,0x00,0x00,0x00,0x00,0x44,
	};
	static const uint8_t rejected_mac[ETH_ALEN]={
		0x02,0x00,0x00,0x00,0x00,0x45,
	};
	static const uint8_t broadcast[ETH_ALEN]={
		0xff,0xff,0xff,0xff,0xff,0xff,
	};
	static const uint8_t alternate[ETH_ALEN]={
		0xff,0xff,0xff,0xff,0xff,0xfe,
	};
	static const uint8_t peer_mac[ETH_ALEN]={
		0x02,0x00,0x00,0x00,0x00,0x43,
	};
	static const uint8_t payload[]={
		0x97,0x53,0x56,0x78,
	};
	static const uint8_t partial_payload[]={
		0x12,0x34,0x56,0x78,
	};
	const uint32_t address=htonl(0x0a00020f);
	const uint32_t peer=htonl(0x0a000202);
	vnet_test_transport*test;
	vnet_test_transport*hash_only;
	vnet_test_transport*generated_mac;
	vnet_test_transport*invalid;
	vnet_test_transport*invalid_mtu;
	vnet_test_rx received={0};
	vnet_test_gso_rx gso_received={.protocol=IPPROTO_TCP};
	net_packet_handler handler={
		.protocol=TEST_PROTOCOL,
		.receive=vnet_test_receive,
		.private=&received,
	};
	net_packet_handler gso_handler={
		.protocol=ETH_P_IP,
		.receive=vnet_test_receive_gso,
		.private=&gso_received,
	};
	net_device*dev=NULL;
	net_device_info info;
	virtio_queue*rxq;
	virtio_queue*ctrlq;
	vnet_test_queue*rx;
	vnet_test_queue*tx=NULL;
	vnet_test_queue*second_tx;
	vnet_test_queue*ctrl=NULL;
	uint8_t*buffer;
	uint16_t head;
	uint16_t queue_pairs=vnet_test_online_cpus();
	uint16_t tx_before[TEST_VNET_QUEUE_PAIRS]={0};
	uint16_t tx_base[TEST_VNET_QUEUE_PAIRS]={0};
	uint8_t ipv4_udp[48],ipv4_padded[46],ipv4_fragment[48],ipv4_invalid[48],ipv6_tcp[64];
	size_t size;
	char name[NETDEV_NAME_LEN]={0};
	int failed=0;
	int r;
	#define check(condition) do{ \
		if(!(condition)){ \
			failed++; \
			log_error("FAIL: %s",#condition); \
		} \
	}while(0)

	test=calloc(1,sizeof(*test));
	hash_only=calloc(1,sizeof(*hash_only));
	generated_mac=calloc(1,sizeof(*generated_mac));
	invalid=calloc(1,sizeof(*invalid));
	invalid_mtu=calloc(1,sizeof(*invalid_mtu));
	if(unlikely(!test||!hash_only||!generated_mac||!invalid||!invalid_mtu)){
		free(test);
		free(hash_only);
		free(generated_mac);
		free(invalid);
		free(invalid_mtu);
		log_error("FAIL: allocate VirtIO net self-test transports");
		return ENOMEM;
	}
	ctrl=&test->queue[TEST_VNET_CTRL_QUEUE];
	vnet_test_make_ipv4_udp(ipv4_udp,false);
	vnet_test_make_ipv4_udp_padded(ipv4_padded);
	vnet_test_make_ipv4_udp(ipv4_fragment,true);
	memcpy(ipv4_invalid,ipv4_udp,sizeof(ipv4_invalid));
	ipv4_invalid[47]^=1U;
	vnet_test_make_ipv6_tcp(ipv6_tcp);
	test->ctrl_queue_index=TEST_VNET_CTRL_QUEUE;
	hash_only->ctrl_queue_index=2;
	generated_mac->ctrl_queue_index=2;
	invalid->ctrl_queue_index=TEST_VNET_CTRL_QUEUE;
	invalid_mtu->ctrl_queue_index=TEST_VNET_CTRL_QUEUE;
	test->features=BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_CSUM)|
		BIT(TEST_VIRTIO_NET_F_GUEST_CSUM)|BIT(TEST_VIRTIO_NET_F_CTRL_GUEST_OFFLOADS)|
		BIT(TEST_VIRTIO_NET_F_MAC)|
		BIT(TEST_VIRTIO_NET_F_GUEST_TSO4)|BIT(TEST_VIRTIO_NET_F_GUEST_TSO6)|
		BIT(TEST_VIRTIO_NET_F_GUEST_ECN)|
		BIT(TEST_VIRTIO_NET_F_HOST_TSO4)|BIT(TEST_VIRTIO_NET_F_HOST_TSO6)|
		BIT(TEST_VIRTIO_NET_F_HOST_ECN)|BIT(TEST_VIRTIO_NET_F_HOST_USO)|
		BIT(TEST_VIRTIO_NET_F_MTU)|BIT(TEST_VIRTIO_NET_F_MRG_RXBUF)|BIT(TEST_VIRTIO_NET_F_STATUS)|
		BIT(TEST_VIRTIO_NET_F_CTRL_VQ)|BIT(TEST_VIRTIO_NET_F_CTRL_RX)|BIT(TEST_VIRTIO_NET_F_CTRL_VLAN)|
		BIT(TEST_VIRTIO_NET_F_GUEST_ANNOUNCE)|BIT(TEST_VIRTIO_NET_F_MQ)|
		BIT(TEST_VIRTIO_NET_F_CTRL_MAC_ADDR)|BIT(TEST_VIRTIO_NET_F_HASH_REPORT)|
		BIT(TEST_VIRTIO_NET_F_GUEST_USO4)|BIT(TEST_VIRTIO_NET_F_GUEST_USO6)|
		BIT(TEST_VIRTIO_NET_F_GUEST_HDRLEN)|
		BIT(TEST_VIRTIO_NET_F_RSS)|BIT(TEST_VIRTIO_NET_F_SPEED_DUPLEX);
	completion_init(&received.done,"virtio-net-test-rx");
	completion_init(&gso_received.done,"virtio-net-test-gso-rx");
	memcpy(test->config,mac,sizeof(mac));
	memcpy(test->device_mac,mac,sizeof(mac));
	test->config[6]=1;
	test->config[8]=TEST_VNET_QUEUE_PAIRS;
	test->config[10]=(uint8_t)(ETH_DATA_LEN&0xff);
	test->config[11]=(uint8_t)(ETH_DATA_LEN>>8);
	vnet_test_store_le32(test->config+12,10000);
	test->config[16]=NETDEV_DUPLEX_FULL;
	test->config[17]=TEST_RSS_KEY_SIZE;
	test->config[18]=TEST_RSS_TABLE_SIZE;
	test->config[20]=TEST_RSS_HASH_TYPES;
	test->vdev.ops=&vnet_test_ops;
	test->vdev.device_id=TEST_VIRTIO_ID_NET;
	test->vdev.vendor_id=0x554d4551;
	r=virtio_register_device(&test->vdev);
	check(r==0);
	if(r)goto done;
	check((test->driver_features&(
		BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_CSUM)|BIT(TEST_VIRTIO_NET_F_GUEST_CSUM)|
		BIT(TEST_VIRTIO_NET_F_CTRL_GUEST_OFFLOADS)|
		BIT(TEST_VIRTIO_NET_F_GUEST_TSO4)|BIT(TEST_VIRTIO_NET_F_GUEST_TSO6)|
		BIT(TEST_VIRTIO_NET_F_GUEST_ECN)|
		BIT(TEST_VIRTIO_NET_F_HOST_TSO4)|BIT(TEST_VIRTIO_NET_F_HOST_TSO6)|
		BIT(TEST_VIRTIO_NET_F_HOST_ECN)|BIT(TEST_VIRTIO_NET_F_HOST_USO)|
		BIT(TEST_VIRTIO_NET_F_MAC)|BIT(TEST_VIRTIO_NET_F_MTU)|
		BIT(TEST_VIRTIO_NET_F_MRG_RXBUF)|BIT(TEST_VIRTIO_NET_F_STATUS)|BIT(TEST_VIRTIO_NET_F_CTRL_VQ)|
		BIT(TEST_VIRTIO_NET_F_CTRL_RX)|BIT(TEST_VIRTIO_NET_F_CTRL_VLAN)|
		BIT(TEST_VIRTIO_NET_F_GUEST_ANNOUNCE)|
		BIT(TEST_VIRTIO_NET_F_MQ)|BIT(TEST_VIRTIO_NET_F_CTRL_MAC_ADDR)|
		BIT(TEST_VIRTIO_NET_F_HASH_REPORT)|
		BIT(TEST_VIRTIO_NET_F_GUEST_USO4)|BIT(TEST_VIRTIO_NET_F_GUEST_USO6)|
		BIT(TEST_VIRTIO_NET_F_GUEST_HDRLEN)|
		BIT(TEST_VIRTIO_NET_F_RSS)|
		BIT(TEST_VIRTIO_NET_F_SPEED_DUPLEX)))==
		(BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_CSUM)|BIT(TEST_VIRTIO_NET_F_GUEST_CSUM)|
		BIT(TEST_VIRTIO_NET_F_CTRL_GUEST_OFFLOADS)|
		BIT(TEST_VIRTIO_NET_F_GUEST_TSO4)|BIT(TEST_VIRTIO_NET_F_GUEST_TSO6)|
		BIT(TEST_VIRTIO_NET_F_GUEST_ECN)|
		BIT(TEST_VIRTIO_NET_F_HOST_TSO4)|BIT(TEST_VIRTIO_NET_F_HOST_TSO6)|
		BIT(TEST_VIRTIO_NET_F_HOST_ECN)|BIT(TEST_VIRTIO_NET_F_HOST_USO)|
		BIT(TEST_VIRTIO_NET_F_MAC)|
		BIT(TEST_VIRTIO_NET_F_MTU)|BIT(TEST_VIRTIO_NET_F_MRG_RXBUF)|BIT(TEST_VIRTIO_NET_F_STATUS)|
		BIT(TEST_VIRTIO_NET_F_CTRL_VQ)|BIT(TEST_VIRTIO_NET_F_CTRL_RX)|BIT(TEST_VIRTIO_NET_F_CTRL_VLAN)|
		BIT(TEST_VIRTIO_NET_F_GUEST_ANNOUNCE)|BIT(TEST_VIRTIO_NET_F_MQ)|
		BIT(TEST_VIRTIO_NET_F_CTRL_MAC_ADDR)|BIT(TEST_VIRTIO_NET_F_HASH_REPORT)|
		BIT(TEST_VIRTIO_NET_F_GUEST_USO4)|BIT(TEST_VIRTIO_NET_F_GUEST_USO6)|
		BIT(TEST_VIRTIO_NET_F_GUEST_HDRLEN)|
		BIT(TEST_VIRTIO_NET_F_RSS)|BIT(TEST_VIRTIO_NET_F_SPEED_DUPLEX)));
	check((test->status&VIRTIO_STATUS_DRIVER_OK)!=0);
	for(uint16_t i=0;i<queue_pairs;i++)check(
		test->queue[i*2U].ready&&test->queue[i*2U+1U].ready&&
		vnet_test_avail(&test->queue[i*2U])==TEST_VNET_QUEUE_SIZE
	);
	for(uint16_t i=queue_pairs;i<TEST_VNET_QUEUE_PAIRS;i++)
		check(!test->queue[i*2U].ready&&!test->queue[i*2U+1U].ready);
	check(
		ctrl->ready&&test->device_queue_pairs==queue_pairs&&test->rss_configured&&
		test->device_rss_table_size==TEST_RSS_TABLE_SIZE&&test->device_rss_hash_types==TEST_RSS_HASH_TYPES&&
		test->device_rss_key_size==TEST_RSS_KEY_SIZE
	);
	rx=&test->queue[(queue_pairs-1U)*2U];
	dev=vnet_test_find_netdev(mac);
	check(dev!=NULL);
	if(!dev)goto unregister;
	check(
		netdev_get_info(dev,&info)==0&&info.type==ARPHRD_ETHER&&info.mtu==ETH_DATA_LEN&&info.addr_len==ETH_ALEN&&
		!memcmp(info.dev_addr,mac,ETH_ALEN)&&info.speed==10000&&
		info.duplex==NETDEV_DUPLEX_FULL&&
		info.features==(NETDEV_FEATURE_TX_CHECKSUM|NETDEV_FEATURE_TSO4|
			NETDEV_FEATURE_TSO6|NETDEV_FEATURE_TSO_ECN|NETDEV_FEATURE_USO|
			NETDEV_FEATURE_RX_CHECKSUM|NETDEV_FEATURE_GRO_HW)&&
		info.hw_features==(info.features&~NETDEV_FEATURE_RX_CHECKSUM)&&info.gso_max_size==UINT16_MAX&&
		info.gso_max_segments==NETDEV_GSO_SOFTWARE_MAX_SEGMENTS
	);
	{
		uint64_t enabled=info.features;
		unsigned commands=test->ctrl_commands;
		check(netdev_set_features(dev,enabled&~NETDEV_FEATURE_RX_CHECKSUM)==EOPNOTSUPP);
		check(test->ctrl_commands==commands);
		check(netdev_set_features(dev,enabled&~NETDEV_FEATURE_GRO_HW)==0);
		check(
			test->ctrl_commands==commands+1&&test->guest_offload_commands==1&&
			test->last_ctrl_class==TEST_CTRL_GUEST_OFFLOADS&&
			test->last_ctrl_command==TEST_CTRL_GUEST_OFFLOADS_SET&&
			test->last_ctrl_payload_length==sizeof(uint64_t)&&
			vnet_test_load_le64(test->last_ctrl_payload)==test->device_guest_offloads&&
			test->device_guest_offloads==(test->driver_features&TEST_GUEST_OFFLOAD_FEATURES&~TEST_GUEST_GRO_FEATURES)
		);
		check(netdev_get_info(dev,&info)==0&&info.features==(enabled&~NETDEV_FEATURE_GRO_HW));
		test->reject_once=true;
		test->reject_class=TEST_CTRL_GUEST_OFFLOADS;
		test->reject_command=TEST_CTRL_GUEST_OFFLOADS_SET;
		check(netdev_set_features(dev,enabled)==EIO);
		check(netdev_get_info(dev,&info)==0&&info.features==(enabled&~NETDEV_FEATURE_GRO_HW));
		check(netdev_set_features(dev,enabled)==0);
		check(
			test->ctrl_commands==commands+3&&test->guest_offload_commands==2&&
			test->device_guest_offloads==(test->driver_features&TEST_GUEST_OFFLOAD_FEATURES)&&
			netdev_get_info(dev,&info)==0&&info.features==enabled
		);
	}
	ctrlq=vnet_test_find_queue(&test->vdev,TEST_VNET_CTRL_QUEUE);
	check(ctrlq!=NULL&&ctrlq->callback!=NULL&&test->ctrl_interrupts!=0);
	check(netdev_set_address(dev,changed_mac,ETH_ALEN)==0);
	check(!memcmp(test->device_mac,changed_mac,ETH_ALEN));
	check(netdev_get_info(dev,&info)==0&&!memcmp(info.dev_addr,changed_mac,ETH_ALEN));
	test->reject_once=true;
	test->reject_class=TEST_CTRL_MAC;
	test->reject_command=TEST_CTRL_MAC_ADDR_SET;
	check(netdev_set_address(dev,rejected_mac,ETH_ALEN)==EIO);
	check(!memcmp(test->device_mac,changed_mac,ETH_ALEN));
	test->vdev.features&=~BIT(TEST_VIRTIO_NET_F_CTRL_MAC_ADDR);
	{
		unsigned commands=test->ctrl_commands;
		check(netdev_set_address(dev,rejected_mac,ETH_ALEN)==0);
		check(test->ctrl_commands==commands&&!memcmp(test->device_mac,changed_mac,ETH_ALEN));
		check(netdev_get_info(dev,&info)==0&&!memcmp(info.dev_addr,rejected_mac,ETH_ALEN));
		check(netdev_set_address(dev,changed_mac,ETH_ALEN)==0);
		check(test->ctrl_commands==commands&&!memcmp(test->device_mac,changed_mac,ETH_ALEN));
	}
	test->vdev.features|=BIT(TEST_VIRTIO_NET_F_CTRL_MAC_ADDR);
	check(netdev_get_info(dev,&info)==0&&!memcmp(info.dev_addr,changed_mac,ETH_ALEN));
	bool allmulti_owned=(info.flags&NETDEV_F_ALLMULTI)!=0;
	{
		unsigned commands=test->ctrl_commands;
		test->reject_once=true;
		test->reject_class=TEST_CTRL_RX;
		test->reject_command=TEST_CTRL_RX_ALLMULTI;
		/* Exercise driver rollback even when IPv6 holds ALLMULTI. */
		if(allmulti_owned)
			check(dev->ops->set_rx_mode(dev,NETDEV_F_PROMISC)==EIO);
		else
			check(netdev_set_flags(dev,NETDEV_F_PROMISC|NETDEV_F_ALLMULTI,
				NETDEV_F_PROMISC|NETDEV_F_ALLMULTI)==EIO);
		check(test->ctrl_commands==commands+3&&!test->device_promisc&&test->device_allmulti==allmulti_owned);
		check(netdev_get_info(dev,&info)==0&&!(info.flags&NETDEV_F_PROMISC)&&
			!!(info.flags&NETDEV_F_ALLMULTI)==allmulti_owned);
	}
	check(netdev_set_flags(dev,NETDEV_F_PROMISC|NETDEV_F_ALLMULTI,NETDEV_F_PROMISC|NETDEV_F_ALLMULTI)==0);
	check(test->device_promisc&&test->device_allmulti);
	{
		unsigned commands=test->ctrl_commands;
		test->vdev.features&=~BIT(TEST_VIRTIO_NET_F_CTRL_RX);
		check(netdev_set_flags(dev,0,NETDEV_F_PROMISC)==0);
		check(test->ctrl_commands==commands&&test->device_promisc&&test->device_allmulti);
		check(netdev_get_info(dev,&info)==0&&
			(info.flags&(NETDEV_F_PROMISC|NETDEV_F_ALLMULTI))==NETDEV_F_ALLMULTI);
	}
	test->vdev.features|=BIT(TEST_VIRTIO_NET_F_CTRL_RX);
	if(allmulti_owned)
		check(netdev_set_flags(dev,NETDEV_F_PROMISC,NETDEV_F_PROMISC)==0);
	check(netdev_set_flags(dev,0,NETDEV_F_PROMISC|NETDEV_F_ALLMULTI)==0);
	check(!test->device_promisc&&test->device_allmulti==allmulti_owned);
	check(netdev_vlan_rx_add_vid(dev,ETH_P_8021Q,42)==0);
	check(test->device_vlan_present&&test->device_vlan==42&&test->vlan_commands==1);
	test->reject_once=true;
	test->reject_class=TEST_CTRL_VLAN;
	test->reject_command=TEST_CTRL_VLAN_DEL;
	check(netdev_vlan_rx_kill_vid(dev,ETH_P_8021Q,42)==EIO);
	check(test->device_vlan_present&&test->vlan_commands==1);
	check(netdev_vlan_rx_add_vid(dev,ETH_P_IP,42)==EINVAL);
	check(netdev_vlan_rx_add_vid(dev,ETH_P_8021Q,0x1000)==EINVAL);
	check(netdev_vlan_rx_kill_vid(dev,ETH_P_8021Q,42)==0);
	check(!test->device_vlan_present&&test->vlan_commands==2);
	{
		unsigned commands=test->ctrl_commands;
		check(netdev_set_flags(dev,NETDEV_F_NOARP,NETDEV_F_NOARP)==0);
		check(test->ctrl_commands==commands);
	}
	check(vnet_test_wait_running(dev,true));
	vnet_test_store_le32(test->config+12,UINT32_MAX);
	test->config[16]=UINT8_MAX;
	check(virtio_interrupt_config(&test->vdev));
	check(vnet_test_wait_settings(dev,NETDEV_SPEED_UNKNOWN,NETDEV_DUPLEX_UNKNOWN));
	vnet_test_store_le32(test->config+12,2500);
	test->config[16]=NETDEV_DUPLEX_HALF;
	check(virtio_interrupt_config(&test->vdev));
	check(vnet_test_wait_settings(dev,2500,NETDEV_DUPLEX_HALF));
	test->config[6]=0;
	check(virtio_interrupt_config(&test->vdev));
	check(vnet_test_wait_running(dev,false));
	check(netdev_tx_wait(dev,1)==ETIMEDOUT);
	test->config[6]=TEST_VNET_STATUS_LINK_UP;
	check(virtio_interrupt_config(&test->vdev));
	check(vnet_test_wait_running(dev,true));
	check(netdev_tx_wait(dev,1)==0);
	{
		unsigned commands=test->ctrl_commands;
		test->config[6]=TEST_VNET_STATUS_LINK_UP|TEST_VNET_STATUS_ANNOUNCE;
		check(virtio_interrupt_config(&test->vdev));
		selftest_wait_while(!__atomic_load_n(&test->announce_acks,__ATOMIC_ACQUIRE))task_msleep(1);
		check(
			__atomic_load_n(&test->announce_acks,__ATOMIC_ACQUIRE)==1&&
			test->ctrl_commands==commands+1&&
			test->last_ctrl_class==TEST_CTRL_ANNOUNCE&&
			test->last_ctrl_command==TEST_CTRL_ANNOUNCE_ACK&&
			test->last_ctrl_payload_length==0&&
			!(test->config[6]&TEST_VNET_STATUS_ANNOUNCE)
		);
	}
	check(ipv4_address_set(dev,address,htonl(0xffffff00U),0)==0);
	check(ipv4_arp_set(dev,peer,peer_mac,ATF_PERM)==0);
	strlcpy(name,dev->name,sizeof(name));
	check(net_packet_handler_register(&handler)==0);
	check(net_packet_handler_register(&gso_handler)==0);

	rxq=vnet_test_find_queue(&test->vdev,(uint16_t)((queue_pairs-1U)*2U));
	check(rxq!=NULL);
	if(!rxq)goto handler_done;
	head=virtio_le16_to_cpu(rx->avail->ring[0]);
	buffer=vnet_test_desc_buffer(rx,head,&size);
	check(buffer!=NULL&&size>=TEST_VNET_HDR_LEN+ETH_HLEN+sizeof(payload));
	if(buffer&&size>=TEST_VNET_HDR_LEN+ETH_HLEN+sizeof(payload)){
		uint16_t second_head=virtio_le16_to_cpu(rx->avail->ring[1]);
		size_t second_size;
		uint8_t*second=vnet_test_desc_buffer(rx,second_head,&second_size);
		vnet_test_hash_hdr*hash_header=(void*)buffer;
		vnet_test_hdr*header=&hash_header->hdr;
		ethernet_header*ethernet=(void*)(buffer+TEST_VNET_HDR_LEN);
		check(second!=NULL&&second_size>=sizeof(payload)/2U);
		memzero(buffer,TEST_VNET_HDR_LEN+ETH_HLEN+sizeof(payload)/2U);
		memcpy(ethernet->destination,changed_mac,ETH_ALEN);
		memcpy(ethernet->source,peer_mac,ETH_ALEN);
		ethernet->protocol=htons(TEST_PROTOCOL);
		header->flags=TEST_VNET_HDR_F_NEEDS_CSUM;
		header->csum_start=virtio_cpu_to_le16(ETH_HLEN);
		header->csum_offset=0;
		header->num_buffers=virtio_cpu_to_le16(2);
		hash_header->hash_value_lo=virtio_cpu_to_le16(0x5678);
		hash_header->hash_value_hi=virtio_cpu_to_le16(0x1234);
		hash_header->hash_report=virtio_cpu_to_le16(TEST_HASH_REPORT_TCPV4);
		memcpy(buffer+TEST_VNET_HDR_LEN+ETH_HLEN,partial_payload,sizeof(partial_payload)/2U);
		if(second)memcpy(second,partial_payload+sizeof(partial_payload)/2U,sizeof(partial_payload)/2U);
		rx->used->ring[0].id=virtio_cpu_to_le32(head);
		rx->used->ring[0].len=virtio_cpu_to_le32(
			TEST_VNET_HDR_LEN+ETH_HLEN+sizeof(payload)/2U);
		rx->device_used_idx=1;
		cache_wb_data(buffer,TEST_VNET_HDR_LEN+ETH_HLEN+sizeof(payload)/2U);
		if(second)cache_wb_data(second,sizeof(payload)/2U);
		vnet_test_publish_used(rx,1);
		vnet_test_raise_irq(test);
		task_msleep(20);
		check(received.packets==0&&vnet_test_avail(rx)==TEST_VNET_QUEUE_SIZE);
		rx->used->ring[1].id=virtio_cpu_to_le32(second_head);
		rx->used->ring[1].len=virtio_cpu_to_le32(sizeof(payload)/2U);
		rx->device_used_idx=2;
		vnet_test_publish_used(rx,2);
		vnet_test_raise_irq(test);
		check(selftest_wait_completion(&received.done)==0);
		check(
			received.packets==1&&received.length==sizeof(payload)&&
			!memcmp(received.payload,payload,sizeof(payload))&&
			received.hash==0x12345678U&&received.hash_type==NET_PACKET_HASH_L4
		);
		selftest_wait_while(vnet_test_avail(rx)<TEST_VNET_QUEUE_SIZE+2U)
			task_msleep(1);
		check(vnet_test_avail(rx)==TEST_VNET_QUEUE_SIZE+2U);
	}
	check(vnet_test_inject_gso_rx(test,rx,changed_mac,peer_mac)==0);
	check(selftest_wait_completion(&gso_received.done)==0);
	check(
		gso_received.packets==2&&!gso_received.failed&&
		gso_received.length[0]==1500U&&gso_received.length[1]==580U&&
		gso_received.sequence[0]==0&&gso_received.sequence[1]==1460U&&
		gso_received.flags[0]==(TH_ACK|TH_CWR)&&
		gso_received.flags[1]==(TH_ACK|TH_PUSH)
	);
	completion_reinit(&gso_received.done);
	gso_received.protocol=IPPROTO_UDP;
	gso_received.packets=0;
	gso_received.failed=false;
	check(vnet_test_inject_uso_rx(test,rx,changed_mac,peer_mac)==0);
	check(selftest_wait_completion(&gso_received.done)==0);
	check(
		gso_received.packets==2&&!gso_received.failed&&
		gso_received.length[0]==1488U&&gso_received.length[1]==568U&&
		gso_received.first_payload[0]==0&&
		gso_received.first_payload[1]==(uint8_t)1460U
	);
	check(vnet_test_inject_rx(
		test,rx,changed_mac,peer_mac,payload,sizeof(payload),
		1,TEST_HASH_REPORT_IPV4,0x89abcdefU
	)==0);
	check(selftest_wait_completion(&received.done)==0);
	check(received.packets==2&&received.hash==0x89abcdefU&&received.hash_type==NET_PACKET_HASH_L3);
	check(vnet_test_inject_rx(
		test,rx,changed_mac,peer_mac,payload,sizeof(payload),
		1,TEST_HASH_REPORT_NONE,0x76543210U
	)==0);
	check(selftest_wait_completion(&received.done)==0);
	check(received.packets==3&&received.hash==0&&received.hash_type==NET_PACKET_HASH_NONE);
	check(vnet_test_inject_rx(
		test,rx,changed_mac,peer_mac,payload,sizeof(payload),
		1,UINT16_MAX,0xfedcba98U
	)==0);
	check(selftest_wait_completion(&received.done)==0);
	check(received.packets==4&&received.hash==0&&received.hash_type==NET_PACKET_HASH_NONE);
	check(vnet_test_inject_rx(
		test,rx,changed_mac,peer_mac,payload,sizeof(payload),
		0,TEST_HASH_REPORT_NONE,0
	)==0);
	check(vnet_test_wait_rx_errors(dev,1));
	check(received.packets==4);

	for(uint16_t i=0;i<queue_pairs;i++)
		tx_before[i]=vnet_test_avail(&test->queue[i*2U+1U]);
	check(ethernet_xmit(dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload))==0);
	check(vnet_test_wait_xmit(test,tx_before,queue_pairs,&tx));
	if(!tx)goto handler_done;
	second_tx=queue_pairs>1?(tx==&test->queue[1]?&test->queue[3]:&test->queue[1]):tx;
	head=virtio_le16_to_cpu(tx->avail->ring[(vnet_test_avail(tx)-1U)%TEST_VNET_QUEUE_SIZE]);
	buffer=vnet_test_desc_buffer(tx,head,&size);
	check(buffer!=NULL&&size==TEST_VNET_HDR_LEN+ETH_ZLEN);
	if(buffer&&size==TEST_VNET_HDR_LEN+ETH_ZLEN){
		uint8_t zero[TEST_VNET_HDR_LEN]={0};
		ethernet_header*ethernet=(void*)(buffer+TEST_VNET_HDR_LEN);
		check(!memcmp(buffer,zero,sizeof(zero))&&!memcmp(ethernet->destination,broadcast,ETH_ALEN)&&!memcmp(ethernet->source,changed_mac,ETH_ALEN));
		check(vnet_test_complete_tx(tx));
		vnet_test_raise_irq(test);
		/* The device stops scanning the available ring once it drains
		 * it, so every queued chain needs its own notification: a
		 * deferred kick can leave a frame invisible until an unrelated
		 * transmit happens to notify the same queue. */
		{
			uint32_t notifications_before=0,notifications_after=0;
			uint32_t available_before=0,available_after=0;
			for(uint16_t i=0;i<queue_pairs;i++){
				vnet_test_queue*queue=&test->queue[i*2U+1U];
				available_before+=vnet_test_avail(queue);
				notifications_before+=queue->notifications;
			}
			check(ethernet_xmit(
				dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload)
			)==0);
			check(ethernet_xmit(
				dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload)
			)==0);
			selftest_wait_loop_state("virtio TX publishes both queued frames",
				"available_before=%u available_after=%u",available_before,available_after){
				available_after=0;
				for(uint16_t i=0;i<queue_pairs;i++)
					available_after+=vnet_test_avail(
						&test->queue[i*2U+1U]
					);
				if(available_after-available_before==2U)break;
				task_msleep(1);
			}
			check(available_after-available_before==2U);
			for(uint16_t i=0;i<queue_pairs;i++)
				notifications_after+=
					test->queue[i*2U+1U].notifications;
			check(notifications_after-notifications_before==2U);
			/* Complete both, or the queue-full checks below start with
			 * two chains still in the rings. */
			for(uint16_t i=0;i<queue_pairs;i++){
				vnet_test_queue*queue=&test->queue[i*2U+1U];
				while(vnet_test_avail(queue)!=queue->device_used_idx)
					check(vnet_test_complete_tx(queue));
			}
			vnet_test_raise_irq(test);
		}
		check(vnet_test_checksum_xmit(
			test,dev,broadcast,ETH_P_IP,ipv4_udp,sizeof(ipv4_udp),queue_pairs,
			true,ETH_HLEN+20U,6U,0x183eU
		)==0);
		check(vnet_test_checksum_xmit(
			test,dev,broadcast,ETH_P_IP,ipv4_padded,sizeof(ipv4_padded),queue_pairs,
			true,ETH_HLEN+20U,6U,0x182cU
		)==0);
		check(vnet_test_checksum_xmit(
			test,dev,broadcast,ETH_P_IPV6,ipv6_tcp,sizeof(ipv6_tcp),queue_pairs,
			true,ETH_HLEN+40U,16U,0x5b93U
		)==0);
		check(vnet_test_checksum_xmit(
			test,dev,broadcast,ETH_P_IP,ipv4_fragment,sizeof(ipv4_fragment),queue_pairs,
			false,0,0,0
		)==0);
		check(vnet_test_checksum_xmit(
			test,dev,broadcast,ETH_P_IP,ipv4_invalid,sizeof(ipv4_invalid),queue_pairs,
			false,0,0,0
		)==0);
		check(vnet_test_gso_xmit(
			test,dev,broadcast,changed_mac,queue_pairs
		)==0);
		check(vnet_test_uso_xmit(
			test,dev,broadcast,changed_mac,queue_pairs
		)==0);
		uint16_t primary=vnet_test_avail(tx);
		uint16_t secondary=vnet_test_avail(second_tx);
		check(ethernet_xmit(dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload))==0);
		check(vnet_test_wait_avail(tx,(uint16_t)(primary+1U)));
		check(second_tx==tx||vnet_test_avail(second_tx)==secondary);
		check(vnet_test_complete_tx(tx));
		vnet_test_raise_irq(test);
		primary=vnet_test_avail(tx);
		secondary=vnet_test_avail(second_tx);
		check(ethernet_xmit(dev,alternate,TEST_PROTOCOL,payload,sizeof(payload))==0);
		check(vnet_test_wait_avail(second_tx,(uint16_t)(secondary+1U)));
		check(second_tx==tx||vnet_test_avail(tx)==primary);
		check(vnet_test_complete_tx(second_tx));
		vnet_test_raise_irq(test);
		for(uint16_t i=0;i<queue_pairs;i++)
			tx_base[i]=vnet_test_avail(&test->queue[i*2U+1U]);
		for(unsigned i=0;i<TEST_VNET_QUEUE_SIZE;i++)
			check(ethernet_xmit(dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload))==0);
		check(vnet_test_wait_avail(tx,(uint16_t)(tx_base[(tx-&test->queue[1])/2U]+TEST_VNET_QUEUE_SIZE)));
		if(queue_pairs>1){
			check(ethernet_xmit(dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload))==0);
			check(vnet_test_wait_avail(
				second_tx,
				(uint16_t)(tx_base[(second_tx-&test->queue[1])/2U]+1U)
			));
			for(unsigned i=1;i<TEST_VNET_QUEUE_SIZE;i++)
				check(ethernet_xmit(dev,alternate,TEST_PROTOCOL,payload,sizeof(payload))==0);
			check(vnet_test_wait_avail(
				second_tx,
				(uint16_t)(tx_base[(second_tx-&test->queue[1])/2U]+TEST_VNET_QUEUE_SIZE)
			));
		}
		for(uint16_t i=0;i<queue_pairs;i++)check(
			vnet_test_avail(&test->queue[i*2U+1U])==
			tx_base[i]+TEST_VNET_QUEUE_SIZE
		);
		primary=vnet_test_avail(tx);
		check(ethernet_xmit(dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload))==0);
		for(uint16_t i=0;i<queue_pairs;i++)check(
			vnet_test_avail(&test->queue[i*2U+1U])==
			tx_base[i]+TEST_VNET_QUEUE_SIZE
		);
		check(vnet_test_complete_tx(tx));
		vnet_test_raise_irq(test);
		check(vnet_test_wait_avail(tx,(uint16_t)(primary+1U)));
		check(ethernet_xmit(dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload))==0);
	}

handler_done:
	if(gso_handler.registered)check(net_packet_handler_unregister(&gso_handler)==0);
	if(handler.registered)check(net_packet_handler_unregister(&handler)==0);
unregister:
	virtio_unregister_device(&test->vdev);
	if(dev){
		ipv4_address_info address_info;
		uint8_t hardware[ETH_ALEN];
		check(ipv4_address_get(dev,&address_info)==EADDRNOTAVAIL);
		check(ipv4_arp_lookup(dev,peer,hardware,NULL)==ENXIO);
		netdev_put(dev),dev=NULL;
	}
	if(name[0]){
		dev=netdev_get_by_name(name);
		check(dev==NULL);
		if(dev)netdev_put(dev),dev=NULL;
	}
	generated_mac->queue_size=1;
	generated_mac->features=BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_MAC);
	memcpy(generated_mac->config,mac,sizeof(mac));
	generated_mac->vdev.ops=&vnet_test_ops;
	generated_mac->vdev.device_id=TEST_VIRTIO_ID_NET;
	generated_mac->vdev.vendor_id=0x554d4551;
	r=virtio_register_device(&generated_mac->vdev);
	check(r==0);
	if(!r){
		check(
			generated_mac->queue[0].ready&&generated_mac->queue[1].ready&&!generated_mac->queue[2].ready&&
			vnet_test_avail(&generated_mac->queue[0])==1
		);
		dev=vnet_test_find_netdev(mac);
		check(dev!=NULL);
		if(dev){
			check(ethernet_xmit(dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload))==0);
			check(vnet_test_wait_avail(&generated_mac->queue[1],1));
			netdev_put(dev),dev=NULL;
		}
		virtio_unregister_device(&generated_mac->vdev);
	}
	if(generated_mac->vdev.driver||generated_mac->vdev.queues)virtio_unregister_device(&generated_mac->vdev);
	memzero(generated_mac,sizeof(*generated_mac));
	hash_only->features=BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_MAC)|
		BIT(TEST_VIRTIO_NET_F_CTRL_VQ)|BIT(TEST_VIRTIO_NET_F_HASH_REPORT);
	memcpy(hash_only->config,mac,sizeof(mac));
	hash_only->config[17]=TEST_RSS_KEY_SIZE;
	hash_only->config[20]=TEST_RSS_HASH_TYPES;
	hash_only->vdev.ops=&vnet_test_ops;
	hash_only->vdev.device_id=TEST_VIRTIO_ID_NET;
	hash_only->vdev.vendor_id=0x554d4551;
	r=virtio_register_device(&hash_only->vdev);
	check(r==0);
	if(!r){
		check((hash_only->driver_features&BIT(TEST_VIRTIO_NET_F_HASH_REPORT))!=0);
		check(
			hash_only->queue[0].ready&&hash_only->queue[1].ready&&
			hash_only->queue[2].ready&&!hash_only->queue[3].ready&&!hash_only->queue[4].ready
		);
		check(
			hash_only->hash_configured&&hash_only->ctrl_commands==1&&
			hash_only->last_ctrl_command==TEST_CTRL_MQ_HASH_CONFIG&&
			hash_only->device_rss_hash_types==TEST_RSS_HASH_TYPES&&
			hash_only->device_rss_key_size==TEST_RSS_KEY_SIZE
		);
		virtio_unregister_device(&hash_only->vdev);
	}

	generated_mac->ctrl_queue_index=2;
	generated_mac->features=BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_CTRL_VQ)|
		BIT(TEST_VIRTIO_NET_F_CTRL_MAC_ADDR);
	generated_mac->vdev.ops=&vnet_test_ops;
	generated_mac->vdev.device_id=TEST_VIRTIO_ID_NET;
	generated_mac->vdev.vendor_id=0x554d4551;
	r=virtio_register_device(&generated_mac->vdev);
	check(r==0);
	if(!r){
		check(
			!(generated_mac->driver_features&BIT(TEST_VIRTIO_NET_F_MAC))&&
			(generated_mac->driver_features&BIT(TEST_VIRTIO_NET_F_CTRL_MAC_ADDR))!=0
		);
		check(
			generated_mac->queue[0].ready&&generated_mac->queue[1].ready&&
			generated_mac->queue[2].ready&&!generated_mac->queue[3].ready&&!generated_mac->queue[4].ready
		);
		check(
			generated_mac->ctrl_commands==1&&generated_mac->last_ctrl_class==TEST_CTRL_MAC&&
			generated_mac->last_ctrl_command==TEST_CTRL_MAC_ADDR_SET&&
			generated_mac->last_ctrl_payload_length==ETH_ALEN&&
			ethernet_address_valid(generated_mac->device_mac)&&
			(generated_mac->device_mac[0]&0x03U)==0x02U
		);
		dev=vnet_test_find_netdev(generated_mac->device_mac);
		check(dev!=NULL);
		if(dev){
			check(netdev_get_info(dev,&info)==0&&!memcmp(info.dev_addr,generated_mac->device_mac,ETH_ALEN));
			netdev_put(dev),dev=NULL;
		}
		virtio_unregister_device(&generated_mac->vdev);
	}

	if(generated_mac->vdev.driver||generated_mac->vdev.queues)virtio_unregister_device(&generated_mac->vdev);
	memzero(generated_mac,sizeof(*generated_mac));
	generated_mac->features=BIT(VIRTIO_F_VERSION_1)|
		BIT(TEST_VIRTIO_NET_F_CTRL_VQ)|BIT(TEST_VIRTIO_NET_F_CTRL_MAC_ADDR);
	generated_mac->vdev.ops=&vnet_test_ops;
	generated_mac->vdev.device_id=TEST_VIRTIO_ID_NET;
	generated_mac->vdev.vendor_id=0x554d4551;
	r=virtio_register_device(&generated_mac->vdev);
	check(r==ETIMEDOUT&&!generated_mac->vdev.driver&&!generated_mac->vdev.queues);

	if(generated_mac->vdev.driver||generated_mac->vdev.queues)
		virtio_unregister_device(&generated_mac->vdev);
	memzero(generated_mac,sizeof(*generated_mac));
	generated_mac->ctrl_queue_index=2;
	generated_mac->features=BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_MAC)|
		BIT(TEST_VIRTIO_NET_F_CTRL_VQ)|BIT(TEST_VIRTIO_NET_F_CTRL_MAC_ADDR);
	generated_mac->vdev.ops=&vnet_test_ops;
	generated_mac->vdev.device_id=TEST_VIRTIO_ID_NET;
	generated_mac->vdev.vendor_id=0x554d4551;
	r=virtio_register_device(&generated_mac->vdev);
	check(r==0);
	if(!r){
		check(
			generated_mac->ctrl_commands==1&&generated_mac->last_ctrl_class==TEST_CTRL_MAC&&
			generated_mac->last_ctrl_command==TEST_CTRL_MAC_ADDR_SET&&
			generated_mac->last_ctrl_payload_length==ETH_ALEN&&
			ethernet_address_valid(generated_mac->device_mac)
		);
		dev=vnet_test_find_netdev(generated_mac->device_mac);
		check(dev!=NULL);
		if(dev){
			check(netdev_get_info(dev,&info)==0&&!memcmp(info.dev_addr,generated_mac->device_mac,ETH_ALEN));
			netdev_put(dev),dev=NULL;
		}
		virtio_unregister_device(&generated_mac->vdev);
	}

	if(generated_mac->vdev.driver||generated_mac->vdev.queues)virtio_unregister_device(&generated_mac->vdev);
	memzero(generated_mac,sizeof(*generated_mac));
	generated_mac->features=BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_MAC);
	generated_mac->vdev.ops=&vnet_test_ops;
	generated_mac->vdev.device_id=TEST_VIRTIO_ID_NET;
	generated_mac->vdev.vendor_id=0x554d4551;
	r=virtio_register_device(&generated_mac->vdev);
	check(r==EADDRNOTAVAIL&&!generated_mac->vdev.driver&&!generated_mac->vdev.queues);

	if(generated_mac->vdev.driver||generated_mac->vdev.queues)virtio_unregister_device(&generated_mac->vdev);
	memzero(generated_mac,sizeof(*generated_mac));
	generated_mac->features=BIT(TEST_VIRTIO_NET_F_MAC);
	memcpy(generated_mac->config,mac,sizeof(mac));
	generated_mac->vdev.ops=&vnet_test_ops;
	generated_mac->vdev.device_id=TEST_VIRTIO_ID_NET;
	generated_mac->vdev.vendor_id=0x554d4551;
	generated_mac->vdev.legacy=true;
	r=virtio_register_device(&generated_mac->vdev);
	check(r==0);
	if(!r){
		dev=vnet_test_find_netdev(mac);
		check(dev!=NULL);
		if(dev){
			vnet_test_queue*legacy_tx=&generated_mac->queue[1];
			uint16_t transmit=vnet_test_avail(legacy_tx);
			check(netdev_set_address(dev,changed_mac,ETH_ALEN)==0);
			check(!memcmp(generated_mac->config,changed_mac,ETH_ALEN));
			check(netdev_get_info(dev,&info)==0&&!memcmp(info.dev_addr,changed_mac,ETH_ALEN));
			check(ethernet_xmit(dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload))==0);
			check(vnet_test_wait_avail(legacy_tx,(uint16_t)(transmit+1U)));
			head=virtio_le16_to_cpu(
				legacy_tx->avail->ring[transmit%TEST_VNET_QUEUE_SIZE]
			);
			check(head<TEST_VNET_QUEUE_SIZE);
			if(head<TEST_VNET_QUEUE_SIZE){
				struct virtio_vring_desc*header_desc=&legacy_tx->desc[head];
				uint16_t data_head=virtio_le16_to_cpu(header_desc->next);
				check(data_head<TEST_VNET_QUEUE_SIZE);
				if(data_head<TEST_VNET_QUEUE_SIZE){
					struct virtio_vring_desc*data_desc=&legacy_tx->desc[data_head];
					check(
						virtio_le16_to_cpu(header_desc->flags)==VIRTIO_DESC_F_NEXT&&
						virtio_le32_to_cpu(header_desc->len)==TEST_VNET_LEGACY_HDR_LEN&&
						virtio_le16_to_cpu(data_desc->flags)==0&&
						virtio_le32_to_cpu(data_desc->len)==ETH_ZLEN
					);
				}
			}
			check(vnet_test_complete_tx(legacy_tx));
			vnet_test_raise_irq(generated_mac);
			netdev_put(dev),dev=NULL;
		}
		virtio_unregister_device(&generated_mac->vdev);
	}

	if(generated_mac->vdev.driver||generated_mac->vdev.queues)virtio_unregister_device(&generated_mac->vdev);
	memzero(generated_mac,sizeof(*generated_mac));
	generated_mac->queue_size=1;
	generated_mac->features=BIT(TEST_VIRTIO_NET_F_MAC);
	memcpy(generated_mac->config,mac,sizeof(mac));
	generated_mac->vdev.ops=&vnet_test_ops;
	generated_mac->vdev.device_id=TEST_VIRTIO_ID_NET;
	generated_mac->vdev.vendor_id=0x554d4551;
	generated_mac->vdev.legacy=true;
	r=virtio_register_device(&generated_mac->vdev);
	check(r==ENOSPC&&!generated_mac->vdev.driver&&!generated_mac->vdev.queues);

	if(generated_mac->vdev.driver||generated_mac->vdev.queues)virtio_unregister_device(&generated_mac->vdev);
	memzero(generated_mac,sizeof(*generated_mac));
	generated_mac->queue_size=1;
	generated_mac->features=BIT(TEST_VIRTIO_NET_F_MAC)|BIT(TEST_VIRTIO_F_ANY_LAYOUT);
	memcpy(generated_mac->config,mac,sizeof(mac));
	generated_mac->vdev.ops=&vnet_test_ops;
	generated_mac->vdev.device_id=TEST_VIRTIO_ID_NET;
	generated_mac->vdev.vendor_id=0x554d4551;
	generated_mac->vdev.legacy=true;
	r=virtio_register_device(&generated_mac->vdev);
	check(r==0);
	if(!r){
		vnet_test_queue*legacy_tx=&generated_mac->queue[1];
		check((generated_mac->driver_features&BIT(TEST_VIRTIO_F_ANY_LAYOUT))!=0);
		dev=vnet_test_find_netdev(mac);
		check(dev!=NULL);
		if(dev){
			uint16_t transmit=vnet_test_avail(legacy_tx);
			check(ethernet_xmit(dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload))==0);
			check(vnet_test_wait_avail(legacy_tx,(uint16_t)(transmit+1U)));
			head=virtio_le16_to_cpu(legacy_tx->avail->ring[transmit]);
			check(
				head==0&&virtio_le16_to_cpu(legacy_tx->desc[head].flags)==0&&
				virtio_le32_to_cpu(legacy_tx->desc[head].len)==TEST_VNET_LEGACY_HDR_LEN+ETH_ZLEN
			);
			check(vnet_test_complete_tx(legacy_tx));
			vnet_test_raise_irq(generated_mac);
			netdev_put(dev),dev=NULL;
		}
		virtio_unregister_device(&generated_mac->vdev);
	}

	if(generated_mac->vdev.driver||generated_mac->vdev.queues)virtio_unregister_device(&generated_mac->vdev);
	memzero(generated_mac,sizeof(*generated_mac));
	generated_mac->ctrl_queue_index=2;
	generated_mac->features=BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_MAC)|
		BIT(TEST_VIRTIO_NET_F_CTRL_VQ)|BIT(TEST_VIRTIO_NET_F_MQ);
	memcpy(generated_mac->config,mac,sizeof(mac));
	generated_mac->vdev.ops=&vnet_test_ops;
	generated_mac->vdev.device_id=TEST_VIRTIO_ID_NET;
	generated_mac->vdev.vendor_id=0x554d4551;
	r=virtio_register_device(&generated_mac->vdev);
	check(r==0);
	if(!r){
		check(
			generated_mac->queue[0].ready&&generated_mac->queue[1].ready&&
			generated_mac->queue[2].ready&&!generated_mac->queue[3].ready&&!generated_mac->queue[4].ready
		);
		check(
			generated_mac->device_queue_pairs==1&&generated_mac->ctrl_commands==1&&
			generated_mac->last_ctrl_class==TEST_CTRL_MQ&&
			generated_mac->last_ctrl_command==TEST_CTRL_MQ_VQ_PAIRS_SET&&
			generated_mac->last_ctrl_payload_length==2
		);
		virtio_unregister_device(&generated_mac->vdev);
	}

	if(generated_mac->vdev.driver||generated_mac->vdev.queues)virtio_unregister_device(&generated_mac->vdev);
	memzero(generated_mac,sizeof(*generated_mac));
	generated_mac->ctrl_queue_index=2;
	generated_mac->queue_size=2;
	generated_mac->features=BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_STATUS)|
		BIT(TEST_VIRTIO_NET_F_CTRL_VQ)|BIT(TEST_VIRTIO_NET_F_GUEST_ANNOUNCE);
	generated_mac->config[6]=TEST_VNET_STATUS_LINK_UP;
	generated_mac->vdev.ops=&vnet_test_ops;
	generated_mac->vdev.device_id=TEST_VIRTIO_ID_NET;
	generated_mac->vdev.vendor_id=0x554d4551;
	r=virtio_register_device(&generated_mac->vdev);
	check(r==0);
	if(!r){
		check(
			generated_mac->queue[0].ready&&generated_mac->queue[1].ready&&
			generated_mac->queue[2].ready
		);
		generated_mac->config[6]=TEST_VNET_STATUS_LINK_UP|TEST_VNET_STATUS_ANNOUNCE;
		check(virtio_interrupt_config(&generated_mac->vdev));
		selftest_wait_while(!__atomic_load_n(&generated_mac->announce_acks,__ATOMIC_ACQUIRE))task_msleep(1);
		check(
			__atomic_load_n(&generated_mac->announce_acks,__ATOMIC_ACQUIRE)==1&&
			generated_mac->ctrl_commands==1&&generated_mac->last_ctrl_class==TEST_CTRL_ANNOUNCE&&
			generated_mac->last_ctrl_command==TEST_CTRL_ANNOUNCE_ACK&&
			generated_mac->last_ctrl_payload_length==0
		);
		virtio_unregister_device(&generated_mac->vdev);
	}

	invalid->features=BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_MAC)|
		BIT(TEST_VIRTIO_NET_F_CTRL_VLAN)|BIT(TEST_VIRTIO_NET_F_GUEST_ANNOUNCE)|
		BIT(TEST_VIRTIO_NET_F_MQ)|
		BIT(TEST_VIRTIO_NET_F_HASH_REPORT)|BIT(TEST_VIRTIO_NET_F_RSS);
	memcpy(invalid->config,mac,sizeof(mac));
	invalid->vdev.ops=&vnet_test_ops;
	invalid->vdev.device_id=TEST_VIRTIO_ID_NET;
	invalid->vdev.vendor_id=0x554d4551;
	r=virtio_register_device(&invalid->vdev);
	check(r==EINVAL&&!invalid->vdev.driver&&!invalid->vdev.queues);
	invalid_mtu->features=BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_MAC)|BIT(TEST_VIRTIO_NET_F_MTU);
	memcpy(invalid_mtu->config,mac,sizeof(mac));
	invalid_mtu->vdev.ops=&vnet_test_ops;
	invalid_mtu->vdev.device_id=TEST_VIRTIO_ID_NET;
	invalid_mtu->vdev.vendor_id=0x554d4551;
	r=virtio_register_device(&invalid_mtu->vdev);
	check(r==0);
	if(!r){
		check(!(invalid_mtu->driver_features&BIT(TEST_VIRTIO_NET_F_MTU)));
		check(invalid_mtu->queue[0].ready&invalid_mtu->queue[1].ready);
		for(uint16_t i=2;i<TEST_VNET_QUEUE_COUNT;i++)check(!invalid_mtu->queue[i].ready);
		virtio_unregister_device(&invalid_mtu->vdev);
	}
done:
	if(test->vdev.driver||test->vdev.queues)virtio_unregister_device(&test->vdev);
	if(hash_only->vdev.driver||hash_only->vdev.queues)virtio_unregister_device(&hash_only->vdev);
	if(generated_mac->vdev.driver||generated_mac->vdev.queues)virtio_unregister_device(&generated_mac->vdev);
	if(invalid->vdev.driver||invalid->vdev.queues)virtio_unregister_device(&invalid->vdev);
	if(invalid_mtu->vdev.driver||invalid_mtu->vdev.queues)virtio_unregister_device(&invalid_mtu->vdev);
	free(test);
	free(hash_only);
	free(generated_mac);
	free(invalid);
	free(invalid_mtu);
	if(failed)log_error("VirtIO net self-test: %d failures",failed);
	else log_info("VirtIO net self-test: all checks passed");
	#undef check
	return failed?EIO:0;
}
