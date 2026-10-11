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
#include<netinet/in.h>
#include<linux/if_ether.h>
#include<kernel/net/ethernet.h>
#include<kernel/core/log.h>
#include<kernel/net/netdevice.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/handoff.h>
#include<kernel/virtio/virtio.h>
#include "virtio-net-private.h"

#define VNET_FNV_OFFSET 2166136261U
#define VNET_FNV_PRIME 16777619U
#define VNET_RX_FRAGMENT_POLL_MS 10U
#define VNET_RX_FRAGMENT_TIMEOUT_MS 1000U

static uint16_t vnet_read_be16(const uint8_t*data){
	return (uint16_t)((uint16_t)data[0]<<8|data[1]);
}

static uint32_t vnet_hash_bytes(uint32_t hash,const void*data,size_t length){
	const uint8_t*bytes=data;
	for(size_t i=0;i<length;i++)hash=(hash^bytes[i])*VNET_FNV_PRIME;
	return hash;
}

static uint32_t vnet_ipv4_hash(uint32_t hash,const uint8_t*packet,size_t length){
	size_t header_length;
	uint16_t fragments;
	uint8_t protocol;
	if(length<20||packet[0]>>4!=4)return hash;
	header_length=(size_t)(packet[0]&0x0fU)*4U;
	if(header_length<20||header_length>length)return hash;
	hash=vnet_hash_bytes(hash,packet+12,8);
	protocol=packet[9];
	hash=vnet_hash_bytes(hash,&protocol,sizeof(protocol));
	fragments=vnet_read_be16(packet+6);
	if(fragments&0x3fffU)return vnet_hash_bytes(hash,packet+4,2);
	if((protocol==IPPROTO_TCP||protocol==IPPROTO_UDP)&&length-header_length>=4)
		hash=vnet_hash_bytes(hash,packet+header_length,4);
	return hash;
}

static uint32_t vnet_ipv6_hash(uint32_t hash,const uint8_t*packet,size_t length){
	size_t offset=40;
	uint8_t protocol;
	if(length<40||packet[0]>>4!=6)return hash;
	hash=vnet_hash_bytes(hash,packet+1,3);
	hash=vnet_hash_bytes(hash,packet+8,32);
	protocol=packet[6];
	for(unsigned depth=0;depth<8;depth++){
		size_t header_length;
		if(protocol==IPPROTO_FRAGMENT){
			if(length-offset<8)return hash;
			protocol=packet[offset];
			hash=vnet_hash_bytes(hash,&protocol,sizeof(protocol));
			return vnet_hash_bytes(hash,packet+offset+4,4);
		}
		if(protocol!=IPPROTO_HOPOPTS&&protocol!=IPPROTO_ROUTING&&protocol!=IPPROTO_DSTOPTS&&protocol!=IPPROTO_AH)
			break;
		if(length-offset<2)return hash;
		header_length=protocol==IPPROTO_AH?
			((size_t)packet[offset+1]+2U)*4U:((size_t)packet[offset+1]+1U)*8U;
		if(header_length>length-offset)return hash;
		protocol=packet[offset];
		offset+=header_length;
	}
	hash=vnet_hash_bytes(hash,&protocol,sizeof(protocol));
	if((protocol==IPPROTO_TCP||protocol==IPPROTO_UDP)&&length-offset>=4)
		hash=vnet_hash_bytes(hash,packet+offset,4);
	return hash;
}

static uint16_t vnet_tx_pair_index(const void*packet,size_t length,uint16_t count){
	const uint8_t*frame=packet;
	uint32_t hash=VNET_FNV_OFFSET;
	uint16_t protocol;
	size_t offset=ETH_HLEN;
	uint8_t type[2];
	hash=vnet_hash_bytes(hash,frame,12);
	protocol=vnet_read_be16(frame+12);
	while(protocol==ETH_P_8021Q||protocol==ETH_P_8021AD){
		if(length-offset<4)return (uint16_t)(hash%count);
		hash=vnet_hash_bytes(hash,frame+offset,2);
		protocol=vnet_read_be16(frame+offset+2);
		offset+=4;
	}
	type[0]=(uint8_t)(protocol>>8);
	type[1]=(uint8_t)protocol;
	hash=vnet_hash_bytes(hash,type,sizeof(type));
	if(protocol==ETH_P_IP)hash=vnet_ipv4_hash(hash,frame+offset,length-offset);
	else if(protocol==ETH_P_IPV6)hash=vnet_ipv6_hash(hash,frame+offset,length-offset);
	return (uint16_t)(hash%count);
}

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
	if(handled){
		flags=spinlock_lock_irqsave(&net->lock);
		if(net->netdev&&net->admin_up&&net->carrier_up&&!net->stopping)
			(void)netdev_tx_wake(net->netdev);
		spinlock_unlock_irqrestore(&net->lock,flags);
	}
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

