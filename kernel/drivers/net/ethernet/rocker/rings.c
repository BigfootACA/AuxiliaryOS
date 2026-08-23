/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Rocker DMA rings and command completion path adapted from Linux.
 */

#define TAG "rocker-rings"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<netinet/in.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/netdevice.h>
#include<kernel/soc/dma.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include"rocker-private.h"

#define ROCKER_EVENT_POLL_MS 1000U
#define ROCKER_PORT_POLL_MS  1000U

static uint32_t rocker_ring_next(const rocker_ring*ring,uint32_t index){
	return index+1U==ring->size?0:index+1U;
}

bool rocker_ring_full(const rocker_ring*ring){
	return rocker_ring_next(ring,ring->head)==ring->tail;
}

static void rocker_ring_program(rocker_ring*ring){
	rocker*owner=ring->owner;
	mmio_write32(owner->mmio+ROCKER_DMA_DESC_CTRL(ring->type),ROCKER_DMA_DESC_CTRL_RESET);
	mmio_write64(owner->mmio+ROCKER_DMA_DESC_ADDR(ring->type),ring->desc_dma);
	mmio_write32(owner->mmio+ROCKER_DMA_DESC_SIZE(ring->type),ring->size);
	mmio_write32(owner->mmio+ROCKER_DMA_DESC_HEAD(ring->type),ring->head);
	mmio_write32(owner->mmio+ROCKER_DMA_DESC_TAIL(ring->type),ring->tail);
}

int rocker_ring_create(
	rocker*owner,rocker_ring*ring,uint32_t type,uint32_t size,
	size_t data_size,size_t packet_size,bool consumer,bool waits
){
	if(unlikely(!owner||!ring||size<2||!data_size))RET(EINVAL);
	memzero(ring,sizeof(*ring));
	ring->owner=owner;
	ring->type=type;
	ring->size=size;
	ring->consumer=consumer;
	ring->data_size=data_size;
	ring->packet_size=packet_size;
	spinlock_init(&ring->lock);
	ring->desc=dma_alloc_coherent(
		owner->dma_dev,size*sizeof(*ring->desc),&ring->desc_dma
	);
	if(unlikely(!ring->desc))RET(ENOMEM);
	ring->data=dma_alloc_coherent(
		owner->dma_dev,size*data_size,&ring->data_dma
	);
	if(unlikely(!ring->data))goto fail_desc;
	if(packet_size){
		ring->packets=dma_alloc_coherent(
			owner->dma_dev,size*packet_size,&ring->packets_dma
		);
		if(unlikely(!ring->packets))goto fail_data;
	}
	if(waits){
		ring->waits=zalloc(size*sizeof(*ring->waits));
		if(unlikely(!ring->waits))goto fail_packets;
		for(unsigned index=0;index<size;index++)
			ring->waits[index].queue=(wait_queue)wait_queue_initiator("rocker-cmd");
	}
	for(unsigned index=0;index<size;index++){
		ring->desc[index].buf_addr=ring->data_dma+index*data_size;
		ring->desc[index].buf_size=(uint16_t)MIN(data_size,UINT16_MAX);
		ring->desc[index].cookie=index;
	}
	rocker_ring_program(ring);
	return 0;
fail_packets:
	if(ring->packets)dma_free_coherent(
		owner->dma_dev,size*packet_size,ring->packets,ring->packets_dma
	);
fail_data:
	dma_free_coherent(owner->dma_dev,size*data_size,ring->data,ring->data_dma);
fail_desc:
	dma_free_coherent(owner->dma_dev,size*sizeof(*ring->desc),ring->desc,ring->desc_dma);
	memzero(ring,sizeof(*ring));
	RET(ENOMEM);
}

void rocker_ring_destroy(rocker_ring*ring){
	rocker*owner;
	if(unlikely(!ring||!ring->owner))return;
	owner=ring->owner;
	mmio_write64(owner->mmio+ROCKER_DMA_DESC_ADDR(ring->type),0);
	if(ring->waits)free(ring->waits);
	if(ring->packets)dma_free_coherent(
		owner->dma_dev,ring->size*ring->packet_size,ring->packets,ring->packets_dma
	);
	if(ring->data)dma_free_coherent(
		owner->dma_dev,ring->size*ring->data_size,ring->data,ring->data_dma
	);
	if(ring->desc)dma_free_coherent(
		owner->dma_dev,ring->size*sizeof(*ring->desc),ring->desc,ring->desc_dma
	);
	memzero(ring,sizeof(*ring));
}

