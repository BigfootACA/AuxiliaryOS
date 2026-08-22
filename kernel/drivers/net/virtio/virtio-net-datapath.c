/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * VirtIO network receive and transmit queue-pair data path.
 */

#define TAG "virtio-net"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<linux/if_ether.h>
#include<kernel/net/ethernet.h>
#include<kernel/core/log.h>
#include<kernel/net/netdevice.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/virtio/virtio.h>
#include "virtio-net-private.h"

static bool vnet_tx_reclaim(vnet_queue_pair*pair){
	virtio_net*net=pair->net;
	void*cookie;
	uint32_t used;
	uintn_t flags;
	bool handled=false;
	bool kick=false;
	flags=spinlock_lock_irqsave(&pair->lock);
	while((cookie=virtio_queue_get_buf(pair->txq,&used))!=NULL){
		vnet_buffer*buffer=cookie;
		(void)used;
		buffer->busy=false;
		handled=true;
	}
	if(handled&&pair->tx_pending_kicks&&!pair->stopping){
		pair->tx_pending_kicks=0;
		kick=true;
	}
	spinlock_unlock_irqrestore(&pair->lock,flags);
	/* A completion can race the producer after it stopped polling the
	 * available ring. Flush the deferred batch before waking transmitters. */
	if(kick)virtio_queue_kick(pair->txq);
	if(handled&&net->netdev)(void)netdev_tx_wake(net->netdev);
	return handled;
}

static bool vnet_rx_complete(vnet_queue_pair*pair){
	void*cookie;
	uint32_t used;
	uintn_t flags;
	bool handled=false;
	flags=spinlock_lock_irqsave(&pair->lock);
	while((cookie=virtio_queue_get_buf(pair->rxq,&used))!=NULL){
		vnet_buffer*buffer=cookie;
		if(buffer->completed)continue;
		buffer->used_length=used;
		buffer->completed=true;
		list_queue_push(&pair->rx_completed,&buffer->node);
		handled=true;
	}
	spinlock_unlock_irqrestore(&pair->lock,flags);
	if(handled)wait_queue_wake_all(&pair->rx_wait);
	return handled;
}

static vnet_buffer*vnet_rx_next_locked(vnet_queue_pair*pair){
	list*node=list_queue_pop(&pair->rx_completed);
	if(!node)return NULL;
	container_val(buffer,node,vnet_buffer,node);
	buffer->completed=false;
	return buffer;
}

static int vnet_rx_replenish(vnet_queue_pair*pair,vnet_buffer*buffer){
	virtio_net*net=pair->net;
	uintn_t flags;
	int r;
	bool warned=false;
	bool kick;
	for(;;){
		flags=spinlock_lock_irqsave(&pair->lock);
		if(pair->stopping){
			spinlock_unlock_irqrestore(&pair->lock,flags);
			return ECANCELED;
		}
		spinlock_unlock_irqrestore(&pair->lock,flags);
		r=virtio_queue_add(
			pair->rxq,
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
			flags=spinlock_lock_irqsave(&pair->lock);
			pair->rx_pending_kicks++;
			kick=pair->rx_pending_kicks>=VNET_RX_KICK_BATCH;
			if(kick)pair->rx_pending_kicks=0;
			spinlock_unlock_irqrestore(&pair->lock,flags);
			if(kick)virtio_queue_kick(pair->rxq);
			return 0;
		}
		if(r!=ENOSPC)return r;
		if(!warned){
			log_warn(
				"%s: RX queue %u refill delayed: %s",
				net->netdev?net->netdev->name:"virtio-net",pair->index,strerror(r)
			);
			warned=true;
		}
		/* A missed queue interrupt can leave used buffers pending while the
		 * available ring appears full. Harvest completions before sleeping. */
		if(vnet_rx_complete(pair))continue;
		(void)wait_queue_wait_timeout(&pair->rx_wait,1);
	}
}

