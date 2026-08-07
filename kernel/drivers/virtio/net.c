/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Minimal modern VirtIO network device.  The driver deliberately leaves
 * checksum, GSO, control and mergeable-buffer features disabled: the network
 * core currently consumes complete Ethernet frames and has no offload ABI.
 */

#define TAG "virtio-net"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<net/if_arp.h>
#include<linux/if_ether.h>
#include<kernel/dma.h>
#include<kernel/ethernet.h>
#include<kernel/log.h>
#include<kernel/netdevice.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/ipv4.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/virtio.h>

#define VIRTIO_ID_NET 1
#define VIRTIO_NET_F_MAC 5
#define VIRTIO_NET_F_MTU 3

/* The modern VERSION_1 header includes num_buffers, even without MRG_RXBUF. */
#define VNET_HDR_LEN 12U
#define VNET_QUEUE_MAX 64U
#define VNET_DEFAULT_MTU ETH_DATA_LEN

typedef struct virtio_net_hdr{
	uint8_t flags;
	uint8_t gso_type;
	uint16_t hdr_len;
	uint16_t gso_size;
	uint16_t csum_start;
	uint16_t csum_offset;
	uint16_t num_buffers;
}cdecl_attr_packed virtio_net_hdr;

typedef struct vnet_buffer{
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
	net_device*netdev;
	spinlock lock;
	vnet_buffer*rx;
	vnet_buffer*tx;
	uint16_t rx_count;
	uint16_t tx_count;
	uint16_t mtu;
	size_t buffer_size;
	uint8_t mac[ETH_ALEN];
	wait_queue rx_wait;
	task*rx_worker;
	bool stopping;
}virtio_net;

static_assert(sizeof(virtio_net_hdr)==VNET_HDR_LEN,
	"VirtIO net header layout mismatch");

