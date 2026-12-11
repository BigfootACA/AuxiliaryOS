/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Network interface transmit and receive-handler dispatch.
 */

#define TAG "netdev-packet"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<netinet/tcp.h>
#include<netinet/udp.h>
#include<linux/if_packet.h>
#include<kernel/core/kernel.h>
#include<kernel/net/netdevice.h>
#include<kernel/time/timer.h>
#include "tx-queue.h"

static spinlock packet_lock=spinlock_initiator;
static net_packet_handler*packet_handlers;
static size_t packet_handler_count;

static bool netdev_offload_active(const net_packet_offload*offload){
	return offload&&(
		offload->checksum_state!=NETDEV_CHECKSUM_NONE||
		offload->gso_type!=NETDEV_GSO_NONE
	);
}

int netdev_offload_validate_locked(const net_device *dev, size_t length,
				   const net_packet_offload *offload,
				   size_t *segments)
{
	size_t payload;
	uint64_t feature;
	bool tso=false;
	bool uso=false;
	if(segments)*segments=1;
	if(!offload)return 0;
	if(
		offload->checksum_state>NETDEV_CHECKSUM_VALIDATED||
		offload->gso_type>NETDEV_GSO_UDPV6
	)RET(EINVAL);
	if(!netdev_offload_active(offload)){
		if(
			offload->checksum_start||offload->checksum_offset||
			offload->header_length||offload->gso_size||offload->ecn
		)RET(EINVAL);
		return 0;
	}
	if(
		offload->checksum_state!=NETDEV_CHECKSUM_PARTIAL||
		offload->checksum_start>length||
		offload->checksum_offset>length-offload->checksum_start||
		length-offload->checksum_start-offload->checksum_offset<sizeof(uint16_t)
	)RET(EINVAL);
	if(!(dev->features&NETDEV_FEATURE_TX_CHECKSUM))RET(EOPNOTSUPP);
	if(offload->gso_type==NETDEV_GSO_NONE){
		if(offload->header_length||offload->gso_size||offload->ecn)RET(EINVAL);
		return 0;
	}
	if(offload->gso_type==NETDEV_GSO_TCPV4){
		feature=NETDEV_FEATURE_TSO4;
		tso=true;
	}else if(offload->gso_type==NETDEV_GSO_TCPV6){
		feature=NETDEV_FEATURE_TSO6;
		tso=true;
	}else if(
		offload->gso_type==NETDEV_GSO_UDPV4||
		offload->gso_type==NETDEV_GSO_UDPV6
	){
		feature=NETDEV_FEATURE_USO;
		uso=true;
	}else RET(EINVAL);
	if(
		!offload->gso_size||offload->header_length>=length||
		offload->checksum_start>=offload->header_length||
		offload->checksum_offset>offload->header_length-offload->checksum_start||
		offload->header_length-offload->checksum_start-offload->checksum_offset<sizeof(uint16_t)
	)RET(EINVAL);
	if(
		tso&&(
			offload->checksum_offset!=offsetof(struct tcphdr,check)||
			offload->header_length<offload->checksum_start+sizeof(struct tcphdr)
		)
	)RET(EINVAL);
	if(
		uso&&(
			offload->ecn||offload->checksum_offset!=offsetof(struct udphdr,check)||
			offload->header_length!=offload->checksum_start+sizeof(struct udphdr)
		)
	)RET(EINVAL);
	if(
		!(dev->features&feature)||(offload->ecn&&!(dev->features&NETDEV_FEATURE_TSO_ECN))||
		!dev->gso_max_size||length>dev->gso_max_size||!dev->gso_max_segments
	)RET(EOPNOTSUPP);
	payload=length-offload->header_length;
	payload=payload/offload->gso_size+(payload%offload->gso_size!=0);
	if(payload<2U)RET(EINVAL);
	if(payload>dev->gso_max_segments)RET(EOPNOTSUPP);
	if(segments)*segments=payload;
	return 0;
}

