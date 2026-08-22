/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Modern VirtIO network device. Checksum and GSO features remain disabled
 * until the network core has an offload ABI.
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
#include<kernel/soc/dma.h>
#include<kernel/net/ethernet.h>
#include<kernel/core/log.h>
#include<kernel/net/netdevice.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/virtio/virtio.h>
#include "virtio-net-private.h"

virtio_net*vnet_from_dev(net_device*dev){
	virtio_net**private=netdev_priv(dev);
	return private?*private:NULL;
}

static int vnet_link_up(virtio_net*net,bool*up){
	uint16_t status;
	if(unlikely(!net||!up))RET(EINVAL);
	*up=true;
	if(!(net->vdev->features&BIT(VIRTIO_NET_F_STATUS)))return 0;
	CHKRET(vnet_read_config(
		net->vdev,VNET_CONFIG_STATUS,&status,sizeof(status)
	));
	*up=(vnet_le16(status)&VIRTIO_NET_S_LINK_UP)!=0;
	return 0;
}

static void vnet_config_changed(virtio_device*vdev){
	virtio_net*net=vdev?vdev->driver_data:NULL;
	net_device*dev;
	uintn_t flags;
	bool admin_up,carrier,active;
	if(!net)return;
	flags=spinlock_lock_irqsave(&net->lock);
	dev=net->netdev;
	admin_up=net->admin_up&&!net->stopping;
	spinlock_unlock_irqrestore(&net->lock,flags);
	if(!dev||!admin_up)return;
	carrier=vnet_link_up(net,&active)==0&&active;
	flags=spinlock_lock_irqsave(&net->lock);
	active=net->netdev==dev&&net->admin_up&&!net->stopping;
	spinlock_unlock_irqrestore(&net->lock,flags);
	if(!active)return;
	(void)netdev_set_carrier(dev,carrier);
}

static int vnet_open(net_device*dev){
	virtio_net*net=vnet_from_dev(dev);
	uintn_t flags;
	bool carrier;
	int r;
	if(unlikely(!net))RET(ENODEV);
	flags=spinlock_lock_irqsave(&net->lock);
	if(net->stopping){
		spinlock_unlock_irqrestore(&net->lock,flags);
		RET(ENODEV);
	}
	net->admin_up=true;
	spinlock_unlock_irqrestore(&net->lock,flags);
	if((r=vnet_link_up(net,&carrier))!=0||
		(r=netdev_set_carrier(dev,carrier))!=0){
		flags=spinlock_lock_irqsave(&net->lock);
		net->admin_up=false;
		spinlock_unlock_irqrestore(&net->lock,flags);
		return r;
	}
	return 0;
}

static int vnet_stop(net_device*dev){
	virtio_net*net=vnet_from_dev(dev);
	uintn_t flags;
	if(unlikely(!net))RET(ENODEV);
	flags=spinlock_lock_irqsave(&net->lock);
	net->admin_up=false;
	spinlock_unlock_irqrestore(&net->lock,flags);
	return netdev_set_carrier(dev,false);
}

static void vnet_stop_worker(virtio_net*net){
	uintn_t flags;
	if(unlikely(!net))return;
	flags=spinlock_lock_irqsave(&net->lock);
	net->stopping=true;
	net->admin_up=false;
	wait_queue_wake_all(&net->rx_wait);
	spinlock_unlock_irqrestore(&net->lock,flags);
	if(net->rx_worker){
		(void)task_join(net->rx_worker,NULL);
		net->rx_worker=NULL;
	}
}

static int vnet_set_mtu(net_device*dev,uint32_t mtu){
	virtio_net*net=vnet_from_dev(dev);
	size_t payload_capacity;
	if(unlikely(!net))RET(ENODEV);
	if(unlikely(net->header_length>net->buffer_size))RET(EINVAL);
	payload_capacity=net->buffer_size-net->header_length;
	if(
		unlikely(
			payload_capacity<ETH_HLEN||mtu<ETH_MIN_MTU||mtu>ETH_MAX_MTU||
			(size_t)mtu>payload_capacity-ETH_HLEN
		)
	)RET(EINVAL);
	uintn_t flags=spinlock_lock_irqsave(&net->lock);
	net->mtu=(uint16_t)mtu;
	spinlock_unlock_irqrestore(&net->lock,flags);
	return 0;
}

