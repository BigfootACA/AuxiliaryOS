/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Synthetic VirtIO network transport test.
 */

#define TAG "virtio-net-test"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<list.h>
#include<net/if_arp.h>
#include<netinet/in.h>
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
#define TEST_VIRTIO_NET_F_MTU 3
#define TEST_VIRTIO_NET_F_MAC 5
#define TEST_VIRTIO_NET_F_MRG_RXBUF 15
#define TEST_VIRTIO_NET_F_STATUS 16
#define TEST_VIRTIO_NET_F_CTRL_VQ 17
#define TEST_VIRTIO_NET_F_CTRL_RX 18
#define TEST_VIRTIO_NET_F_MQ 22
#define TEST_VIRTIO_NET_F_CTRL_MAC_ADDR 23
#define TEST_VNET_HDR_LEN 12U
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
#define TEST_CTRL_MQ 4U
#define TEST_CTRL_MQ_VQ_PAIRS_SET 0U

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
	uint8_t config[12];
	vnet_test_queue queue[TEST_VNET_QUEUE_COUNT];
	uint16_t ctrl_avail_idx;
	uint16_t ctrl_used_idx;
	uint8_t device_mac[ETH_ALEN];
	uint8_t last_ctrl_class;
	uint8_t last_ctrl_command;
	uint8_t last_ctrl_payload[ETH_ALEN];
	size_t last_ctrl_payload_length;
	unsigned ctrl_commands;
	uint8_t reject_class;
	uint8_t reject_command;
	bool reject_once;
	bool device_promisc;
	bool device_allmulti;
	uint16_t device_queue_pairs;
}vnet_test_transport;

typedef struct vnet_test_ctrl_hdr{
	uint8_t class;
	uint8_t command;
}cdecl_attr_packed vnet_test_ctrl_hdr;

typedef struct vnet_test_rx{
	unsigned packets;
	uint8_t payload[16];
	size_t length;
	completion done;
}vnet_test_rx;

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

static void vnet_test_control(vnet_test_transport*test){
	vnet_test_queue*queue=&test->queue[TEST_VNET_CTRL_QUEUE];
	while(test->ctrl_avail_idx!=virtio_le16_to_cpu(queue->avail->idx)){
		uint16_t head=virtio_le16_to_cpu(
			queue->avail->ring[test->ctrl_avail_idx%TEST_VNET_QUEUE_SIZE]
		);
		struct virtio_vring_desc*header_desc;
		struct virtio_vring_desc*payload_desc;
		struct virtio_vring_desc*ack_desc;
		vnet_test_ctrl_hdr*header;
		uint8_t*payload;
		uint8_t*ack;
		size_t payload_length;
		bool valid=head<TEST_VNET_QUEUE_SIZE;
		if(valid){
			header_desc=&queue->desc[head];
			valid=virtio_le16_to_cpu(header_desc->flags)==VIRTIO_DESC_F_NEXT&&
				virtio_le32_to_cpu(header_desc->len)==sizeof(*header);
		}
		if(valid){
			uint16_t payload_id=virtio_le16_to_cpu(header_desc->next);
			valid=payload_id<TEST_VNET_QUEUE_SIZE;
			payload_desc=valid?&queue->desc[payload_id]:NULL;
			valid=valid&&virtio_le16_to_cpu(payload_desc->flags)==VIRTIO_DESC_F_NEXT&&
				virtio_le32_to_cpu(payload_desc->len)<=ETH_ALEN&&
				virtio_le32_to_cpu(payload_desc->len)!=0;
		}
		if(valid){
			uint16_t ack_id=virtio_le16_to_cpu(payload_desc->next);
			valid=ack_id<TEST_VNET_QUEUE_SIZE;
			ack_desc=valid?&queue->desc[ack_id]:NULL;
			valid=valid&&virtio_le16_to_cpu(ack_desc->flags)==VIRTIO_DESC_F_WRITE&&
				virtio_le32_to_cpu(ack_desc->len)==1;
		}
		if(!valid)return;
		header=vnet_test_dma_pointer(virtio_le64_to_cpu(header_desc->addr));
		payload=vnet_test_dma_pointer(virtio_le64_to_cpu(payload_desc->addr));
		ack=vnet_test_dma_pointer(virtio_le64_to_cpu(ack_desc->addr));
		if(!header||!payload||!ack)return;
		payload_length=virtio_le32_to_cpu(payload_desc->len);
		test->last_ctrl_class=header->class;
		test->last_ctrl_command=header->command;
		test->last_ctrl_payload_length=payload_length;
		memcpy(test->last_ctrl_payload,payload,payload_length);
		test->ctrl_commands++;
		bool accepted=!(test->reject_once&&test->reject_class==header->class&&test->reject_command==header->command);
		if(test->reject_once&&test->reject_class==header->class&&test->reject_command==header->command)
			test->reject_once=false;
		if(accepted&&header->class==TEST_CTRL_RX&&payload_length==1){
			if(header->command==TEST_CTRL_RX_PROMISC)test->device_promisc=payload[0]!=0;
			else if(header->command==TEST_CTRL_RX_ALLMULTI)test->device_allmulti=payload[0]!=0;
		}else if(accepted&&header->class==TEST_CTRL_MAC&&header->command==TEST_CTRL_MAC_ADDR_SET&&payload_length==ETH_ALEN)
			memcpy(test->device_mac,payload,ETH_ALEN);
		else if(accepted&&header->class==TEST_CTRL_MQ&&header->command==TEST_CTRL_MQ_VQ_PAIRS_SET&&payload_length==2)
			test->device_queue_pairs=(uint16_t)(payload[0]|(uint16_t)payload[1]<<8);
		*ack=accepted?0U:1U;
		cache_wb_data(ack,sizeof(*ack));
		queue->used->ring[test->ctrl_used_idx%TEST_VNET_QUEUE_SIZE].id=virtio_cpu_to_le32(head);
		queue->used->ring[test->ctrl_used_idx%TEST_VNET_QUEUE_SIZE].len=virtio_cpu_to_le32(1);
		test->ctrl_used_idx++;
		queue->used->idx=virtio_cpu_to_le16(test->ctrl_used_idx);
		cache_wb_data(queue->used,sizeof(*queue->used)+sizeof(queue->used->ring[0]));
		test->ctrl_avail_idx++;
	}
}

