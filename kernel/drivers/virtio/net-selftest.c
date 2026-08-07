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
#include<kernel/cache.h>
#include<kernel/ethernet.h>
#include<kernel/ipv4.h>
#include<kernel/log.h>
#include<kernel/memory.h>
#include<kernel/netdevice.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/virtio.h>
#include"virtio-internal.h"

#define TEST_VIRTIO_ID_NET 1
#define TEST_VIRTIO_NET_F_MTU 3
#define TEST_VIRTIO_NET_F_MAC 5
#define TEST_VNET_HDR_LEN 12U
#define TEST_VNET_QUEUE_SIZE 8U
#define TEST_PROTOCOL 0x88b5U

typedef struct vnet_test_queue{
	struct virtio_vring_desc*desc;
	struct virtio_vring_avail*avail;
	struct virtio_vring_used*used;
	bool ready;
	unsigned notifications;
}vnet_test_queue;

typedef struct vnet_test_transport{
	virtio_device vdev;
	uint64_t features;
	uint64_t driver_features;
	uint8_t status;
	uint8_t config[12];
	vnet_test_queue queue[2];
}vnet_test_transport;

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

static int vnet_test_set_features(virtio_device*vdev,uint64_t features){
	((vnet_test_transport*)vdev)->driver_features=features;
	return 0;
}

static uint16_t vnet_test_get_queue_size(virtio_device*vdev,uint16_t index){
	(void)vdev;
	return index<2?TEST_VNET_QUEUE_SIZE:0;
}

static int vnet_test_setup_queue(
	virtio_device*vdev,uint16_t index,uint16_t size,
	dma_addr_t desc,dma_addr_t avail,dma_addr_t used
){
	vnet_test_transport*test=(vnet_test_transport*)vdev;
	vnet_test_queue*queue;
	uintn_t desc_virt,avail_virt,used_virt;
	if(unlikely(index>=2||size!=TEST_VNET_QUEUE_SIZE))RET(EINVAL);
	queue=&test->queue[index];
	desc_virt=mm_phys_to_virt((uintn_t)desc);
	avail_virt=mm_phys_to_virt((uintn_t)avail);
	used_virt=mm_phys_to_virt((uintn_t)used);
	if(unlikely(desc_virt==UINTN_MAX||avail_virt==UINTN_MAX||
		used_virt==UINTN_MAX))RET(EFAULT);
	queue->desc=(void*)desc_virt;
	queue->avail=(void*)avail_virt;
	queue->used=(void*)used_virt;
	queue->ready=true;
	return 0;
}

static void vnet_test_del_queue(virtio_device*vdev,uint16_t index){
	vnet_test_transport*test=(vnet_test_transport*)vdev;
	if(index<2)test->queue[index].ready=false;
}

static void vnet_test_notify_queue(virtio_device*vdev,uint16_t index){
	vnet_test_transport*test=(vnet_test_transport*)vdev;
	if(index<2)test->queue[index].notifications++;
}

static void vnet_test_reset(virtio_device*vdev){
	((vnet_test_transport*)vdev)->status=0;
}

static int vnet_test_read_config(
	virtio_device*vdev,size_t off,void*buffer,size_t length
){
	vnet_test_transport*test=(vnet_test_transport*)vdev;
	if(unlikely(!buffer||off>sizeof(test->config)||
		length>sizeof(test->config)-off))RET(EINVAL);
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
		if(netdev_get_info(dev,&info)==0&&info.addr_len==ETH_ALEN&&
			!memcmp(info.dev_addr,mac,ETH_ALEN))return dev;
		netdev_put(dev);
	}
	return NULL;
}