static uint16_t vnet_le16(uint16_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static void vnet_make_local_mac(uint8_t mac[ETH_ALEN]){
	static uint32_t sequence=1;
	uint32_t value=sequence++;
	mac[0]=0x02;
	mac[1]=0x00;
	mac[2]=0x00;
	mac[3]=(uint8_t)(value>>16);
	mac[4]=(uint8_t)(value>>8);
	mac[5]=(uint8_t)value;
}

static virtio_net*vnet_from_dev(net_device*dev){
	virtio_net**private=netdev_priv(dev);
	return private?*private:NULL;
}

static int vnet_open(net_device*dev){
	return netdev_set_carrier(dev,true);
}

static int vnet_stop(net_device*dev){
	return netdev_set_carrier(dev,false);
}

static int vnet_set_mtu(net_device*dev,uint32_t mtu){
	virtio_net*net=vnet_from_dev(dev);
	if(unlikely(!net||mtu<ETH_MIN_MTU||mtu>ETH_MAX_MTU||
		mtu>net->buffer_size-VNET_HDR_LEN-ETH_HLEN))RET(EINVAL);
	net->mtu=(uint16_t)mtu;
	return 0;
}

static int vnet_set_mac_address(net_device*dev,const void*address,size_t length){
	virtio_net*net=vnet_from_dev(dev);
	const uint8_t*mac=address;
	if(unlikely(!net||!mac||length!=ETH_ALEN||
		!ethernet_address_valid(mac)))RET(EADDRNOTAVAIL);
	memcpy(net->mac,mac,ETH_ALEN);
	return 0;
}

static bool vnet_tx_reclaim(virtio_net*net){
	void*cookie;
	uint32_t used;
	uintn_t flags;
	bool handled=false;
	while((cookie=virtio_queue_get_buf(net->txq,&used))!=NULL){
		vnet_buffer*buffer=cookie;
		(void)used;
		flags=spinlock_lock_irqsave(&net->lock);
		buffer->busy=false;
		spinlock_unlock_irqrestore(&net->lock,flags);
		handled=true;
	}
	return handled;
}

static bool vnet_rx_complete(virtio_net*net){
	void*cookie;
	uint32_t used;
	uintn_t flags;
	bool handled=false;
	while((cookie=virtio_queue_get_buf(net->rxq,&used))!=NULL){
		vnet_buffer*buffer=cookie;
		flags=spinlock_lock_irqsave(&net->lock);
		buffer->used_length=used;
		buffer->completed=true;
		wait_queue_wake_all(&net->rx_wait);
		spinlock_unlock_irqrestore(&net->lock,flags);
		handled=true;
	}
	return handled;
}

static vnet_buffer*vnet_rx_next_locked(virtio_net*net){
	for(uint16_t i=0;i<net->rx_count;i++)if(net->rx[i].completed){
		net->rx[i].completed=false;
		return &net->rx[i];
	}
	return NULL;
}

static int vnet_rx_worker(void*arg){
	virtio_net*net=arg;
	vnet_buffer*buffer;
	uint32_t used;
	uintn_t flags;
	int r;
	for(;;){
		flags=spinlock_lock_irqsave(&net->lock);
		while(!(buffer=vnet_rx_next_locked(net))&&!net->stopping)
			if((r=wait_queue_wait_guarded_irqsave(
				&net->rx_wait,&net->lock,&flags
			))!=0){
				spinlock_unlock_irqrestore(&net->lock,flags);
				return r;
			}
		if(net->stopping){spinlock_unlock_irqrestore(&net->lock,flags);break;}
		used=buffer->used_length;
		spinlock_unlock_irqrestore(&net->lock,flags);
		if(used>=VNET_HDR_LEN){
			size_t length=(size_t)used-VNET_HDR_LEN;
			if(length>=ETH_HLEN&&length<=net->buffer_size-VNET_HDR_LEN)
				(void)ethernet_receive(net->netdev,buffer->data+VNET_HDR_LEN,length);
		}
		memzero(buffer->data,VNET_HDR_LEN);
		flags=spinlock_lock_irqsave(&net->lock);
		if(net->stopping){
			spinlock_unlock_irqrestore(&net->lock,flags);
			break;
		}
		spinlock_unlock_irqrestore(&net->lock,flags);
		if((r=virtio_queue_add(net->rxq,&(virtio_sg){
			.addr=buffer->data,.length=buffer->size,.device_writes=true,
		},1,buffer))!=0){
			log_warn("%s: failed to replenish RX buffer: %s",
				net->netdev?net->netdev->name:"virtio-net",strerror(r));
			continue;
		}
		virtio_queue_kick(net->rxq);
	}
	return 0;
}

static bool vnet_irq(virtio_queue*vq){
	virtio_net*net=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	if(unlikely(!net))return false;
	if(vq==net->rxq)return vnet_rx_complete(net);
	if(vq==net->txq)return vnet_tx_reclaim(net);
	return false;
}

static int vnet_start_xmit(net_device*dev,const void*packet,size_t length){
	virtio_net*net=vnet_from_dev(dev);
	vnet_buffer*selected=NULL;
	virtio_net_hdr*header;
	virtio_sg sg;
	uintn_t flags;
	int r;
	if(unlikely(!net||!packet||length<ETH_HLEN||
		length>(size_t)net->mtu+ETH_HLEN))RET(EINVAL);
	(void)vnet_tx_reclaim(net);
	flags=spinlock_lock_irqsave(&net->lock);
	for(uint16_t i=0;i<net->tx_count;i++)
		if(!net->tx[i].busy){selected=&net->tx[i];break;}
	if(!selected){spinlock_unlock_irqrestore(&net->lock,flags);RET(ENOSPC);}
	selected->busy=true;
	spinlock_unlock_irqrestore(&net->lock,flags);
	header=(virtio_net_hdr*)selected->data;
	memzero(header,sizeof(*header));
	memcpy(selected->data+VNET_HDR_LEN,packet,length);
	sg=(virtio_sg){
		.addr=selected->data,.length=VNET_HDR_LEN+length,
		.device_writes=false,
	};
	r=virtio_queue_add(net->txq,&sg,1,selected);
	if(!r)virtio_queue_kick(net->txq);
	if(r){
		flags=spinlock_lock_irqsave(&net->lock);
		selected->busy=false;
		spinlock_unlock_irqrestore(&net->lock,flags);
	}
	return r;
}

static const net_device_ops vnet_ops={
	.open=vnet_open,
	.stop=vnet_stop,
	.start_xmit=vnet_start_xmit,
	.set_mtu=vnet_set_mtu,
	.set_mac_address=vnet_set_mac_address,
};

static uint16_t vnet_queue_size(virtio_device*vdev,uint16_t index){
	uint16_t size=vdev->ops->get_queue_size(vdev,index);
	uint16_t selected=1;
	if(size>VNET_QUEUE_MAX)size=VNET_QUEUE_MAX;
	while((uint16_t)(selected<<1)<=size)selected<<=1;
	return selected;
}

static int vnet_alloc_buffers(virtio_net*net,vnet_buffer**out,uint16_t count){
	vnet_buffer*buffers;
	if(unlikely(!out||!count))RET(EINVAL);
	if(unlikely(!(buffers=zalloc(sizeof(*buffers)*count))))RET(ENOMEM);
	for(uint16_t i=0;i<count;i++){
		buffers[i].size=net->buffer_size;
		buffers[i].data=dma_alloc_coherent(net->vdev->dev,buffers[i].size,
			&buffers[i].dma);
		if(!buffers[i].data){
			for(uint16_t j=0;j<i;j++)dma_free_coherent(net->vdev->dev,
				buffers[j].size,buffers[j].data,buffers[j].dma);
			free(buffers);
			RET(ENOMEM);
		}
	}
	*out=buffers;
	return 0;
}

static void vnet_free_buffers(virtio_net*net,vnet_buffer*buffers,uint16_t count){
	if(!buffers)return;
	for(uint16_t i=0;i<count;i++)if(buffers[i].data)
		dma_free_coherent(net->vdev->dev,buffers[i].size,buffers[i].data,buffers[i].dma);
	free(buffers);
}

static int vnet_read_config(virtio_device*vdev,size_t off,void*buf,size_t len){
	if(unlikely(!vdev->ops->read_config))RET(ENOTSUP);
	return vdev->ops->read_config(vdev,off,buf,len);
}

static int vnet_probe(virtio_device*vdev){
	virtio_net*net;
	net_device*dev=NULL;
	uint8_t mac[ETH_ALEN];
	uint16_t mtu=VNET_DEFAULT_MTU,rx_size,tx_size;
	int r;
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_NET))RET(EINVAL);
	if(unlikely(!(net=zalloc(sizeof(*net)))))RET(ENOMEM);
	spinlock_init(&net->lock);
	net->rx_wait=(wait_queue)wait_queue_initiator("virtio-net-rx");
	net->vdev=vdev,vdev->driver_data=net;
	if(unlikely((r=virtio_negotiate_features(vdev,
		BIT(VIRTIO_NET_F_MAC)|BIT(VIRTIO_NET_F_MTU)))!=0))goto fail;
	memzero(mac,sizeof(mac));
	if(vdev->features&BIT(VIRTIO_NET_F_MAC)){
		if((r=vnet_read_config(vdev,0,mac,sizeof(mac)))!=0)goto fail;
		if(!ethernet_address_valid(mac)){
			log_warn("virtio-net: device supplied an invalid MAC address");
			vnet_make_local_mac(mac);
		}
	}else vnet_make_local_mac(mac);
	if(vdev->features&BIT(VIRTIO_NET_F_MTU)){
		uint16_t configured;
		if((r=vnet_read_config(vdev,10,&configured,sizeof(configured)))!=0)goto fail;
		configured=vnet_le16(configured);
		if(configured>=ETH_MIN_MTU&&configured<=ETH_MAX_MTU)mtu=configured;
	}
	rx_size=vnet_queue_size(vdev,0),tx_size=vnet_queue_size(vdev,1);
	if(rx_size<2||tx_size<2){r=ENOSPC;goto fail;}
	if(!(net->rxq=virtio_queue_create(vdev,0,rx_size))||
		!(net->txq=virtio_queue_create(vdev,1,tx_size))){r=errno?:ENOMEM;goto fail_queue;}
	net->rx_count=rx_size,net->tx_count=tx_size;
	net->buffer_size=VNET_HDR_LEN+(size_t)mtu+ETH_HLEN;
	if((r=vnet_alloc_buffers(net,&net->rx,net->rx_count))!=0||
		(r=vnet_alloc_buffers(net,&net->tx,net->tx_count))!=0)goto fail_queue;
	virtio_queue_set_callback(net->rxq,vnet_irq);
	virtio_queue_set_callback(net->txq,vnet_irq);
	for(uint16_t i=0;i<net->rx_count;i++){
		memzero(net->rx[i].data,VNET_HDR_LEN);
		if((r=virtio_queue_add(net->rxq,&(virtio_sg){
			.addr=net->rx[i].data,.length=net->rx[i].size,.device_writes=true,
		},1,&net->rx[i]))!=0)goto fail_queue;
	}
	memcpy(net->mac,mac,sizeof(net->mac)),net->mtu=mtu;
	if(unlikely(!(dev=netdev_alloc(sizeof(virtio_net*),"eth%d",&vnet_ops)))){
		r=ENOMEM;
		goto fail_queue;
	}
	*(virtio_net**)netdev_priv(dev)=net;
	dev->parent=vdev->dev;
	dev->type=ARPHRD_ETHER;
	dev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	if((r=netdev_set_address(dev,mac,ETH_ALEN))!=0)goto fail_dev;
	dev->mtu=mtu;
	if((r=netdev_register(dev))!=0)goto fail_dev;
	net->netdev=dev;
	if((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0)goto fail_netdev;
	if((r=netdev_set_up(dev,true))!=0)goto fail_netdev;
	if(unlikely(!(net->rx_worker=task_create_kernel_ex(
		"virtio-net-rx",vnet_rx_worker,net,TASK_PRIORITY_DEFAULT,false
	)))){r=errno?:ENOMEM;goto fail_netdev;}
	if(unlikely((r=task_start(net->rx_worker))!=0)){
		task_free(net->rx_worker);
		net->rx_worker=NULL;
		goto fail_netdev;
	}
	virtio_queue_kick(net->rxq);
	log_info("%s: VirtIO network device %02x:%02x:%02x:%02x:%02x:%02x",
		dev->name,mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
	return 0;
fail_netdev:
	if(dev->registered)netdev_unregister(dev);
fail_dev:
	netdev_put(dev);
	net->netdev=NULL;
fail_queue:
	virtio_reset_device(vdev);
	if(net->txq)virtio_queue_delete(net->txq);
	if(net->rxq)virtio_queue_delete(net->rxq);
	vnet_free_buffers(net,net->tx,net->tx_count);
	vnet_free_buffers(net,net->rx,net->rx_count);
fail:
	vdev->driver_data=NULL;
	free(net);
	return r;
}

static void vnet_remove(virtio_device*vdev){
	virtio_net*net=vdev?vdev->driver_data:NULL;
	uintn_t flags;
	if(!net)return;
	flags=spinlock_lock_irqsave(&net->lock);
	net->stopping=true;
	wait_queue_wake_all(&net->rx_wait);
	spinlock_unlock_irqrestore(&net->lock,flags);
	if(net->rx_worker){
		(void)task_join(net->rx_worker,NULL);
		net->rx_worker=NULL;
	}
	if(net->netdev){
		ipv4_device_cleanup(net->netdev);
		if(net->netdev->registered)netdev_unregister(net->netdev);
	}
	virtio_reset_device(vdev);
	if(net->netdev){
		netdev_put(net->netdev);
		net->netdev=NULL;
	}
	if(net->txq)virtio_queue_delete(net->txq);
	if(net->rxq)virtio_queue_delete(net->rxq);
	vnet_free_buffers(net,net->tx,net->tx_count);
	vnet_free_buffers(net,net->rx,net->rx_count);
	vdev->driver_data=NULL;
	free(net);
}

static const virtio_device_id vnet_ids[]={
	{VIRTIO_ID_NET,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver vnet_driver={
	.name="virtio-net",
	.ids=vnet_ids,
	.features=BIT(VIRTIO_NET_F_MAC)|BIT(VIRTIO_NET_F_MTU),
	.probe=vnet_probe,
	.remove=vnet_remove,
};

static void vnet_register(void){
	int r=virtio_register_driver(&vnet_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-net: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(vnet_register);