static int vnet_test_set_features(virtio_device*vdev,uint64_t features){
	((vnet_test_transport*)vdev)->driver_features=features;
	return 0;
}

static uint16_t vnet_test_get_queue_size(virtio_device*vdev,uint16_t index){
	(void)vdev;
	return index<TEST_VNET_QUEUE_COUNT?TEST_VNET_QUEUE_SIZE:0;
}

static int vnet_test_setup_queue(
	virtio_device*vdev,uint16_t index,uint16_t size,
	dma_addr_t desc,dma_addr_t avail,dma_addr_t used
){
	vnet_test_transport*test=(vnet_test_transport*)vdev;
	vnet_test_queue*queue;
	uintn_t desc_virt,avail_virt,used_virt;
	if(unlikely(index>=TEST_VNET_QUEUE_COUNT||size!=TEST_VNET_QUEUE_SIZE))RET(EINVAL);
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

static void vnet_test_notify_queue(virtio_device*vdev,uint16_t index){
	vnet_test_transport*test=(vnet_test_transport*)vdev;
	if(index<TEST_VNET_QUEUE_COUNT){
		test->queue[index].notifications++;
		if(index==TEST_VNET_CTRL_QUEUE)vnet_test_control(test);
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
};

static virtio_queue*vnet_test_find_queue(virtio_device*vdev,uint16_t index){
	virtio_queue*queue;
	for(queue=vdev->queues;queue;queue=queue->next)
		if(queue->index==index)return queue;
	return NULL;
}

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
	uint16_t available=virtio_le16_to_cpu(queue->avail->idx);
	uint16_t head;
	if(queue->device_used_idx==available)return false;
	head=virtio_le16_to_cpu(queue->avail->ring[queue->device_used_idx%TEST_VNET_QUEUE_SIZE]);
	queue->used->ring[queue->device_used_idx%TEST_VNET_QUEUE_SIZE].id=virtio_cpu_to_le32(head);
	queue->used->ring[queue->device_used_idx%TEST_VNET_QUEUE_SIZE].len=0;
	queue->device_used_idx++;
	queue->used->idx=virtio_cpu_to_le16(queue->device_used_idx);
	cache_wb_data(queue->used,sizeof(*queue->used)+TEST_VNET_QUEUE_SIZE*sizeof(queue->used->ring[0]));
	return true;
}

static int vnet_test_receive(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	const net_packet_info*info,void*private
){
	vnet_test_rx*rx=private;
	(void)dev;(void)info;
	if(protocol!=TEST_PROTOCOL)RET(EPROTO);
	rx->packets++;
	rx->length=MIN(length,sizeof(rx->payload));
	memcpy(rx->payload,packet,rx->length);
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
		0x56,0x4e,0x45,0x54,
	};
	const uint32_t address=htonl(0x0a00020f);
	const uint32_t peer=htonl(0x0a000202);
	vnet_test_transport test={0};
	vnet_test_transport invalid={0};
	vnet_test_rx received={0};
	net_packet_handler handler={
		.protocol=TEST_PROTOCOL,
		.receive=vnet_test_receive,
		.private=&received,
	};
	net_device*dev=NULL;
	net_device_info info;
	virtio_queue*rxq;
	virtio_queue*ctrlq;
	vnet_test_queue*rx;
	vnet_test_queue*tx=NULL;
	vnet_test_queue*second_tx;
	vnet_test_queue*ctrl=&test.queue[TEST_VNET_CTRL_QUEUE];
	uint8_t*buffer;
	uint16_t head;
	uint16_t queue_pairs=vnet_test_online_cpus();
	uint16_t tx_base[TEST_VNET_QUEUE_PAIRS]={0};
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

	test.features=BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_MAC)|
		BIT(TEST_VIRTIO_NET_F_MTU)|BIT(TEST_VIRTIO_NET_F_MRG_RXBUF)|BIT(TEST_VIRTIO_NET_F_STATUS)|
		BIT(TEST_VIRTIO_NET_F_CTRL_VQ)|BIT(TEST_VIRTIO_NET_F_CTRL_RX)|BIT(TEST_VIRTIO_NET_F_MQ)|
		BIT(TEST_VIRTIO_NET_F_CTRL_MAC_ADDR);
	completion_init(&received.done,"virtio-net-test-rx");
	memcpy(test.config,mac,sizeof(mac));
	memcpy(test.device_mac,mac,sizeof(mac));
	test.config[6]=1;
	test.config[8]=TEST_VNET_QUEUE_PAIRS;
	test.config[10]=(uint8_t)(ETH_DATA_LEN&0xff);
	test.config[11]=(uint8_t)(ETH_DATA_LEN>>8);
	test.vdev.ops=&vnet_test_ops;
	test.vdev.device_id=TEST_VIRTIO_ID_NET;
	test.vdev.vendor_id=0x554d4551;
	r=virtio_register_device(&test.vdev);
	check(r==0);
	if(r)goto done;
	check((test.driver_features&(BIT(VIRTIO_F_VERSION_1)|
		BIT(TEST_VIRTIO_NET_F_MAC)|BIT(TEST_VIRTIO_NET_F_MTU)|
		BIT(TEST_VIRTIO_NET_F_MRG_RXBUF)|BIT(TEST_VIRTIO_NET_F_STATUS)|BIT(TEST_VIRTIO_NET_F_CTRL_VQ)|
		BIT(TEST_VIRTIO_NET_F_CTRL_RX)|BIT(TEST_VIRTIO_NET_F_MQ)|BIT(TEST_VIRTIO_NET_F_CTRL_MAC_ADDR)))==
		(BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_MAC)|
		BIT(TEST_VIRTIO_NET_F_MTU)|BIT(TEST_VIRTIO_NET_F_MRG_RXBUF)|BIT(TEST_VIRTIO_NET_F_STATUS)|
		BIT(TEST_VIRTIO_NET_F_CTRL_VQ)|BIT(TEST_VIRTIO_NET_F_CTRL_RX)|BIT(TEST_VIRTIO_NET_F_MQ)|
		BIT(TEST_VIRTIO_NET_F_CTRL_MAC_ADDR)));
	check((test.status&VIRTIO_STATUS_DRIVER_OK)!=0);
	for(uint16_t i=0;i<queue_pairs;i++)check(
		test.queue[i*2U].ready&&test.queue[i*2U+1U].ready&&
		virtio_le16_to_cpu(test.queue[i*2U].avail->idx)==TEST_VNET_QUEUE_SIZE
	);
	for(uint16_t i=queue_pairs;i<TEST_VNET_QUEUE_PAIRS;i++)
		check(!test.queue[i*2U].ready&&!test.queue[i*2U+1U].ready);
	check(ctrl->ready&&test.device_queue_pairs==queue_pairs);
	rx=&test.queue[(queue_pairs-1U)*2U];
	dev=vnet_test_find_netdev(mac);
	check(dev!=NULL);
	if(!dev)goto unregister;
	check(
		netdev_get_info(dev,&info)==0&&info.type==ARPHRD_ETHER&&info.mtu==ETH_DATA_LEN&&info.addr_len==ETH_ALEN&&
		!memcmp(info.dev_addr,mac,ETH_ALEN)
	);
	ctrlq=vnet_test_find_queue(&test.vdev,TEST_VNET_CTRL_QUEUE);
	check(ctrlq!=NULL);
	check(netdev_set_address(dev,changed_mac,ETH_ALEN)==0);
	check(!memcmp(test.device_mac,changed_mac,ETH_ALEN));
	check(netdev_get_info(dev,&info)==0&&!memcmp(info.dev_addr,changed_mac,ETH_ALEN));
	test.reject_once=true;
	test.reject_class=TEST_CTRL_MAC;
	test.reject_command=TEST_CTRL_MAC_ADDR_SET;
	check(netdev_set_address(dev,rejected_mac,ETH_ALEN)==EIO);
	check(!memcmp(test.device_mac,changed_mac,ETH_ALEN));
	test.vdev.features&=~BIT(TEST_VIRTIO_NET_F_CTRL_MAC_ADDR);
	check(netdev_set_address(dev,rejected_mac,ETH_ALEN)==EOPNOTSUPP);
	test.vdev.features|=BIT(TEST_VIRTIO_NET_F_CTRL_MAC_ADDR);
	check(netdev_get_info(dev,&info)==0&&!memcmp(info.dev_addr,changed_mac,ETH_ALEN));
	{
		unsigned commands=test.ctrl_commands;
		test.reject_once=true;
		test.reject_class=TEST_CTRL_RX;
		test.reject_command=TEST_CTRL_RX_ALLMULTI;
		check(netdev_set_flags(dev,NETDEV_F_PROMISC|NETDEV_F_ALLMULTI,NETDEV_F_PROMISC|NETDEV_F_ALLMULTI)==EIO);
		check(test.ctrl_commands==commands+3&&!test.device_promisc&&!test.device_allmulti);
		check(netdev_get_info(dev,&info)==0&&!(info.flags&(NETDEV_F_PROMISC|NETDEV_F_ALLMULTI)));
	}
	check(netdev_set_flags(dev,NETDEV_F_PROMISC|NETDEV_F_ALLMULTI,NETDEV_F_PROMISC|NETDEV_F_ALLMULTI)==0);
	check(test.device_promisc&&test.device_allmulti);
	test.vdev.features&=~BIT(TEST_VIRTIO_NET_F_CTRL_RX);
	check(netdev_set_flags(dev,0,NETDEV_F_PROMISC)==EOPNOTSUPP);
	test.vdev.features|=BIT(TEST_VIRTIO_NET_F_CTRL_RX);
	check(netdev_set_flags(dev,0,NETDEV_F_PROMISC|NETDEV_F_ALLMULTI)==0);
	check(!test.device_promisc&&!test.device_allmulti);
	{
		unsigned commands=test.ctrl_commands;
		check(netdev_set_flags(dev,NETDEV_F_NOARP,NETDEV_F_NOARP)==0);
		check(test.ctrl_commands==commands);
	}
	check((info.flags&NETDEV_F_RUNNING)!=0);
	test.config[6]=0;
	check(virtio_interrupt_config(&test.vdev));
	check(netdev_get_info(dev,&info)==0&&!(info.flags&NETDEV_F_RUNNING));
	test.config[6]=1;
	check(virtio_interrupt_config(&test.vdev));
	check(netdev_get_info(dev,&info)==0&&(info.flags&NETDEV_F_RUNNING)!=0);
	check(ipv4_address_set(dev,address,htonl(0xffffff00U),0)==0);
	check(ipv4_arp_set(dev,peer,peer_mac,ATF_PERM)==0);
	strlcpy(name,dev->name,sizeof(name));
	check(net_packet_handler_register(&handler)==0);

	rxq=vnet_test_find_queue(&test.vdev,(uint16_t)((queue_pairs-1U)*2U));
	check(rxq!=NULL);
	if(!rxq)goto handler_done;
	head=virtio_le16_to_cpu(rx->avail->ring[0]);
	buffer=vnet_test_desc_buffer(rx,head,&size);
	check(buffer!=NULL&&size>=TEST_VNET_HDR_LEN+ETH_HLEN+sizeof(payload));
	if(buffer&&size>=TEST_VNET_HDR_LEN+ETH_HLEN+sizeof(payload)){
		uint16_t second_head=virtio_le16_to_cpu(rx->avail->ring[1]);
		size_t second_size;
		uint8_t*second=vnet_test_desc_buffer(rx,second_head,&second_size);
		ethernet_header*ethernet=(void*)(buffer+TEST_VNET_HDR_LEN);
		check(second!=NULL&&second_size>=sizeof(payload)/2U);
		memzero(buffer,TEST_VNET_HDR_LEN+ETH_HLEN+sizeof(payload)/2U);
		memcpy(ethernet->destination,changed_mac,ETH_ALEN);
		memcpy(ethernet->source,broadcast,ETH_ALEN);
		ethernet->protocol=htons(TEST_PROTOCOL);
		buffer[TEST_VNET_HDR_LEN-2U]=2;
		buffer[TEST_VNET_HDR_LEN-1U]=0;
		memcpy(buffer+TEST_VNET_HDR_LEN+ETH_HLEN,payload,sizeof(payload)/2U);
		if(second)memcpy(second,payload+sizeof(payload)/2U,sizeof(payload)/2U);
		rx->used->ring[0].id=virtio_cpu_to_le32(head);
		rx->used->ring[0].len=virtio_cpu_to_le32(
			TEST_VNET_HDR_LEN+ETH_HLEN+sizeof(payload)/2U);
		rx->used->ring[1].id=virtio_cpu_to_le32(second_head);
		rx->used->ring[1].len=virtio_cpu_to_le32(sizeof(payload)/2U);
		rx->used->idx=virtio_cpu_to_le16(2);
		cache_wb_data(buffer,TEST_VNET_HDR_LEN+ETH_HLEN+sizeof(payload)/2U);
		if(second)cache_wb_data(second,sizeof(payload)/2U);
		cache_wb_data(rx->used,sizeof(*rx->used)+2*sizeof(rx->used->ring[0]));
		check(virtio_interrupt_queues(&test.vdev));
		check(wait_for_completion_timeout(&received.done,100)==0);
		check(received.packets==1&&received.length==sizeof(payload)&&!memcmp(received.payload,payload,sizeof(payload)));
		for(unsigned wait=0;wait<100&&virtio_le16_to_cpu(rx->avail->idx)<TEST_VNET_QUEUE_SIZE+2U;wait++)
			task_msleep(1);
		check(virtio_le16_to_cpu(rx->avail->idx)==TEST_VNET_QUEUE_SIZE+2U);
	}

	check(ethernet_xmit(dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload))==0);
	for(uint16_t i=0;i<queue_pairs;i++)if(virtio_le16_to_cpu(test.queue[i*2U+1U].avail->idx)==1){
		check(tx==NULL);
		tx=&test.queue[i*2U+1U];
	}
	check(tx!=NULL);
	if(!tx)goto handler_done;
	second_tx=queue_pairs>1?(tx==&test.queue[1]?&test.queue[3]:&test.queue[1]):tx;
	check(tx->notifications!=0);
	head=virtio_le16_to_cpu(tx->avail->ring[0]);
	buffer=vnet_test_desc_buffer(tx,head,&size);
	check(buffer!=NULL&&size==TEST_VNET_HDR_LEN+ETH_ZLEN);
	if(buffer&&size==TEST_VNET_HDR_LEN+ETH_ZLEN){
		uint8_t zero[TEST_VNET_HDR_LEN]={0};
		ethernet_header*ethernet=(void*)(buffer+TEST_VNET_HDR_LEN);
		check(!memcmp(buffer,zero,sizeof(zero))&&!memcmp(ethernet->destination,broadcast,ETH_ALEN)&&!memcmp(ethernet->source,changed_mac,ETH_ALEN));
		check(vnet_test_complete_tx(tx));
		check(virtio_interrupt_queues(&test.vdev));
		uint16_t primary=virtio_le16_to_cpu(tx->avail->idx);
		uint16_t secondary=virtio_le16_to_cpu(second_tx->avail->idx);
		check(ethernet_xmit(dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload))==0);
		check(virtio_le16_to_cpu(tx->avail->idx)==primary+1U);
		check(second_tx==tx||virtio_le16_to_cpu(second_tx->avail->idx)==secondary);
		check(vnet_test_complete_tx(tx));
		check(virtio_interrupt_queues(&test.vdev));
		primary=virtio_le16_to_cpu(tx->avail->idx);
		secondary=virtio_le16_to_cpu(second_tx->avail->idx);
		check(ethernet_xmit(dev,alternate,TEST_PROTOCOL,payload,sizeof(payload))==0);
		check(virtio_le16_to_cpu(second_tx->avail->idx)==secondary+1U);
		check(second_tx==tx||virtio_le16_to_cpu(tx->avail->idx)==primary);
		check(vnet_test_complete_tx(second_tx));
		check(virtio_interrupt_queues(&test.vdev));
		for(uint16_t i=0;i<queue_pairs;i++)
			tx_base[i]=virtio_le16_to_cpu(test.queue[i*2U+1U].avail->idx);
		for(unsigned i=0;i<TEST_VNET_QUEUE_SIZE;i++)
			check(ethernet_xmit(dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload))==0);
		if(queue_pairs>1)for(unsigned i=0;i<TEST_VNET_QUEUE_SIZE;i++)
			check(ethernet_xmit(dev,alternate,TEST_PROTOCOL,payload,sizeof(payload))==0);
		for(uint16_t i=0;i<queue_pairs;i++)check(
			virtio_le16_to_cpu(test.queue[i*2U+1U].avail->idx)==
			tx_base[i]+TEST_VNET_QUEUE_SIZE
		);
		check(ethernet_xmit(dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload))==EAGAIN);
		check(vnet_test_complete_tx(tx));
		check(virtio_interrupt_queues(&test.vdev));
		check(ethernet_xmit(dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload))==0);
	}