static void vnet_stop_datapath(virtio_net*net){
	uintn_t flags;
	flags=spinlock_lock_irqsave(&net->lock);
	net->stopping=true;
	net->admin_up=false;
	spinlock_unlock_irqrestore(&net->lock,flags);
	for(uint16_t i=0;i<net->pair_count;i++){
		vnet_queue_pair*pair=&net->pairs[i];
		flags=spinlock_lock_irqsave(&pair->lock);
		pair->stopping=true;
		wait_queue_wake_all(&pair->rx_wait);
		spinlock_unlock_irqrestore(&pair->lock,flags);
	}
	if(net->netdev)(void)netdev_set_carrier(net->netdev,false);
}

int vnet_rx_worker(void*arg){
	vnet_queue_pair*pair=arg;
	virtio_net*net=pair->net;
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
	int r=0;
	for(;;){
		flags=spinlock_lock_irqsave(&pair->lock);
		while(!(buffer=vnet_rx_next_locked(pair))&&!pair->stopping){
			if(pair->rx_pending_kicks){
				pair->rx_pending_kicks=0;
				spinlock_unlock_irqrestore(&pair->lock,flags);
				virtio_queue_kick(pair->rxq);
				flags=spinlock_lock_irqsave(&pair->lock);
				continue;
			}
			r=wait_queue_wait_guarded_irqsave_timeout(
				&pair->rx_wait,&pair->lock,&flags,10
			);
			if(r==ETIMEDOUT){
				spinlock_unlock_irqrestore(&pair->lock,flags);
				/* Queue polling is only a recovery path for missed notifications. */
				(void)vnet_rx_complete(pair);
				(void)vnet_tx_reclaim(pair);
				flags=spinlock_lock_irqsave(&pair->lock);
				continue;
			}
			if(r){
				spinlock_unlock_irqrestore(&pair->lock,flags);
				return r;
			}
		}
		if(pair->stopping){
			spinlock_unlock_irqrestore(&pair->lock,flags);
			break;
		}
		used=buffer->used_length;
		fragment_count=1;
		if(net->mergeable_rx&&used>=net->header_length)
			fragment_count=vnet_le16(((virtio_net_hdr*)buffer->data)->num_buffers);
		if(!fragment_count||fragment_count>pair->rx_count){
			fragment_count=1;
			deliver=false;
		}else deliver=true;
		fragments[0]=buffer;
		count=1;
		while(count<fragment_count){
			if(!(fragments[count]=vnet_rx_next_locked(pair))){
				deliver=false;
				break;
			}
			count++;
		}
		spinlock_unlock_irqrestore(&pair->lock,flags);
		flags=spinlock_lock_irqsave(&net->lock);
		deliver=deliver&&net->admin_up&&!net->stopping;
		mtu=net->mtu;
		header_length=net->header_length;
		spinlock_unlock_irqrestore(&net->lock,flags);
		packet=buffer->data+header_length;
		length=used>=header_length&&used<=buffer->size?
			(size_t)used-header_length:0;
		if(count>1){
			if(length<=pair->rx_frame_size)
				memcpy(pair->rx_frame,packet,length);
			else deliver=false;
			for(unsigned i=1;i<count;i++){
				used=fragments[i]->used_length;
				if(
					used>fragments[i]->size||
					used>pair->rx_frame_size-length
				){
					deliver=false;
					continue;
				}
				memcpy(pair->rx_frame+length,fragments[i]->data,used);
				length+=used;
			}
			packet=pair->rx_frame;
		}
		if(deliver&&length>=ETH_HLEN&&length<=(size_t)mtu+ETH_HLEN)
			(void)ethernet_receive(net->netdev,packet,length);
		for(unsigned i=0;i<count;i++){
			memzero(fragments[i]->data,header_length);
			r=vnet_rx_replenish(pair,fragments[i]);
			if(r)break;
		}
		if(r){
			if(r!=ECANCELED)vnet_stop_datapath(net);
			break;
		}
	}
	return 0;
}