static int vnet_rx_wait_fragment(
	vnet_queue_pair*pair,vnet_buffer**buffer,uintn_t*flags
){
	unsigned elapsed=0;
	int r;
	if(unlikely(!pair||!buffer||!flags))RET(EINVAL);
	while(!(*buffer=vnet_rx_next_locked(pair))&&!pair->stopping){
		r=wait_queue_wait_guarded_irqsave_timeout(
			&pair->rx_wait,&pair->lock,flags,VNET_RX_FRAGMENT_POLL_MS
		);
		if(r==EINTR)continue;
		if(r!=ETIMEDOUT){
			if(r)return r;
			continue;
		}
		spinlock_unlock_irqrestore(&pair->lock,*flags);
		(void)vnet_rx_complete(pair);
		*flags=spinlock_lock_irqsave(&pair->lock);
		elapsed+=VNET_RX_FRAGMENT_POLL_MS;
		if(elapsed>=VNET_RX_FRAGMENT_TIMEOUT_MS){
			*buffer=vnet_rx_next_locked(pair);
			if(*buffer)return 0;
			return pair->stopping?ECANCELED:ETIMEDOUT;
		}
	}
	return *buffer?0:ECANCELED;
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
	net->carrier_up=false;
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

static void vnet_receive_hash_info(
	const virtio_net*net,const virtio_net_hdr*header,
	net_packet_info*info
){
	const virtio_net_hash_hdr*hash_header=(const virtio_net_hash_hdr*)header;
	uint16_t report;
	if(unlikely(!net||!header||!info||!net->hash_report))return;
	report=vnet_le16(hash_header->hash_report);
	switch(report){
		case VIRTIO_NET_HASH_REPORT_IPV4:
		case VIRTIO_NET_HASH_REPORT_IPV6:
		case VIRTIO_NET_HASH_REPORT_IPV6_EX:
			info->hash_type=NET_PACKET_HASH_L3;
			break;
		case VIRTIO_NET_HASH_REPORT_TCPV4:
		case VIRTIO_NET_HASH_REPORT_UDPV4:
		case VIRTIO_NET_HASH_REPORT_TCPV6:
		case VIRTIO_NET_HASH_REPORT_UDPV6:
		case VIRTIO_NET_HASH_REPORT_TCPV6_EX:
		case VIRTIO_NET_HASH_REPORT_UDPV6_EX:
			info->hash_type=NET_PACKET_HASH_L4;
			break;
		case VIRTIO_NET_HASH_REPORT_NONE:
		default:
			return;
	}
	info->hash=(uint32_t)vnet_le16(hash_header->hash_value_lo)|
		(uint32_t)vnet_le16(hash_header->hash_value_hi)<<16;
}

typedef struct vnet_rx_segment_context{
	net_device*dev;
	net_packet_info info;
}vnet_rx_segment_context;

static int vnet_receive_segment(
	const void*packet,size_t length,void*private
){
	vnet_rx_segment_context*context=private;
	(void)ethernet_receive_info(
		context->dev,packet,length,&context->info
	);
	return 0;
}

int vnet_rx_worker(void*arg){
	vnet_queue_pair*pair=arg;
	virtio_net*net=pair->net;
	virtio_net_hdr*header;
	vnet_buffer*fragments[VNET_QUEUE_MAX];
	vnet_buffer*buffer;
	uint8_t*packet;
	uint32_t used;
	uint16_t mtu,fragment_count;
	size_t header_length;
	size_t length;
	unsigned count;
	uintn_t flags;
	bool gso;
	bool deliver;
	bool rx_error;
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
			r=sched_handoff_wait(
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
		header=(virtio_net_hdr*)buffer->data;
		fragment_count=1;
		if(net->mergeable_rx&&used>=net->header_length)
			fragment_count=vnet_le16(((virtio_net_hdr*)buffer->data)->num_buffers);
		if(!fragment_count||fragment_count>pair->rx_count){
			fragment_count=1;
			deliver=false;
			rx_error=true;
		}else{
			deliver=true;
			rx_error=false;
		}
		fragments[0]=buffer;
		count=1;
		r=0;
		while(count<fragment_count){
			if((r=vnet_rx_wait_fragment(pair,&fragments[count],&flags))!=0){
				deliver=false;
				rx_error=true;
				break;
			}
			count++;
		}
		spinlock_unlock_irqrestore(&pair->lock,flags);
		if(r==ETIMEDOUT)log_warn(
			"%s: RX queue %u missing %u mergeable packet buffers",
			net->netdev?net->netdev->name:"virtio-net",pair->index,
			(unsigned)(fragment_count-count)
		);
		if(r&&r!=ECANCELED)vnet_stop_datapath(net);
		flags=spinlock_lock_irqsave(&net->lock);
		deliver=deliver&&net->admin_up&&!net->stopping;
		mtu=net->mtu;
		header_length=net->header_length;
		spinlock_unlock_irqrestore(&net->lock,flags);
		packet=buffer->data+header_length;
		if(used>=header_length&&used<=buffer->size)
			length=(size_t)used-header_length;
		else{
			length=0;
			rx_error=true;
		}
		if(count>1){
			if(length<=pair->rx_frame_size)
				memcpy(pair->rx_frame,packet,length);
			else{
				deliver=false;
				rx_error=true;
			}
			for(unsigned i=1;i<count;i++){
				used=fragments[i]->used_length;
				if(
					used>fragments[i]->size||length>pair->rx_frame_size||
					used>pair->rx_frame_size-length
				){
					deliver=false;
					rx_error=true;
					continue;
				}
				memcpy(pair->rx_frame+length,fragments[i]->data,used);
				length+=used;
			}
			packet=pair->rx_frame;
		}
		net_packet_offload offload={0};
		gso=false;
		if(deliver){
			if(vnet_prepare_rx_offload(net,header,packet,length,&offload)!=0){
				deliver=false;
				rx_error=true;
			}else gso=offload.gso_type!=NETDEV_GSO_NONE;
		}
		if(
			deliver&&(
				length<ETH_HLEN||length>VNET_GSO_MAX_SIZE||
				(!gso&&length>(size_t)mtu+ETH_HLEN)||
				(gso&&(size_t)offload.header_length+offload.gso_size>
					(size_t)mtu+ETH_HLEN)
			)
		){
			deliver=false;
			rx_error=true;
		}
		if(deliver){
			net_packet_info packet_info={0};
			vnet_receive_hash_info(net,header,&packet_info);
			if(gso){
				vnet_rx_segment_context context={
					.dev=net->netdev,
					.info=packet_info,
				};
				context.info.offload.checksum_state=NETDEV_CHECKSUM_VALIDATED;
				if(
					offload.gso_type==NETDEV_GSO_UDPV4||
					offload.gso_type==NETDEV_GSO_UDPV6
				)r=netdev_gso_segment_udp(
					packet,length,&offload,vnet_receive_segment,&context
				);
				else r=netdev_gso_segment_tcp(
					packet,length,&offload,vnet_receive_segment,&context
				);
				if(r)rx_error=true;
			}else{
				packet_info.offload=offload;
				(void)ethernet_receive_info(
					net->netdev,packet,length,&packet_info
				);
			}
		}
		if(rx_error&&net->netdev)netdev_account_rx_error(net->netdev);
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

static vnet_buffer*vnet_tx_buffer(vnet_queue_pair*pair,bool gso){
	vnet_buffer*buffers=gso?pair->gso_tx:pair->tx;
	uint16_t count=gso?pair->gso_tx_count:pair->tx_count;
	uint16_t index=gso?pair->gso_tx_scan:pair->tx_scan;
	vnet_buffer*selected=NULL;
	if(!count)return NULL;
	if(index>=count)index=0;
	for(uint16_t i=0;i<count;i++){
		vnet_buffer*buffer=&buffers[index];
		index++;
		if(index==count)index=0;
		if(!buffer->busy){
			selected=buffer;
			if(gso)pair->gso_tx_scan=index;
			else pair->tx_scan=index;
			break;
		}
	}
	return selected;
}

static bool vnet_tx_contiguous(const virtio_net*net){
	return !net->vdev->legacy||(net->vdev->features&BIT(VNET_F_ANY_LAYOUT));
}

static bool vnet_tx_available(vnet_queue_pair*pair,bool gso){
	vnet_buffer*buffers=gso?pair->gso_tx:pair->tx;
	uint16_t count=gso?pair->gso_tx_count:pair->tx_count;
	size_t descriptors=vnet_tx_contiguous(pair->net)?1U:2U;
	uintn_t flags;
	bool available=false;
	flags=spinlock_lock_irqsave(&pair->lock);
	if(!pair->stopping&&virtio_queue_num_free(pair->txq)>=descriptors)
		for(uint16_t i=0;i<count;i++)if(!buffers[i].busy){
			available=true;
			break;
		}
	spinlock_unlock_irqrestore(&pair->lock,flags);
	return available;
}

static int vnet_pair_xmit(
	vnet_queue_pair*pair,const void*packet,size_t length,
	const net_packet_offload*offload
){
	vnet_buffer*selected;
	virtio_net_hdr*header;
	virtio_sg sg[2];
	size_t free_count;
	size_t sg_count;
	uintn_t flags;
	bool gso=offload&&offload->gso_type!=NETDEV_GSO_NONE;
	bool kick=false;
	int r;
	(void)vnet_tx_reclaim(pair);
	flags=spinlock_lock_irqsave(&pair->lock);
	if(pair->stopping||!(selected=vnet_tx_buffer(pair,gso))){
		spinlock_unlock_irqrestore(&pair->lock,flags);
		return EAGAIN;
	}
	selected->busy=true;
	spinlock_unlock_irqrestore(&pair->lock,flags);
	header=(virtio_net_hdr*)selected->data;
	if(pair->net->header_length>selected->size||length>selected->size-pair->net->header_length){
		r=EMSGSIZE;
		goto release;
	}
	memzero(header,pair->net->header_length);
	memcpy(selected->data+pair->net->header_length,packet,length);
	if(offload){
		if((r=vnet_prepare_tx_offload(pair->net,header,length,offload))!=0)
			goto release;
	}else vnet_prepare_tx_checksum(
		pair->net,header,selected->data+pair->net->header_length,length
	);
	if(!vnet_tx_contiguous(pair->net)){
		sg[0]=(virtio_sg){
			.addr=selected->data,
			.length=pair->net->header_length,
			.dma=selected->dma,
			.dma_mapped=true,
		};
		sg[1]=(virtio_sg){
			.addr=selected->data+pair->net->header_length,
			.length=length,
			.dma=selected->dma+pair->net->header_length,
			.dma_mapped=true,
		};
		sg_count=2;
	}else{
		sg[0]=(virtio_sg){
			.addr=selected->data,
			.length=pair->net->header_length+length,
			.dma=selected->dma,
			.dma_mapped=true,
		};
		sg_count=1;
	}
	r=virtio_queue_add(pair->txq,sg,sg_count,selected);
	if(!r){
		flags=spinlock_lock_irqsave(&pair->lock);
		pair->tx_pending_kicks++;
		free_count=virtio_queue_num_free(pair->txq);
		kick=pair->tx_pending_kicks>=VNET_TX_KICK_BATCH||
			free_count==(size_t)pair->tx_count-sg_count||!free_count;
		if(kick)pair->tx_pending_kicks=0;
		spinlock_unlock_irqrestore(&pair->lock,flags);
		if(kick)virtio_queue_kick(pair->txq);
	}
	if(!r)return 0;
release:
	flags=spinlock_lock_irqsave(&pair->lock);
	selected->busy=false;
	spinlock_unlock_irqrestore(&pair->lock,flags);
	return r;
}

static int vnet_start_xmit_common(
	net_device*dev,const void*packet,size_t length,
	const net_packet_offload*offload
){
	virtio_net*net=vnet_from_dev(dev);
	uintn_t flags;
	uint16_t count,start,mtu;
	size_t max_length;
	bool gso=offload&&offload->gso_type!=NETDEV_GSO_NONE;
	int r=EAGAIN;
	if(unlikely(!net||!packet||length<ETH_HLEN))RET(EINVAL);
	flags=spinlock_lock_irqsave(&net->lock);
	mtu=net->mtu;
	max_length=gso?VNET_GSO_MAX_SIZE:(size_t)mtu+ETH_HLEN;
	if(unlikely(length>max_length))r=EMSGSIZE;
	else if(net->stopping||!net->admin_up)r=ENETDOWN;
	else if(!net->carrier_up){
		(void)netdev_tx_stop(dev);
		r=EAGAIN;
	}
	else{
		count=net->pair_count;
		r=0;
	}
	spinlock_unlock_irqrestore(&net->lock,flags);
	if(r)return SETERR(r);
	start=vnet_tx_pair_index(packet,length,count);
	for(uint16_t offset=0;offset<count;offset++){
		vnet_queue_pair*pair=&net->pairs[(uint16_t)((start+offset)%count)];
		r=vnet_pair_xmit(pair,packet,length,offload);
		if(!r)return 0;
		if(r!=EAGAIN&&r!=ENOSPC)return r;
	}
	(void)netdev_tx_stop(dev);
	for(uint16_t offset=0;offset<count;offset++)
		(void)vnet_tx_reclaim(&net->pairs[(uint16_t)((start+offset)%count)]);
	for(uint16_t offset=0;offset<count;offset++)
		if(vnet_tx_available(
			&net->pairs[(uint16_t)((start+offset)%count)],gso
		)){
			(void)netdev_tx_wake(dev);
			break;
		}
	RET(EAGAIN);
}

int vnet_start_xmit(net_device*dev,const void*packet,size_t length){
	return vnet_start_xmit_common(dev,packet,length,NULL);
}

int vnet_start_xmit_offload(
	net_device*dev,const void*packet,size_t length,
	const net_packet_offload*offload
){
	if(unlikely(!offload))RET(EINVAL);
	return vnet_start_xmit_common(dev,packet,length,offload);
}