static int netdev_xmit_common(net_device *dev, uint16_t protocol,
			      const void *packet, size_t length,
			      bool protocol_aware, const net_packet_offload *offload,
			      bool active_queue)
{
	uintn_t tx_flags,dev_flags;
	size_t packet_count=1;
	uint64_t wire_bytes=length;
	bool offload_active;
	int r;
	if(unlikely(!dev||(!packet&&length)||!length))RET(EINVAL);
	offload_active=netdev_offload_active(offload);
	tx_flags=spinlock_lock_irqsave(&dev->tx_lock);
	dev_flags=spinlock_lock_irqsave(&dev->lock);
	if(!dev->registered){
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
		r=ENODEV;
		goto done;
	}
	if (!active_queue && !has_bit(dev->flags, NETDEV_F_UP)) {
		dev->stats.tx_dropped++;
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
		r=ENETDOWN;
		goto done;
	}
	if (!active_queue && dev->tx_blocked) {
		dev->stats.tx_dropped++;
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
		r=EBUSY;
		goto done;
	}
	if((r=netdev_offload_validate_locked(dev,length,offload,&packet_count))!=0){
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
		goto done;
	}
	if(offload_active&&!dev->ops->start_xmit_offload){
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
		r=EOPNOTSUPP;
		goto done;
	}
	if(dev->tx_stopped){
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
		r=EAGAIN;
		goto done;
	}
	if(unlikely(dev->tx_active==UINT_MAX)){
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
		r=EOVERFLOW;
		goto done;
	}
	dev->tx_active++;
	spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
	if(offload_active)r=dev->ops->start_xmit_offload(dev,packet,length,offload);
	else if(protocol_aware&&dev->ops->start_xmit_protocol)r=dev->ops->start_xmit_protocol(dev,protocol,packet,length);
	else r=dev->ops->start_xmit(dev,packet,length);
	dev_flags=spinlock_lock_irqsave(&dev->lock);
	if(r){
		if(r!=EAGAIN&&r!=ENOSPC)dev->stats.tx_errors++;
	}else{
		if(packet_count>1)
			wire_bytes+=(uint64_t)(packet_count-1U)*offload->header_length;
		dev->stats.tx_packets+=packet_count;
		dev->stats.tx_bytes+=wire_bytes;
	}
	spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	tx_flags=spinlock_lock_irqsave(&dev->tx_lock);
	WARN_ON(!dev->tx_active);
	if(dev->tx_active&&!--dev->tx_active&&(dev->tx_blocked||dev->rx_blocked))
		wait_queue_wake_all(&dev->tx_wait);
	spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
	if(r)return SETERR(r);
	return 0;
	done:
	spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
	if(r)return SETERR(r);
	return 0;
}

int netdev_xmit_ex(
	net_device*dev,const void*packet,size_t length,bool nonblock,
	uint64_t timeout_ms
){
	uint64_t deadline=0,now,remaining;
	int r;
	if(timeout_ms){
		now=timer_read_milliseconds();
		deadline=timeout_ms>UINT64_MAX-now?UINT64_MAX:now+timeout_ms;
	}
	for(;;){
		r = netdev_xmit_common(dev, 0, packet, length, false, NULL, false);
		if(r!=EAGAIN&&r!=ENOSPC)return r;
		if(nonblock)return SETERR(EAGAIN);
		if(deadline){
			now=timer_read_milliseconds();
			if(now>=deadline)RET(ETIMEDOUT);
			remaining=deadline-now;
		}else remaining=0;
		if((r=netdev_tx_wait(dev,remaining))!=0)return SETERR(r);
	}
}

int netdev_xmit(net_device*dev,const void*packet,size_t length){
	return netdev_xmit_ex(dev,packet,length,true,0);
}

int netdev_xmit_offload_ex(
	net_device*dev,const void*packet,size_t length,
	const net_packet_offload*offload,bool nonblock,uint64_t timeout_ms
){
	uint64_t deadline=0,now,remaining;
	int r;
	if(timeout_ms){
		now=timer_read_milliseconds();
		deadline=timeout_ms>UINT64_MAX-now?UINT64_MAX:now+timeout_ms;
	}
	for(;;){
		r = netdev_xmit_common(dev, 0, packet, length, false, offload, false);
		if(r!=EAGAIN&&r!=ENOSPC)return r;
		if(nonblock)return SETERR(EAGAIN);
		if(deadline){
			now=timer_read_milliseconds();
			if(now>=deadline)RET(ETIMEDOUT);
			remaining=deadline-now;
		}else remaining=0;
		if((r=netdev_tx_wait(dev,remaining))!=0)return SETERR(r);
	}
}

int netdev_xmit_offload(
	net_device*dev,const void*packet,size_t length,
	const net_packet_offload*offload
){
	return netdev_xmit_offload_ex(dev,packet,length,offload,true,0);
}