void rocker_ring_prepare(rocker_ring*ring,uint32_t index){
	rocker_desc*desc;
	if(unlikely(!ring||index>=ring->size))return;
	desc=&ring->desc[index];
	memzero(ring->data+index*ring->data_size,ring->data_size);
	desc->tlv_size=0;
	desc->comp_err&=~ROCKER_DMA_DESC_COMP_ERR_GEN;
}

int rocker_ring_submit(rocker_ring*ring,uint32_t index){
	uint32_t next;
	if(unlikely(!ring||index>=ring->size||index!=ring->head))RET(EINVAL);
	next=rocker_ring_next(ring,index);
	if(unlikely(next==ring->tail))RET(ENOSPC);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	ring->head=next;
	mmio_write32(ring->owner->mmio+ROCKER_DMA_DESC_HEAD(ring->type),next);
	return 0;
}

int rocker_ring_recycle(rocker_ring*ring,uint32_t index){
	uint32_t next;
	if(unlikely(!ring||index>=ring->size))RET(EINVAL);
	next=rocker_ring_next(ring,ring->head);
	if(unlikely(index!=next||next==ring->tail))RET(ENOSPC);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	ring->head=next;
	mmio_write32(ring->owner->mmio+ROCKER_DMA_DESC_HEAD(ring->type),next);
	return 0;
}

rocker_desc*rocker_ring_complete(rocker_ring*ring,uint32_t*index){
	rocker_desc*desc;
	uint32_t current;
	if(unlikely(!ring||ring->tail==ring->head))return NULL;
	current=ring->tail;
	desc=&ring->desc[current];
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	if(!(desc->comp_err&ROCKER_DMA_DESC_COMP_ERR_GEN))return NULL;
	ring->tail=rocker_ring_next(ring,current);
	if(index)*index=current;
	return desc;
}

void rocker_ring_credit(rocker_ring*ring,uint32_t credits){
	if(credits)mmio_write32(
		ring->owner->mmio+ROCKER_DMA_DESC_CREDITS(ring->type),credits
	);
}

static int rocker_command_prepare(
	rocker_port*port,rocker_tlv_cursor*cursor,
	int(*prepare)(rocker_port*,rocker_tlv_cursor*,void*),void*arg
){
	return prepare?prepare(port,cursor,arg):0;
}

static int rocker_command_error(uint16_t completion){
	switch(completion&~ROCKER_DMA_DESC_COMP_ERR_GEN){
		case ROCKER_OK:return 0;
		case (uint16_t)-ROCKER_ENOENT:return ENOENT;
		case (uint16_t)-ROCKER_ENXIO:return ENXIO;
		case (uint16_t)-ROCKER_ENOMEM:return ENOMEM;
		case (uint16_t)-ROCKER_EEXIST:return EEXIST;
		case (uint16_t)-ROCKER_EINVAL:return EINVAL;
		case (uint16_t)-ROCKER_EMSGSIZE:return EMSGSIZE;
		case (uint16_t)-ROCKER_ENOTSUP:return EOPNOTSUPP;
		case (uint16_t)-ROCKER_ENOBUFS:return ENOBUFS;
		default:return EIO;
	}
}

static uint32_t rocker_command_drain_locked(rocker_ring*ring){
	rocker_desc*desc;
	uint32_t index;
	uint32_t credits=0;
	while((desc=rocker_ring_complete(ring,&index))){
		rocker_wait*wait=&ring->waits[index];
		if(wait->nowait)desc->comp_err&=~ROCKER_DMA_DESC_COMP_ERR_GEN;
		else{
			wait->done=true;
			wait_queue_wake_all(&wait->queue);
		}
		credits++;
	}
	return credits;
}