static bool vnet_tx_reclaim(virtio_net*net){
	void*cookie;
	uint32_t used;
	uintn_t flags;
	bool handled=false;
	bool kick=false;
	flags=spinlock_lock_irqsave(&net->lock);
	while((cookie=virtio_queue_get_buf(net->txq,&used))!=NULL){
		vnet_buffer*buffer=cookie;
		(void)used;
		buffer->busy=false;
		handled=true;
	}
	if(handled&&net->tx_pending_kicks&&!net->stopping){
		net->tx_pending_kicks=0;
		kick=true;
	}
	spinlock_unlock_irqrestore(&net->lock,flags);
	/* A completion can race the producer after it stopped polling the
	 * available ring. Flush the deferred batch before waking transmitters. */
	if(kick)virtio_queue_kick(net->txq);
	if(handled&&net->netdev)(void)netdev_tx_wake(net->netdev);
	return handled;
}

static bool vnet_rx_complete(virtio_net*net){
	void*cookie;
	uint32_t used;
	uintn_t flags;
	bool handled=false;
	flags=spinlock_lock_irqsave(&net->lock);
	while((cookie=virtio_queue_get_buf(net->rxq,&used))!=NULL){
		vnet_buffer*buffer=cookie;
		if(buffer->completed)continue;
		buffer->used_length=used;
		buffer->completed=true;
		list_queue_push(&net->rx_completed,&buffer->node);
		handled=true;
	}
	spinlock_unlock_irqrestore(&net->lock,flags);
	if(handled)wait_queue_wake_all(&net->rx_wait);
	return handled;
}

static vnet_buffer*vnet_rx_next_locked(virtio_net*net){
	list*node=list_queue_pop(&net->rx_completed);
	if(!node)return NULL;
	container_val(buffer,node,vnet_buffer,node);
	buffer->completed=false;
	return buffer;
}

static int vnet_rx_replenish(virtio_net*net,vnet_buffer*buffer){
	uintn_t flags;
	int r;
	bool warned=false;
	bool kick;
	for(;;){
		flags=spinlock_lock_irqsave(&net->lock);
		if(net->stopping){
			spinlock_unlock_irqrestore(&net->lock,flags);
			return ECANCELED;
		}
		spinlock_unlock_irqrestore(&net->lock,flags);
		r=virtio_queue_add(
			net->rxq,
			&(virtio_sg){
				.addr=buffer->data,
				.length=buffer->size,
				.device_writes=true,
				.dma=buffer->dma,
				.dma_mapped=true,
			},
			1,buffer
		);
		if(!r){
			flags=spinlock_lock_irqsave(&net->lock);
			net->rx_pending_kicks++;
			kick=net->rx_pending_kicks>=VNET_RX_KICK_BATCH;
			if(kick)net->rx_pending_kicks=0;
			spinlock_unlock_irqrestore(&net->lock,flags);
			if(kick)virtio_queue_kick(net->rxq);
			return 0;
		}
		if(r!=ENOSPC)return r;
		if(!warned){
			log_warn(
				"%s: RX refill delayed: %s",
				net->netdev?net->netdev->name:"virtio-net",strerror(r)
			);
			warned=true;
		}
		/* A missed queue interrupt can leave used buffers pending while the
		 * available ring appears full.  Harvest completions before sleeping so
		 * refill does not depend on a notification that may never arrive. */
		if(vnet_rx_complete(net))continue;
		(void)wait_queue_wait_timeout(&net->rx_wait,1);
	}
}