int netdev_xmit_protocol_ex(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	bool nonblock,uint64_t timeout_ms
){
	uint64_t deadline=0,now,remaining;
	int r;
	if(timeout_ms){
		now=timer_read_milliseconds();
		deadline=timeout_ms>UINT64_MAX-now?UINT64_MAX:now+timeout_ms;
	}
	for(;;){
		r = netdev_xmit_common(dev, protocol, packet, length, true, NULL, false);
		if(r!=EAGAIN&&r!=ENOSPC)return r;
		if(nonblock)return SETERR(EAGAIN);
		if(deadline){
			now=timer_read_milliseconds();
			if(now>=deadline)RET(ETIMEDOUT);
			remaining=deadline-now;
		}else remaining=0;
		if((r=netdev_tx_wait(dev,remaining))!=0)return SETERR(r);
	}
}

int netdev_xmit_protocol(net_device*dev,uint16_t protocol,const void*packet,size_t length){
	return netdev_xmit_protocol_ex(dev,protocol,packet,length,true,0);
}

/* The queue runner already participates in the lifecycle activity drain. */
int netdev_xmit_queued(net_device *dev, uint16_t protocol, const void *packet,
		       size_t length, bool protocol_aware,
		       const net_packet_offload *offload)
{
	return netdev_xmit_common(dev, protocol, packet, length, protocol_aware,
				  offload, true);
}

int netdev_tx_stop(net_device*dev){
	uintn_t flags;
	if(unlikely(!dev))RET(EINVAL);
	flags=spinlock_lock_irqsave(&dev->lock);
	if(!dev->registered){
		spinlock_unlock_irqrestore(&dev->lock,flags);
		RET(ENODEV);
	}
	dev->tx_stopped=true;
	spinlock_unlock_irqrestore(&dev->lock,flags);
	return 0;
}

int netdev_tx_wake(net_device*dev){
	uintn_t flags;
	bool wake;
	if(unlikely(!dev))RET(EINVAL);
	flags=spinlock_lock_irqsave(&dev->lock);
	wake=dev->tx_stopped;
	dev->tx_stopped=false;
	dev->tx_wake_generation++;
	spinlock_unlock_irqrestore(&dev->lock,flags);
	if(wake)(void)wait_queue_wake_all(&dev->tx_ready_wait);
	netdev_tx_queue_kick(dev);
	return 0;
}

int netdev_tx_wait(net_device*dev,uint64_t timeout_ms){
	uint64_t deadline=0,now,remaining;
	int r;
	if(unlikely(!dev))RET(EINVAL);
	if(timeout_ms){
		now=timer_read_milliseconds();
		deadline=timeout_ms>UINT64_MAX-now?UINT64_MAX:now+timeout_ms;
	}
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&dev->lock);
		if(!dev->registered){
			spinlock_unlock_irqrestore(&dev->lock,flags);
			RET(ENODEV);
		}
		if(!dev->tx_stopped){
			spinlock_unlock_irqrestore(&dev->lock,flags);
			return 0;
		}
		if(deadline){
			now=timer_read_milliseconds();
			if(now>=deadline){
				spinlock_unlock_irqrestore(&dev->lock,flags);
				RET(ETIMEDOUT);
			}
			remaining=deadline-now;
			r=wait_queue_wait_guarded_irqsave_timeout(
				&dev->tx_ready_wait,&dev->lock,&flags,remaining
			);
		}else r=wait_queue_wait_guarded_irqsave(
			&dev->tx_ready_wait,&dev->lock,&flags
		);
		spinlock_unlock_irqrestore(&dev->lock,flags);
		if(r)return SETERR(r);
	}
}

void netdev_account_rx_error(net_device*dev){
	uintn_t flags;
	if(unlikely(!dev))return;
	flags=spinlock_lock_irqsave(&dev->lock);
	dev->stats.rx_errors++;
	spinlock_unlock_irqrestore(&dev->lock,flags);
}

int net_packet_handler_register(net_packet_handler*handler){
	net_packet_handler*it;
	uintn_t flags;
	if(unlikely(!handler||!handler->receive))RET(EINVAL);
	flags=spinlock_lock_irqsave(&packet_lock);
	for(it=packet_handlers;it;it=it->next)if(it==handler)break;
	if(it||handler->registered){
		spinlock_unlock_irqrestore(&packet_lock,flags);
		RET(EEXIST);
	}
	if(packet_handler_count>=NETDEV_RX_HANDLERS_MAX){
		spinlock_unlock_irqrestore(&packet_lock,flags);
		RET(ENOSPC);
	}
	handler->active=0;
	handler->next=packet_handlers;
	packet_handlers=handler;
	handler->registered=true;
	packet_handler_count++;
	spinlock_unlock_irqrestore(&packet_lock,flags);
	return 0;
}