int rocker_command(
	rocker_port*port,int(*prepare)(rocker_port*,rocker_tlv_cursor*,void*),
	int(*process)(rocker_port*,const uint8_t*,size_t,void*),
	void*arg,uint64_t timeout_ms
){
	rocker*owner;
	rocker_ring*ring;
	rocker_wait*wait;
	rocker_tlv_cursor cursor;
	uint32_t index;
	uint32_t credits=0;
	uintn_t flags;
	int r;
	if(unlikely(!port||!port->owner))RET(EINVAL);
	owner=port->owner;
	ring=&owner->cmd_ring;
	if((r=mutex_lock(&owner->command_lock))!=0)return r;
	flags=spinlock_lock_irqsave(&ring->lock);
	if(rocker_ring_full(ring)){
		spinlock_unlock_irqrestore(&ring->lock,flags);
		mutex_unlock(&owner->command_lock);
		RET(EAGAIN);
	}
	index=ring->head;
	wait=&ring->waits[index];
	wait->done=false;
	wait->nowait=false;
	rocker_ring_prepare(ring,index);
	cursor=(rocker_tlv_cursor){
		.data=ring->data+index*ring->data_size,
		.length=0,
		.capacity=ring->data_size,
	};
	r=rocker_command_prepare(port,&cursor,prepare,arg);
	if(!r){
		ring->desc[index].tlv_size=(uint16_t)cursor.length;
		r=rocker_ring_submit(ring,index);
	}
	spinlock_unlock_irqrestore(&ring->lock,flags);
	if(r){
		mutex_unlock(&owner->command_lock);
		return r;
	}
	flags=spinlock_lock_irqsave(&ring->lock);
	while(!wait->done){
		r=wait_queue_wait_guarded_irqsave_timeout(
			&wait->queue,&ring->lock,&flags,timeout_ms
		);
		credits+=rocker_command_drain_locked(ring);
		if(r&&!wait->done)break;
	}
	if(!wait->done){
		wait->nowait=true;
		spinlock_unlock_irqrestore(&ring->lock,flags);
		rocker_ring_credit(ring,credits);
		mutex_unlock(&owner->command_lock);
		return r==EINTR?r:ETIMEDOUT;
	}
	if(ring->desc[index].tlv_size>ring->data_size)r=EIO;
	else if(!(r=rocker_command_error(ring->desc[index].comp_err))&&process)r=process(
		port,ring->data+index*ring->data_size,ring->desc[index].tlv_size,arg
	);
	ring->desc[index].comp_err&=~ROCKER_DMA_DESC_COMP_ERR_GEN;
	spinlock_unlock_irqrestore(&ring->lock,flags);
	rocker_ring_credit(ring,credits);
	mutex_unlock(&owner->command_lock);
	return r;
}

bool rocker_command_irq(unsigned irq,void*arg){
	rocker*owner=arg;
	rocker_ring*ring;
	uint32_t credits;
	(void)irq;
	if(unlikely(!owner))return false;
	ring=&owner->cmd_ring;
	spinlock_lock(&ring->lock);
	credits=rocker_command_drain_locked(ring);
	spinlock_unlock(&ring->lock);
	rocker_ring_credit(ring,credits);
	return credits!=0;
}

static rocker_port*rocker_event_port(rocker*owner,uint32_t pport){
	if(unlikely(!owner->ports||!pport))return NULL;
	for(unsigned index=0;index<owner->port_count;index++)
		if(owner->ports[index]&&owner->ports[index]->pport==pport)
			return owner->ports[index];
	return NULL;
}

static void rocker_event_collect_link(
	rocker*owner,const rocker_tlv*info,rocker_pending_event*event
){
	const rocker_tlv*pport=rocker_tlv_find_nested(
		info,ROCKER_TLV_LINK_CHANGED_PPORT
	);
	const rocker_tlv*linkup=rocker_tlv_find_nested(
		info,ROCKER_TLV_LINK_CHANGED_LINKUP
	);
	if(rocker_tlv_payload_length(pport)!=sizeof(uint32_t)||
		rocker_tlv_payload_length(linkup)!=sizeof(uint8_t))return;
	if(!(event->port=rocker_event_port(owner,rocker_tlv_get_u32(pport))))return;
	event->type=ROCKER_PENDING_EVENT_LINK;
	event->data.linkup=rocker_tlv_get_u8(linkup)!=0;
}