static int vnet_rx_worker(void*arg){
	virtio_net*net=arg;
	vnet_buffer*fragments[VNET_QUEUE_MAX];
	vnet_buffer*buffer;
	const uint8_t*packet;
	uint32_t used;
	uint16_t mtu,fragment_count;
	size_t header_length;
	size_t length;
	unsigned count;
	uintn_t flags;
	bool deliver;
	int r;
	for(;;){
		flags=spinlock_lock_irqsave(&net->lock);
		while(!(buffer=vnet_rx_next_locked(net))&&!net->stopping){
			if(net->rx_pending_kicks){
				net->rx_pending_kicks=0;
				spinlock_unlock_irqrestore(&net->lock,flags);
				virtio_queue_kick(net->rxq);
				flags=spinlock_lock_irqsave(&net->lock);
				continue;
			}
			r=wait_queue_wait_guarded_irqsave_timeout(
				&net->rx_wait,&net->lock,&flags,10
			);
			if(r==ETIMEDOUT){
				spinlock_unlock_irqrestore(&net->lock,flags);
				/* A missed MSI-X notification must not strand completed RX
				 * descriptors. Polling is only the recovery path; normal
				 * traffic is still drained by vnet_irq(). */
				(void)vnet_rx_complete(net);
				/* TX backpressure prevents callers from entering the driver
				 * again, so also poll completions when its notification is
				 * missing and wake a stopped queue. */
				(void)vnet_tx_reclaim(net);
				flags=spinlock_lock_irqsave(&net->lock);
				continue;
			}
			if(r){
				spinlock_unlock_irqrestore(&net->lock,flags);
				return r;
			}
		}
		if(net->stopping){
			spinlock_unlock_irqrestore(&net->lock,flags);
			break;
		}
		used=buffer->used_length;
		deliver=net->admin_up;
		mtu=net->mtu;
		header_length=net->header_length;
		fragment_count=1;
		if(net->mergeable_rx&&used>=header_length)
			fragment_count=vnet_le16(((virtio_net_hdr*)buffer->data)->num_buffers);
		if(!fragment_count||fragment_count>net->rx_count){
			fragment_count=1;
			deliver=false;
		}
		fragments[0]=buffer;
		count=1;
		while(count<fragment_count){
			if(!(fragments[count]=vnet_rx_next_locked(net))){
				deliver=false;
				break;
			}
			count++;
		}
		spinlock_unlock_irqrestore(&net->lock,flags);
		packet=buffer->data+header_length;
		length=used>=header_length&&used<=buffer->size?
			(size_t)used-header_length:0;
		if(count>1){
			if(length<=net->rx_frame_size)
				memcpy(net->rx_frame,packet,length);
			else deliver=false;
			for(unsigned i=1;i<count;i++){
				used=fragments[i]->used_length;
				if(
					used>fragments[i]->size||
					used>net->rx_frame_size-length
				){
					deliver=false;
					continue;
				}
				memcpy(net->rx_frame+length,fragments[i]->data,used);
				length+=used;
			}
			packet=net->rx_frame;
		}
		if(deliver&&length>=ETH_HLEN&&length<=(size_t)mtu+ETH_HLEN)
			(void)ethernet_receive(net->netdev,packet,length);
		for(unsigned i=0;i<count;i++){
			memzero(fragments[i]->data,header_length);
			flags=spinlock_lock_irqsave(&net->lock);
			if(net->stopping){
				spinlock_unlock_irqrestore(&net->lock,flags);
				return 0;
			}
			spinlock_unlock_irqrestore(&net->lock,flags);
			r=vnet_rx_replenish(net,fragments[i]);
			if(r)break;
		}
		if(r){
			if(r!=ECANCELED){
				flags=spinlock_lock_irqsave(&net->lock);
				net->stopping=true;
				net->admin_up=false;
				wait_queue_wake_all(&net->rx_wait);
				spinlock_unlock_irqrestore(&net->lock,flags);
				(void)netdev_set_carrier(net->netdev,false);
			}
			break;
		}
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
	size_t header_length;
	size_t free_count;
	uintn_t flags;
	uint16_t mtu;
	bool kick=false;
	int r;
	if(unlikely(!net||!packet||length<ETH_HLEN))RET(EINVAL);
	(void)vnet_tx_reclaim(net);
	flags=spinlock_lock_irqsave(&net->lock);
	mtu=net->mtu;
	if(unlikely(length>(size_t)mtu+ETH_HLEN)){
		spinlock_unlock_irqrestore(&net->lock,flags);
		RET(EINVAL);
	}
	if(net->stopping||!net->admin_up){
		spinlock_unlock_irqrestore(&net->lock,flags);
		RET(ENETDOWN);
	}
	uint16_t index=net->tx_scan;
	if(index>=net->tx_count)index=0;
	for(uint16_t i=0;i<net->tx_count;i++){
		vnet_buffer*buffer=&net->tx[index];
		index++;
		if(index==net->tx_count)index=0;
		if(!buffer->busy){
			selected=buffer;
			net->tx_scan=index;
			break;
		}
	}
	if(!selected){
		(void)netdev_tx_stop(dev);
		spinlock_unlock_irqrestore(&net->lock,flags);
		RET(EAGAIN);
	}
	selected->busy=true;
	header_length=net->header_length;
	spinlock_unlock_irqrestore(&net->lock,flags);
	header=(virtio_net_hdr*)selected->data;
	memzero(header,header_length);
	memcpy(selected->data+header_length,packet,length);
	sg=(virtio_sg){
		.addr=selected->data,
		.length=header_length+length,
		.device_writes=false,
		.dma=selected->dma,
		.dma_mapped=true,
	};
	r=virtio_queue_add(net->txq,&sg,1,selected);
	if(!r){
		flags=spinlock_lock_irqsave(&net->lock);
		net->tx_pending_kicks++;
		free_count=virtio_queue_num_free(net->txq);
		kick=net->tx_pending_kicks>=VNET_TX_KICK_BATCH||
			free_count==(size_t)net->tx_count-1U||!free_count;
		if(kick)net->tx_pending_kicks=0;
		spinlock_unlock_irqrestore(&net->lock,flags);
		if(kick)virtio_queue_kick(net->txq);
	}
	if(r){
		flags=spinlock_lock_irqsave(&net->lock);
		selected->busy=false;
		if(r==ENOSPC)(void)netdev_tx_stop(dev);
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
	.set_rx_mode=vnet_set_rx_mode,
};

static int vnet_probe(virtio_device*vdev){
	virtio_net*net;
	net_device*dev=NULL;
	uint8_t mac[ETH_ALEN];
	uint16_t mtu=VNET_DEFAULT_MTU,rx_size,tx_size,ctrl_size=0;
	int r;
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_NET))RET(EINVAL);
	if(unlikely(!(net=zalloc(sizeof(*net)))))RET(ENOMEM);
	spinlock_init(&net->lock);
	mutex_init(&net->ctrl_lock,"virtio-net-control");
	net->rx_wait=(wait_queue)wait_queue_initiator("virtio-net-rx");
	net->rx_completed=(list_queue)list_queue_initiator;
	net->vdev=vdev;
	vdev->driver_data=net;
	vdev->config_changed=vnet_config_changed;
	r=virtio_negotiate_features(
		vdev,
		BIT(VIRTIO_NET_F_MAC)|BIT(VIRTIO_NET_F_MTU)|BIT(VIRTIO_NET_F_MRG_RXBUF)|BIT(VIRTIO_NET_F_STATUS)|
		BIT(VIRTIO_NET_F_CTRL_VQ)|BIT(VIRTIO_NET_F_CTRL_RX)|BIT(VIRTIO_NET_F_CTRL_MAC_ADDR)
	);
	if(unlikely(r!=0))goto fail;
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
	rx_size=vnet_queue_size(vdev,0);
	tx_size=vnet_queue_size(vdev,1);
	if(vdev->features&BIT(VIRTIO_NET_F_CTRL_VQ))ctrl_size=vnet_queue_size(vdev,2);
	if(
		rx_size<2||tx_size<2||
		((vdev->features&BIT(VIRTIO_NET_F_CTRL_VQ))&&(ctrl_size<3))
	){
		r=ENOSPC;
		goto fail;
	}
	net->rxq=virtio_queue_create(vdev,0,rx_size);
	if(net->rxq)net->txq=virtio_queue_create(vdev,1,tx_size);
	if(net->txq&&ctrl_size)net->ctrlq=virtio_queue_create(vdev,2,ctrl_size);
	if(
		!net->rxq||!net->txq||
		((vdev->features&BIT(VIRTIO_NET_F_CTRL_VQ))&&!net->ctrlq)
	){
		r=errno?:ENOMEM;
		goto fail_queue;
	}
	net->mergeable_rx=(vdev->features&BIT(VIRTIO_NET_F_MRG_RXBUF))!=0;
	net->header_length=net->mergeable_rx||
		(vdev->features&BIT(VIRTIO_F_VERSION_1))?VNET_MRG_HDR_LEN:VNET_HDR_LEN;
	net->rx_count=rx_size;
	net->tx_count=tx_size;
	net->buffer_size=net->header_length+(size_t)mtu+ETH_HLEN;
	net->rx_frame_size=(size_t)mtu+ETH_HLEN;
	net->rx_frame=malloc(net->rx_frame_size);
	if(unlikely(!net->rx_frame)){
		r=ENOMEM;
		goto fail_queue;
	}
	r=vnet_alloc_buffers(net,&net->rx,net->rx_count);
	if(!r)r=vnet_alloc_buffers(net,&net->tx,net->tx_count);
	if(r)goto fail_queue;
	virtio_queue_set_callback(net->rxq,vnet_irq);
	virtio_queue_set_callback(net->txq,vnet_irq);
	for(uint16_t i=0;i<net->rx_count;i++){
		virtio_sg sg={
			.addr=net->rx[i].data,
			.length=net->rx[i].size,
			.device_writes=true,
			.dma=net->rx[i].dma,
			.dma_mapped=true,
		};
		memzero(net->rx[i].data,net->header_length);
		if((r=virtio_queue_add(net->rxq,&sg,1,&net->rx[i]))!=0)goto fail_queue;
	}
	/* Make the initial receive buffers visible to the device.  Without this
	 * notification a device may not inspect the available ring until the first
	 * refill, leaving all host-to-guest traffic stranded. */
	virtio_queue_kick(net->rxq);
	memcpy(net->mac,mac,sizeof(net->mac));
	net->mtu=mtu;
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
	net->rx_worker=task_create_kernel_ex("virtio-net-rx",vnet_rx_worker,net,TASK_PRIORITY_DEFAULT,false);
	if(unlikely(!net->rx_worker)){
		r=errno?:ENOMEM;
		goto fail_netdev;
	}
	if(unlikely((r=task_start(net->rx_worker))!=0)){
		task_free(net->rx_worker);
		net->rx_worker=NULL;
		goto fail_netdev;
	}
	if((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0)goto fail_netdev;
	if((r=netdev_set_up(dev,true))!=0)goto fail_netdev;
	virtio_queue_kick(net->rxq);
	log_info(
		"%s: VirtIO network device %02x:%02x:%02x:%02x:%02x:%02x",
		dev->name,mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]
	);
	return 0;
fail_netdev:
	/* Probe failure is not routed through virtio_unregister_device(), so
	 * quiesce transport callbacks before releasing the private state. */
	vdev->config_changed=NULL;
	__atomic_store_n(&vdev->removing,true,__ATOMIC_RELEASE);
	vnet_stop_worker(net);
	virtio_synchronize_interrupts(vdev);
	if(dev->registered)netdev_unregister(dev);
fail_dev:
	netdev_put(dev);
	net->netdev=NULL;
fail_queue:
	virtio_reset_device(vdev);
	if(net->ctrlq)virtio_queue_delete(net->ctrlq);
	if(net->txq)virtio_queue_delete(net->txq);
	if(net->rxq)virtio_queue_delete(net->rxq);
	vnet_free_buffers(net,net->tx,net->tx_count);
	vnet_free_buffers(net,net->rx,net->rx_count);
	free(net->rx_frame);
fail:
	vdev->config_changed=NULL;
	vdev->driver_data=NULL;
	free(net);
	return r;
}