handler_done:
	if(handler.registered)check(net_packet_handler_unregister(&handler)==0);
unregister:
	virtio_unregister_device(&test.vdev);
	if(dev){
		ipv4_address_info address_info;
		uint8_t hardware[ETH_ALEN];
		check(ipv4_address_get(dev,&address_info)==EADDRNOTAVAIL);
		check(ipv4_arp_lookup(dev,peer,hardware,NULL)==ENOENT);
		netdev_put(dev),dev=NULL;
	}
	if(name[0]){
		dev=netdev_get_by_name(name);
		check(dev==NULL);
		if(dev)netdev_put(dev),dev=NULL;
	}
	invalid.features=BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_MAC)|BIT(TEST_VIRTIO_NET_F_MQ);
	memcpy(invalid.config,mac,sizeof(mac));
	invalid.vdev.ops=&vnet_test_ops;
	invalid.vdev.device_id=TEST_VIRTIO_ID_NET;
	invalid.vdev.vendor_id=0x554d4551;
	r=virtio_register_device(&invalid.vdev);
	check(r==0);
	if(!r){
		check(!(invalid.driver_features&BIT(TEST_VIRTIO_NET_F_MQ)));
		check(invalid.queue[0].ready&&invalid.queue[1].ready);
		for(uint16_t i=2;i<TEST_VNET_QUEUE_COUNT;i++)check(!invalid.queue[i].ready);
		virtio_unregister_device(&invalid.vdev);
	}
done:
	if(test.vdev.driver||test.vdev.queues)virtio_unregister_device(&test.vdev);
	if(invalid.vdev.driver||invalid.vdev.queues)virtio_unregister_device(&invalid.vdev);
	if(failed)log_error("VirtIO net self-test: %d failures",failed);
	else log_info("VirtIO net self-test: all checks passed");
	#undef check
	return failed?EIO:0;
}