static void rocker_event_collect_fdb(
	rocker*owner,const rocker_tlv*info,rocker_pending_event*event
){
	const rocker_tlv*pport=rocker_tlv_find_nested(
		info,ROCKER_TLV_MAC_VLAN_PPORT
	);
	const rocker_tlv*mac=rocker_tlv_find_nested(
		info,ROCKER_TLV_MAC_VLAN_MAC
	);
	const rocker_tlv*vlan=rocker_tlv_find_nested(
		info,ROCKER_TLV_MAC_VLAN_VLAN_ID
	);
	uint16_t vid;
	if(rocker_tlv_payload_length(pport)!=sizeof(uint32_t)||
		rocker_tlv_payload_length(mac)!=sizeof(event->data.fdb.address)||
		rocker_tlv_payload_length(vlan)!=sizeof(uint16_t))return;
	if(!(event->port=rocker_event_port(owner,rocker_tlv_get_u32(pport))))return;
	memcpy(
		event->data.fdb.address,rocker_tlv_payload(mac),
		sizeof(event->data.fdb.address)
	);
	if(!ethernet_address_valid(event->data.fdb.address)){
		event->port=NULL;
		return;
	}
	vid=ntohs(rocker_tlv_get_u16(vlan));
	event->type=ROCKER_PENDING_EVENT_FDB;
	event->data.fdb.vid=vid==event->port->internal_vlan?0:vid;
}

static void rocker_event_publish(const rocker_pending_event*event){
	if(event->type==ROCKER_PENDING_EVENT_LINK){
		(void)netdev_set_carrier(event->port->netdev,event->data.linkup);
		return;
	}
	if(event->type==ROCKER_PENDING_EVENT_FDB){
		switchdev_notifier_fdb_info info={
			.info={.dev=event->port->netdev},
			.addr=event->data.fdb.address,
			.vid=event->data.fdb.vid,
		};
		(void)call_switchdev_notifiers(
			SWITCHDEV_FDB_ADD_TO_BRIDGE,event->port->netdev,&info.info
		);
	}
}

static uint32_t rocker_event_drain_locked(rocker*owner,rocker_ring*ring){
	rocker_desc*desc;
	uint32_t index;
	uint32_t credits=0;
	while((desc=rocker_ring_complete(ring,&index))){
		const uint8_t*data=ring->data+index*ring->data_size;
		size_t length=MIN((size_t)desc->tlv_size,ring->data_size);
		const rocker_tlv*type=rocker_tlv_find(
			data,length,ROCKER_TLV_EVENT_TYPE
		);
		const rocker_tlv*info=rocker_tlv_find(
			data,length,ROCKER_TLV_EVENT_INFO
		);
		if(!(desc->comp_err&~ROCKER_DMA_DESC_COMP_ERR_GEN)&&
			desc->tlv_size<=ring->data_size&&
			owner->event_pending_count<ARRAYLEN(owner->event_pending)&&
			type&&rocker_tlv_payload_length(type)==sizeof(uint16_t)){
			rocker_pending_event event={0};
			switch(rocker_tlv_get_u16(type)){
				case ROCKER_EVENT_TYPE_LINK_CHANGED:
					rocker_event_collect_link(owner,info,&event);
				break;
				case ROCKER_EVENT_TYPE_MAC_VLAN_SEEN:
					rocker_event_collect_fdb(owner,info,&event);
				break;
			}
			if(event.port){
				owner->event_pending[owner->event_pending_head]=event;
				owner->event_pending_head=(owner->event_pending_head+1U)%ARRAYLEN(owner->event_pending);
				owner->event_pending_count++;
				wait_queue_wake_all(&owner->event_wait);
			}
		}
		desc->comp_err&=~ROCKER_DMA_DESC_COMP_ERR_GEN;
		rocker_ring_prepare(ring,index);
		if(!rocker_ring_recycle(ring,index))credits++;
	}
	return credits;
}

int rocker_event_worker(void*arg){
	rocker*owner=arg;
	rocker_ring*ring;
	if(unlikely(!owner))RET(EINVAL);
	ring=&owner->event_ring;
	for(;;){
		rocker_pending_event event;
		uintn_t flags;
		int r;
		flags=spinlock_lock_irqsave(&ring->lock);
		while(!owner->event_worker_stopping&&!owner->event_pending_count){
			r=wait_queue_wait_guarded_irqsave_timeout(
				&owner->event_wait,&ring->lock,&flags,ROCKER_EVENT_POLL_MS
			);
			if(r==ETIMEDOUT){
				uint32_t credits=rocker_event_drain_locked(owner,ring);
				spinlock_unlock_irqrestore(&ring->lock,flags);
				rocker_ring_credit(ring,credits);
				flags=spinlock_lock_irqsave(&ring->lock);
				continue;
			}
			if(r){
				spinlock_unlock_irqrestore(&ring->lock,flags);
				return r;
			}
		}
		if(owner->event_worker_stopping){
			spinlock_unlock_irqrestore(&ring->lock,flags);
			break;
		}
		event=owner->event_pending[owner->event_pending_tail];
		owner->event_pending_tail=(owner->event_pending_tail+1U)%ARRAYLEN(owner->event_pending);
		owner->event_pending_count--;
		spinlock_unlock_irqrestore(&ring->lock,flags);
		rocker_event_publish(&event);
	}
	return 0;
}