bool vnet_irq(virtio_queue*vq){
	virtio_net*net=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	vnet_queue_pair*pair;
	uint16_t index;
	if(unlikely(!net||vq->index>=net->pair_count*2U))return false;
	index=(uint16_t)(vq->index/2U);
	pair=&net->pairs[index];
	if(vq==pair->rxq)return vnet_rx_complete(pair);
	if(vq==pair->txq)return vnet_tx_reclaim(pair);
	return false;
}

static vnet_buffer*vnet_tx_buffer(vnet_queue_pair*pair){
	vnet_buffer*selected=NULL;
	uint16_t index=pair->tx_scan;
	if(index>=pair->tx_count)index=0;
	for(uint16_t i=0;i<pair->tx_count;i++){
		vnet_buffer*buffer=&pair->tx[index];
		index++;
		if(index==pair->tx_count)index=0;
		if(!buffer->busy){
			selected=buffer;
			pair->tx_scan=index;
			break;
		}
	}
	return selected;
}

static int vnet_pair_xmit(vnet_queue_pair*pair,const void*packet,size_t length){
	vnet_buffer*selected;
	virtio_net_hdr*header;
	virtio_sg sg;
	size_t free_count;
	uintn_t flags;
	bool kick=false;
	int r;
	(void)vnet_tx_reclaim(pair);
	flags=spinlock_lock_irqsave(&pair->lock);
	if(pair->stopping||!(selected=vnet_tx_buffer(pair))){
		spinlock_unlock_irqrestore(&pair->lock,flags);
		return EAGAIN;
	}
	selected->busy=true;
	spinlock_unlock_irqrestore(&pair->lock,flags);
	header=(virtio_net_hdr*)selected->data;
	memzero(header,pair->net->header_length);
	memcpy(selected->data+pair->net->header_length,packet,length);
	sg=(virtio_sg){
		.addr=selected->data,
		.length=pair->net->header_length+length,
		.device_writes=false,
		.dma=selected->dma,
		.dma_mapped=true,
	};
	r=virtio_queue_add(pair->txq,&sg,1,selected);
	if(!r){
		flags=spinlock_lock_irqsave(&pair->lock);
		pair->tx_pending_kicks++;
		free_count=virtio_queue_num_free(pair->txq);
		kick=pair->tx_pending_kicks>=VNET_TX_KICK_BATCH||
			free_count==(size_t)pair->tx_count-1U||!free_count;
		if(kick)pair->tx_pending_kicks=0;
		spinlock_unlock_irqrestore(&pair->lock,flags);
		if(kick)virtio_queue_kick(pair->txq);
	}
	if(r){
		flags=spinlock_lock_irqsave(&pair->lock);
		selected->busy=false;
		spinlock_unlock_irqrestore(&pair->lock,flags);
	}
	return r;
}

int vnet_start_xmit(net_device*dev,const void*packet,size_t length){
	virtio_net*net=vnet_from_dev(dev);
	uintn_t flags;
	uint16_t count,start,mtu;
	int r=EAGAIN;
	if(unlikely(!net||!packet||length<ETH_HLEN))RET(EINVAL);
	flags=spinlock_lock_irqsave(&net->lock);
	mtu=net->mtu;
	if(unlikely(length>(size_t)mtu+ETH_HLEN))r=EINVAL;
	else if(net->stopping||!net->admin_up)r=ENETDOWN;
	else{
		count=net->pair_count;
		start=net->next_tx_pair;
		if(start>=count)start=0;
		net->next_tx_pair=(uint16_t)(start+1U);
		if(net->next_tx_pair>=count)net->next_tx_pair=0;
		r=0;
	}
	spinlock_unlock_irqrestore(&net->lock,flags);
	if(r)return SETERR(r);
	for(uint16_t i=0;i<count;i++){
		vnet_queue_pair*pair=&net->pairs[(start+i)%count];
		r=vnet_pair_xmit(pair,packet,length);
		if(!r)return 0;
		if(r!=EAGAIN&&r!=ENOSPC)return r;
	}
	(void)netdev_tx_stop(dev);
	RET(EAGAIN);
}