int virtio_net_selftest(void){
	static const uint8_t mac[ETH_ALEN]={0x02,0x00,0x00,0x00,0x00,0x42};
	static const uint8_t broadcast[ETH_ALEN]={
		0xff,0xff,0xff,0xff,0xff,0xff,
	};
	static const uint8_t peer_mac[ETH_ALEN]={0x02,0x00,0x00,0x00,0x00,0x43};
	static const uint8_t payload[]={0x56,0x4e,0x45,0x54};
	const uint32_t address=htonl(0x0a00020f),peer=htonl(0x0a000202);
	vnet_test_transport test={0};
	vnet_test_rx received={0};
	net_packet_handler handler={
		.protocol=TEST_PROTOCOL,.receive=vnet_test_receive,.private=&received,
	};
	net_device*dev=NULL;
	net_device_info info;
	virtio_queue*rxq,*txq;
	vnet_test_queue*rx=&test.queue[0],*tx=&test.queue[1];
	uint8_t*buffer;
	uint16_t head;
	size_t size;
	char name[NETDEV_NAME_LEN]={0};
	int failed=0,r;
	#define check(condition) do{if(!(condition)){failed++;log_error( \
		"FAIL: %s",#condition);}}while(0)

	test.features=BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_MAC)|
		BIT(TEST_VIRTIO_NET_F_MTU);
	completion_init(&received.done,"virtio-net-test-rx");
	memcpy(test.config,mac,sizeof(mac));
	test.config[10]=(uint8_t)(ETH_DATA_LEN&0xff);
	test.config[11]=(uint8_t)(ETH_DATA_LEN>>8);
	test.vdev.ops=&vnet_test_ops;
	test.vdev.device_id=TEST_VIRTIO_ID_NET;
	test.vdev.vendor_id=0x554d4551;
	r=virtio_register_device(&test.vdev);
	check(r==0);
	if(r)goto done;
	check((test.driver_features&(BIT(VIRTIO_F_VERSION_1)|
		BIT(TEST_VIRTIO_NET_F_MAC)|BIT(TEST_VIRTIO_NET_F_MTU)))==
		(BIT(VIRTIO_F_VERSION_1)|BIT(TEST_VIRTIO_NET_F_MAC)|
		BIT(TEST_VIRTIO_NET_F_MTU)));
	check((test.status&VIRTIO_STATUS_DRIVER_OK)!=0);
	check(rx->ready&&tx->ready&&virtio_le16_to_cpu(rx->avail->idx)==
		TEST_VNET_QUEUE_SIZE);
	dev=vnet_test_find_netdev(mac);
	check(dev!=NULL);
	if(!dev)goto unregister;
	check(netdev_get_info(dev,&info)==0&&info.type==ARPHRD_ETHER&&
		info.mtu==ETH_DATA_LEN&&info.addr_len==ETH_ALEN&&
		!memcmp(info.dev_addr,mac,ETH_ALEN));
	check(ipv4_address_set(dev,address,htonl(0xffffff00U),0)==0);
	check(ipv4_arp_set(dev,peer,peer_mac,ATF_PERM)==0);
	strlcpy(name,dev->name,sizeof(name));
	check(net_packet_handler_register(&handler)==0);

	rxq=vnet_test_find_queue(&test.vdev,0);
	txq=vnet_test_find_queue(&test.vdev,1);
	check(rxq!=NULL&&txq!=NULL);
	if(!rxq||!txq)goto handler_done;
	head=virtio_le16_to_cpu(rx->avail->ring[0]);
	buffer=vnet_test_desc_buffer(rx,head,&size);
	check(buffer!=NULL&&size>=TEST_VNET_HDR_LEN+ETH_HLEN+sizeof(payload));
	if(buffer&&size>=TEST_VNET_HDR_LEN+ETH_HLEN+sizeof(payload)){
		ethernet_header*ethernet=(void*)(buffer+TEST_VNET_HDR_LEN);
		memzero(buffer,TEST_VNET_HDR_LEN+ETH_HLEN+sizeof(payload));
		memcpy(ethernet->destination,mac,ETH_ALEN);
		memcpy(ethernet->source,broadcast,ETH_ALEN);
		ethernet->protocol=htons(TEST_PROTOCOL);
		memcpy(buffer+TEST_VNET_HDR_LEN+ETH_HLEN,payload,sizeof(payload));
		rx->used->ring[0].id=virtio_cpu_to_le32(head);
		rx->used->ring[0].len=virtio_cpu_to_le32(
			TEST_VNET_HDR_LEN+ETH_HLEN+sizeof(payload));
		rx->used->idx=virtio_cpu_to_le16(1);
		cache_wb_data(buffer,TEST_VNET_HDR_LEN+ETH_HLEN+sizeof(payload));
		cache_wb_data(rx->used,sizeof(*rx->used)+sizeof(rx->used->ring[0]));
		check(virtio_interrupt_queues(&test.vdev));
		check(wait_for_completion_timeout(&received.done,100)==0);
		check(received.packets==1&&received.length==sizeof(payload)&&
			!memcmp(received.payload,payload,sizeof(payload)));
		for(unsigned wait=0;wait<100&&
			virtio_le16_to_cpu(rx->avail->idx)==TEST_VNET_QUEUE_SIZE;wait++)
			task_msleep(1);
		check(virtio_le16_to_cpu(rx->avail->idx)==TEST_VNET_QUEUE_SIZE+1);
	}

	check(ethernet_xmit(dev,broadcast,TEST_PROTOCOL,payload,sizeof(payload))==0);
	check(virtio_le16_to_cpu(tx->avail->idx)==1&&tx->notifications!=0);
	head=virtio_le16_to_cpu(tx->avail->ring[0]);
	buffer=vnet_test_desc_buffer(tx,head,&size);
	check(buffer!=NULL&&size==TEST_VNET_HDR_LEN+ETH_ZLEN);
	if(buffer&&size==TEST_VNET_HDR_LEN+ETH_ZLEN){
		uint8_t zero[TEST_VNET_HDR_LEN]={0};
		ethernet_header*ethernet=(void*)(buffer+TEST_VNET_HDR_LEN);
		check(!memcmp(buffer,zero,sizeof(zero))&&
			!memcmp(ethernet->destination,broadcast,ETH_ALEN)&&
			!memcmp(ethernet->source,mac,ETH_ALEN));
		tx->used->ring[0].id=virtio_cpu_to_le32(head);
		tx->used->ring[0].len=0;
		tx->used->idx=virtio_cpu_to_le16(1);
		cache_wb_data(tx->used,sizeof(*tx->used)+sizeof(tx->used->ring[0]));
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
done:
	if(test.vdev.driver||test.vdev.queues)virtio_unregister_device(&test.vdev);
	if(failed)log_error("VirtIO net self-test: %d failures",failed);
	else log_info("VirtIO net self-test: all checks passed");
	#undef check
	return failed?EIO:0;
}