bool rocker_event_irq(unsigned irq,void*arg){
	rocker*owner=arg;
	rocker_ring*ring;
	uint32_t credits;
	(void)irq;
	if(unlikely(!owner))return false;
	ring=&owner->event_ring;
	spinlock_lock(&ring->lock);
	credits=rocker_event_drain_locked(owner,ring);
	spinlock_unlock(&ring->lock);
	rocker_ring_credit(ring,credits);
	return credits!=0;
}

static bool rocker_port_tx_complete(rocker_port*port){
	rocker_ring*ring;
	rocker_desc*desc;
	uint32_t index;
	uint32_t credits=0;
	uint32_t errors=0;
	uintn_t ring_flags;
	if(unlikely(!port))return false;
	ring=&port->tx_ring;
	ring_flags=spinlock_lock_irqsave(&ring->lock);
	while((desc=rocker_ring_complete(ring,&index))){
		size_t metadata_length=MIN((size_t)desc->tlv_size,ring->data_size);
		const rocker_tlv*frags=rocker_tlv_find(
			ring->data+index*ring->data_size,metadata_length,ROCKER_TLV_TX_FRAGS
		);
		const rocker_tlv*frag=rocker_tlv_find_nested(frags,ROCKER_TLV_TX_FRAG);
		const rocker_tlv*length_tlv=rocker_tlv_find_nested(
			frag,ROCKER_TLV_TX_FRAG_ATTR_LEN
		);
		uint16_t length=0;
		if(length_tlv&&rocker_tlv_payload_length(length_tlv)==sizeof(length))
			length=rocker_tlv_get_u16(length_tlv);
		if(desc->comp_err&~ROCKER_DMA_DESC_COMP_ERR_GEN||
			desc->tlv_size>ring->data_size||
			rocker_tlv_payload_length(length_tlv)!=sizeof(length)||
			length<sizeof(ethernet_header)||length>ring->packet_size
		)errors++;
		desc->comp_err&=~ROCKER_DMA_DESC_COMP_ERR_GEN;
		credits++;
	}
	spinlock_unlock_irqrestore(&ring->lock,ring_flags);
	rocker_ring_credit(ring,credits);
	if(errors){
		uintn_t flags=spinlock_lock_irqsave(&port->netdev->lock);
		port->netdev->stats.tx_errors+=errors;
		spinlock_unlock_irqrestore(&port->netdev->lock,flags);
	}
	if(credits)netdev_tx_wake(port->netdev);
	return credits!=0;
}

bool rocker_port_tx_irq(unsigned irq,void*arg){
	(void)irq;
	return rocker_port_tx_complete(arg);
}

static bool rocker_port_rx_drain_locked(rocker_port*port,rocker_ring*ring,uint32_t*errors){
	rocker_desc*desc;
	uint32_t index;
	bool handled=false;
	while((desc=rocker_ring_complete(ring,&index))){
		size_t metadata_length=MIN((size_t)desc->tlv_size,ring->data_size);
		const rocker_tlv*length_tlv=rocker_tlv_find(
			ring->data+index*ring->data_size,metadata_length,ROCKER_TLV_RX_FRAG_LEN
		);
		uint16_t length=rocker_tlv_get_u16(length_tlv);
		bool valid=!(desc->comp_err&~ROCKER_DMA_DESC_COMP_ERR_GEN)&&
			desc->tlv_size<=ring->data_size&&
			rocker_tlv_payload_length(length_tlv)==sizeof(length)&&
			length>=sizeof(ethernet_header)&&length<=ring->packet_size;
		handled=true;
		if(port->rx_pending_count<ARRAYLEN(port->rx_pending)){
			port->rx_pending[port->rx_pending_head]=index;
			port->rx_pending_valid[port->rx_pending_head]=valid;
			port->rx_pending_head=(port->rx_pending_head+1U)%ARRAYLEN(port->rx_pending);
			port->rx_pending_count++;
			if(!valid)(*errors)++;
			wait_queue_wake_all(&port->rx_wait);
			continue;
		}
		(*errors)++;
		/* The fixed queue is sized for every descriptor the device can submit. */
		break;
	}
	return handled;
}