int net_packet_handler_unregister(net_packet_handler*handler){
	net_packet_handler**at;
	uintn_t flags;
	if(unlikely(!handler))RET(EINVAL);
	flags=spinlock_lock_irqsave(&packet_lock);
	for(at=&packet_handlers;*at&&*at!=handler;at=&(*at)->next);
	if(!*at){
		spinlock_unlock_irqrestore(&packet_lock,flags);
		RET(ENOENT);
	}
	if(handler->active){
		spinlock_unlock_irqrestore(&packet_lock,flags);
		RET(EBUSY);
	}
	*at=handler->next;
	handler->next=NULL;
	handler->registered=false;
	packet_handler_count--;
	spinlock_unlock_irqrestore(&packet_lock,flags);
	return 0;
}

static int netdev_dispatch_packet(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	const net_packet_info*info,bool outgoing
){
	net_packet_handler*selected[NETDEV_RX_HANDLERS_MAX];
	net_packet_handler*handler;
	size_t count=0,i;
	uintn_t dev_flags,tx_flags,packet_flags;
	int r=ENOPROTOOPT,one;
	if(unlikely(!dev||(!packet&&length)||!length))RET(EINVAL);
	tx_flags=spinlock_lock_irqsave(&dev->tx_lock);
	dev_flags=spinlock_lock_irqsave(&dev->lock);
	if(!dev->registered||dev->rx_blocked){
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
		spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
		RET(ENODEV);
	}
	if(!has_bit(dev->flags,NETDEV_F_UP)){
		if(!outgoing)dev->stats.rx_dropped++;
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
		spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
		RET(ENETDOWN);
	}
	if(unlikely(dev->rx_active==UINT_MAX)){
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
		spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
		RET(EOVERFLOW);
	}
	dev->rx_active++;
	spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
	packet_flags=spinlock_lock_irqsave(&packet_lock);
	for(handler=packet_handlers;handler;handler=handler->next){
		if(outgoing&&!handler->receive_outgoing)continue;
		if(handler->protocol!=NET_PROTOCOL_ALL&&handler->protocol!=protocol)continue;
		handler->active++;
		selected[count++]=handler;
	}
	spinlock_unlock_irqrestore(&packet_lock,packet_flags);
	for(i=0;i<count;i++){
		handler=selected[i];
		one=handler->receive(dev,protocol,packet,length,info,handler->private);
		if(!one)r=0;
		else if(r==ENOPROTOOPT)r=one;
		packet_flags=spinlock_lock_irqsave(&packet_lock);
		WARN_ON(!handler->active);
		if(handler->active)handler->active--;
		spinlock_unlock_irqrestore(&packet_lock,packet_flags);
	}
	if(!outgoing){
		dev_flags=spinlock_lock_irqsave(&dev->lock);
		if(!r){
			size_t packets=info&&info->rx_segments?info->rx_segments:1;
			dev->stats.rx_packets+=packets;
			dev->stats.rx_bytes+=info&&info->rx_segments?info->rx_wire_length:length;
			if(info&&info->packet_type==PACKET_MULTICAST)
				dev->stats.multicast+=packets;
		}else if(r==ENOPROTOOPT||r==EHOSTUNREACH||r==ENETUNREACH||r==ENETDOWN)dev->stats.rx_dropped++;
		else dev->stats.rx_errors++;
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	}
	tx_flags=spinlock_lock_irqsave(&dev->tx_lock);
	WARN_ON(!dev->rx_active);
	if(dev->rx_active&&!--dev->rx_active&&(dev->tx_blocked||dev->rx_blocked))
		wait_queue_wake_all(&dev->tx_wait);
	spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
	if(r)return SETERR(r);
	return 0;
}

int netdev_receive_info(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	const net_packet_info*info
){
	return netdev_dispatch_packet(dev,protocol,packet,length,info,false);
}

int netdev_receive(net_device*dev,uint16_t protocol,const void*packet,size_t length){
	return netdev_receive_info(dev,protocol,packet,length,NULL);
}

int netdev_packet_outgoing(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	const net_packet_info*info
){
	net_packet_info outgoing={0};
	if(info)outgoing=*info;
	outgoing.outgoing=true;
	(void)netdev_dispatch_packet(dev,protocol,packet,length,&outgoing,true);
	return 0;
}