static void vnet_remove(virtio_device*vdev){
	virtio_net*net=vdev?vdev->driver_data:NULL;
	if(!net)return;
	vdev->config_changed=NULL;
	vnet_stop_worker(net);
	if(net->netdev){
		if(net->netdev->registered)netdev_unregister(net->netdev);
	}
	virtio_reset_device(vdev);
	if(net->netdev){
		netdev_put(net->netdev);
		net->netdev=NULL;
	}
	if(net->ctrlq)virtio_queue_delete(net->ctrlq);
	if(net->txq)virtio_queue_delete(net->txq);
	if(net->rxq)virtio_queue_delete(net->rxq);
	vnet_free_buffers(net,net->tx,net->tx_count);
	vnet_free_buffers(net,net->rx,net->rx_count);
	free(net->rx_frame);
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
	.features=BIT(VIRTIO_NET_F_MAC)|BIT(VIRTIO_NET_F_MTU)|BIT(VIRTIO_NET_F_MRG_RXBUF)|BIT(VIRTIO_NET_F_STATUS)|BIT(VIRTIO_NET_F_CTRL_VQ)|
		BIT(VIRTIO_NET_F_CTRL_RX)|BIT(VIRTIO_NET_F_CTRL_MAC_ADDR),
	.probe=vnet_probe,
	.remove=vnet_remove,
};

static void vnet_register(void){
	int r=virtio_register_driver(&vnet_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-net: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(vnet_register);