static bool rocker_port_rx_complete(rocker_port*port){
	rocker_ring*ring;
	uint32_t errors=0;
	uintn_t ring_flags;
	bool handled;
	if(unlikely(!port))return false;
	ring=&port->rx_ring;
	ring_flags=spinlock_lock_irqsave(&ring->lock);
	handled=rocker_port_rx_drain_locked(port,ring,&errors);
	spinlock_unlock_irqrestore(&ring->lock,ring_flags);
	if(errors){
		uintn_t flags=spinlock_lock_irqsave(&port->netdev->lock);
		port->netdev->stats.rx_errors+=errors;
		spinlock_unlock_irqrestore(&port->netdev->lock,flags);
	}
	return handled;
}

static bool rocker_port_running(rocker_port*port){
	uintn_t flags=spinlock_lock_irqsave(&port->lock);
	bool running=port->running;
	spinlock_unlock_irqrestore(&port->lock,flags);
	return running;
}

int rocker_port_rx_worker(void*arg){
	rocker_port*port=arg;
	rocker_ring*ring;
	uint64_t last_poll=timer_read_milliseconds();
	for(;;){
		uint32_t index;
		uint16_t length;
		uint32_t credits=0;
		bool valid;
		uintn_t flags;
		int r;
		if(unlikely(!port))RET(EINVAL);
		ring=&port->rx_ring;
		if(timer_read_milliseconds()-last_poll>=ROCKER_PORT_POLL_MS&&rocker_port_running(port)){
			(void)rocker_port_tx_complete(port);
			(void)rocker_port_rx_complete(port);
			last_poll=timer_read_milliseconds();
		}
		flags=spinlock_lock_irqsave(&ring->lock);
		while(!port->rx_worker_stopping&&!port->rx_pending_count){
			r=wait_queue_wait_guarded_irqsave_timeout(
				&port->rx_wait,&ring->lock,&flags,ROCKER_PORT_POLL_MS
			);
			if(r==ETIMEDOUT){
				spinlock_unlock_irqrestore(&ring->lock,flags);
				if(rocker_port_running(port)){
					(void)rocker_port_tx_complete(port);
					(void)rocker_port_rx_complete(port);
				}
				last_poll=timer_read_milliseconds();
				flags=spinlock_lock_irqsave(&ring->lock);
				continue;
			}
			if(r){
				spinlock_unlock_irqrestore(&ring->lock,flags);
				return r;
			}
		}
		if(port->rx_worker_stopping){
			spinlock_unlock_irqrestore(&ring->lock,flags);
			break;
		}
		index=port->rx_pending[port->rx_pending_tail];
		valid=port->rx_pending_valid[port->rx_pending_tail];
		port->rx_pending_tail=(port->rx_pending_tail+1U)%ARRAYLEN(port->rx_pending);
		port->rx_pending_count--;
		port->rx_worker_active=true;
		length=0;
		if(valid)length=rocker_tlv_get_u16(rocker_tlv_find(
			ring->data+index*ring->data_size,ring->data_size,
			ROCKER_TLV_RX_FRAG_LEN
		));
		spinlock_unlock_irqrestore(&ring->lock,flags);
		if(valid)(void)ethernet_receive(
			port->netdev,ring->packets+index*ring->packet_size,length
		);
		flags=spinlock_lock_irqsave(&ring->lock);
		if(!rocker_prepare_rx_desc(port,index)&&!rocker_ring_recycle(ring,index))
			credits++;
		port->rx_worker_active=false;
		wait_queue_wake_all(&port->rx_wait);
		spinlock_unlock_irqrestore(&ring->lock,flags);
		rocker_ring_credit(ring,credits);
	}
	return 0;
}

bool rocker_port_rx_irq(unsigned irq,void*arg){
	(void)irq;
	return rocker_port_rx_complete(arg);
}
