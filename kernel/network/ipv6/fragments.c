/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 fragment reassembly and extension-header processing.
 */

#define TAG "ipv6-fragments"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<netinet/in.h>
#include<netinet/icmp6.h>
#include<linux/ipv6.h>
#include<kernel/core/kernel.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include "ipv6-private.h"

static ipv6_fragment_queue*ipv6_fragment_find_locked(
	net_device*dev,const struct in6_addr*source,
	const struct in6_addr*destination,uint32_t identification
){
	ipv6_fragment_queue*queue;
	for(queue=ipv6_fragments;queue;queue=queue->next)
		if(
			queue->dev==dev&&queue->identification==identification&&
			ipv6_address_equal(&queue->source,source)&&ipv6_address_equal(&queue->destination,destination)
		)return queue;
	return NULL;
}

static bool ipv6_fragment_detach_locked(ipv6_fragment_queue*queue){
	ipv6_fragment_queue**at;
	if(!queue)return false;
	for(at=&ipv6_fragments;*at&&*at!=queue;at=&(*at)->next);
	if(!*at)return false;
	*at=queue->next;
	queue->next=NULL;
	return true;
}

void ipv6_fragment_queue_destroy(ipv6_fragment_queue*queue){
	ipv6_fragment_piece*piece;
	size_t charge,fragments;
	bool accounted;
	if(!queue)return;
	charge=queue->charge;
	fragments=queue->fragment_count;
	accounted=queue->accounted;
	while(queue->pieces){
		piece=queue->pieces;
		queue->pieces=piece->next;
		free(piece);
	}
	free(queue->prefix);
	netdev_put(queue->dev);
	free(queue);
	if(!accounted)return;
	spinlock_lock(&ipv6_fragment_lock);
	if(WARN_ON(ipv6_fragment_queue_count==0))ipv6_fragment_queue_count=0;
	else ipv6_fragment_queue_count--;
	if(WARN_ON(ipv6_fragment_count<fragments))ipv6_fragment_count=0;
	else ipv6_fragment_count-=fragments;
	if(WARN_ON(ipv6_fragment_memory<charge))ipv6_fragment_memory=0;
	else ipv6_fragment_memory-=charge;
	spinlock_unlock(&ipv6_fragment_lock);
}

static void ipv6_fragment_unaccount_locked(ipv6_fragment_queue *queue)
{
	if (!queue || !queue->accounted)
		return;
	queue->accounted = false;
	if (ipv6_fragment_queue_count)
		ipv6_fragment_queue_count--;
	if (ipv6_fragment_count >= queue->fragment_count)
		ipv6_fragment_count -= queue->fragment_count;
	else
		ipv6_fragment_count = 0;
	if (ipv6_fragment_memory >= queue->charge)
		ipv6_fragment_memory -= queue->charge;
	else
		ipv6_fragment_memory = 0;
}

static void ipv6_fragment_touch_locked(ipv6_fragment_queue *queue)
{
	if (!queue || queue == ipv6_fragments)
		return;
	(void)ipv6_fragment_detach_locked(queue);
	queue->next = ipv6_fragments;
	ipv6_fragments = queue;
}

static size_t ipv6_fragment_source_count_locked(net_device *dev,
						 const struct in6_addr *source)
{
	ipv6_fragment_queue *queue;
	size_t count = 0;

	for (queue = ipv6_fragments; queue; queue = queue->next)
		if (queue->dev == dev && ipv6_address_equal(&queue->source, source))
			count++;
	return count;
}

static ipv6_fragment_queue *ipv6_fragment_evict_locked(
	net_device *dev, const struct in6_addr *source, bool per_source)
{
	ipv6_fragment_queue **at, **oldest = NULL, *queue;

	for (at = &ipv6_fragments; *at; at = &(*at)->next)
		if (!per_source ||
		    ((*at)->dev == dev &&
		     ipv6_address_equal(&(*at)->source, source)))
			oldest = at;
	if (!oldest)
		return NULL;
	queue = *oldest;
	*oldest = queue->next;
	queue->next = NULL;
	ipv6_fragment_unaccount_locked(queue);
	return queue;
}

/*
 * The fragment lock owns all linked queues. This transfers an unlinked,
 * unaccounted queue to the caller, which must destroy it after unlocking.
 */
static void ipv6_fragment_queue_destroy_list(ipv6_fragment_queue *queues)
{
	ipv6_fragment_queue *queue, *next;

	for (queue = queues; queue; queue = next) {
		next = queue->next;
		queue->next = NULL;
		ipv6_fragment_queue_destroy(queue);
	}
}

static ipv6_fragment_queue*ipv6_fragment_queue_new(
	net_device*dev,const struct ipv6hdr*header,const void*packet,
	size_t prefix_length,size_t next_header_offset,
	const ipv6_fragment_header*fragment,uint64_t now
){
	ipv6_fragment_queue*queue;
	if(unlikely(!dev||!header||!packet||!fragment||prefix_length<sizeof(*header)||next_header_offset>=prefix_length)){
		SETERR(EINVAL);
		return NULL;
	}
	queue=zalloc(sizeof(*queue));
	if(unlikely(!queue))return NULL;
	queue->prefix=malloc(prefix_length);
	if(unlikely(!queue->prefix)){
		free(queue);
		return NULL;
	}
	queue->dev=netdev_get(dev);
	if(unlikely(!queue->dev)){
		free(queue->prefix);
		free(queue);
		if(!errno)SETERR(ENOMEM);
		return NULL;
	}
	memcpy(queue->prefix,packet,prefix_length);
	((struct ipv6hdr*)queue->prefix)->payload_len=0;
	queue->source=header->saddr;
	queue->destination=header->daddr;
	queue->identification=ipv6_read_be32(&fragment->identification);
	queue->expires_at_ms=now+IPV6_FRAGMENT_TIMEOUT_MS;
	queue->prefix_length=prefix_length;
	queue->next_header_offset=next_header_offset;
	queue->next_header=fragment->next_header;
	queue->charge=sizeof(*queue)+prefix_length;
	return queue;
}

uint64_t ipv6_fragment_expire(uint64_t now){
	ipv6_fragment_queue*expired=NULL,*queue;
	uint64_t next=IPV6_INFINITE_DEADLINE;
	spinlock_lock(&ipv6_fragment_lock);
	for(ipv6_fragment_queue**at=&ipv6_fragments;*at;){
		queue=*at;
		if(queue->expires_at_ms>now){
			next=MIN(next,queue->expires_at_ms);
			at=&queue->next;
			continue;
		}
		*at=queue->next;
		queue->next=expired;
		expired=queue;
	}
	spinlock_unlock(&ipv6_fragment_lock);
	while(expired){
		queue=expired;
		expired=queue->next;
		queue->next=NULL;
		ipv6_fragment_queue_destroy(queue);
	}
	return next;
}

static int ipv6_fragment_build(
	ipv6_fragment_queue*queue,uint8_t**out,size_t*length,size_t*boundary
){
	ipv6_fragment_piece*piece;
	uint8_t*packet;
	size_t bytes,cursor=0,payload_length;
	int r=0;
	if(unlikely(!queue||!out||!length||!boundary)){
		ipv6_fragment_queue_destroy(queue);
		RET(EINVAL);
	}
	if(unlikely(queue->prefix_length>SIZE_MAX-queue->total_length)){
		ipv6_fragment_queue_destroy(queue);
		RET(EOVERFLOW);
	}
	bytes=queue->prefix_length+queue->total_length;
	payload_length=bytes-sizeof(struct ipv6hdr);
	if(unlikely(payload_length>UINT16_MAX)){
		ipv6_fragment_queue_destroy(queue);
		RET(EMSGSIZE);
	}
	packet=malloc(bytes);
	if(unlikely(!packet)){
		r=errno?:ENOMEM;
		ipv6_fragment_queue_destroy(queue);
		return SETERR(r);
	}
	memcpy(packet,queue->prefix,queue->prefix_length);
	for(piece=queue->pieces;piece;piece=piece->next){
		if(unlikely(piece->offset!=cursor||piece->length>queue->total_length-cursor)){
			r=EPROTO;
			break;
		}
		memcpy(
			packet+queue->prefix_length+piece->offset,
			piece->data,piece->length
		);
		cursor+=piece->length;
	}
	if(unlikely(!r&&cursor!=queue->total_length))r=EPROTO;
	if(!r){
		packet[queue->next_header_offset]=queue->next_header;
		((struct ipv6hdr*)packet)->payload_len=htons((uint16_t)payload_length);
		*out=packet;
		*length=bytes;
		*boundary=queue->prefix_length-sizeof(struct ipv6hdr);
	}else free(packet);
	ipv6_fragment_queue_destroy(queue);
	if(r)return SETERR(r);
	return 0;
}

int ipv6_fragment_reassemble(
	net_device*dev,const void*packet,const struct ipv6hdr*header,
	size_t fragment_offset,size_t next_header_offset,
	const ipv6_fragment_header*fragment,const void*data,size_t data_length,
	size_t offset,bool more,uint8_t**out,size_t*length,size_t*boundary
){
	ipv6_fragment_queue*queue,*allocated,*completed=NULL,*rejected=NULL;
	ipv6_fragment_queue *evicted = NULL, *victim;
	ipv6_fragment_piece*piece,**at,*previous=NULL;
	size_t prefix_length,end,piece_charge,base_charge=0;
	uint64_t now=ipv6_now_ms();
	bool malformed=false,created=false;
	int r=0;
	if(unlikely(!dev||!packet||!header||!fragment||!data||!data_length||!out||!length||!boundary))RET(EINVAL);
	*out=NULL;
	*length=0;
	*boundary=0;
	ipv6_fragment_expire(now);
	if(unlikely(fragment_offset>UINT16_MAX||fragment_offset>SIZE_MAX-sizeof(*header)))RET(EPROTO);
	prefix_length=sizeof(*header)+fragment_offset;
	if(unlikely(data_length>UINT16_MAX||offset>UINT16_MAX-data_length))
		RET(EPROTO);
	end=offset+data_length;
	if(unlikely(fragment_offset>UINT16_MAX-end))RET(EPROTO);
	if(unlikely(more&&(data_length&7U)))RET(EPROTO);
	piece=malloc(sizeof(*piece)+data_length);
	if(unlikely(!piece))RET(ENOMEM);
	piece->next=NULL;
	piece->offset=offset;
	piece->length=data_length;
	memcpy(piece->data,data,data_length);
	piece_charge=sizeof(*piece)+data_length;
	allocated=ipv6_fragment_queue_new(
		dev,header,packet,prefix_length,next_header_offset,fragment,now
	);
	if(unlikely(!allocated)){
		free(piece);
		return errno?:ENOMEM;
	}
	spinlock_lock(&ipv6_fragment_lock);
	queue=ipv6_fragment_find_locked(
		dev,&header->saddr,&header->daddr,allocated->identification
	);
	if(!queue){
		base_charge=allocated->charge;
		while (ipv6_fragment_source_count_locked(dev, &header->saddr) >=
		       IPV6_FRAGMENT_PER_SOURCE_MAX) {
			victim = ipv6_fragment_evict_locked(
				dev, &header->saddr, true);
			if (!victim)
				break;
			victim->next = evicted;
			evicted = victim;
		}
		while (ipv6_fragment_queue_count >= IPV6_FRAGMENT_QUEUE_MAX) {
			victim = ipv6_fragment_evict_locked(dev, NULL, false);
			if (!victim)
				break;
			victim->next = evicted;
			evicted = victim;
		}
		while (ipv6_fragment_memory >
		       IPV6_FRAGMENT_MEMORY_MAX - base_charge) {
			victim = ipv6_fragment_evict_locked(dev, NULL, false);
			if (!victim)
				break;
			victim->next = evicted;
			evicted = victim;
		}
		if (ipv6_fragment_queue_count >= IPV6_FRAGMENT_QUEUE_MAX ||
		    base_charge > IPV6_FRAGMENT_MEMORY_MAX -
		    ipv6_fragment_memory) {
			r=ENOBUFS;
			goto unlock;
		}
		queue=allocated;
		allocated=NULL;
		created=true;
		queue->accounted=true;
		queue->next=ipv6_fragments;
		ipv6_fragments=queue;
		ipv6_fragment_queue_count++;
		ipv6_fragment_memory+=base_charge;
		ipv6_maintenance_schedule(queue->expires_at_ms);
	} else {
		ipv6_fragment_touch_locked(queue);
	}
	if (allocated &&
	    (queue->prefix_length != allocated->prefix_length ||
	     queue->next_header_offset != allocated->next_header_offset ||
	     queue->next_header != allocated->next_header ||
	     memcmp(queue->prefix, allocated->prefix,
		    queue->prefix_length))) {
		malformed=true;
	}
	if(malformed){
		(void)ipv6_fragment_detach_locked(queue);
		rejected=queue;
		r=EPROTO;
		goto unlock;
	}
	if(
		queue->fragment_count>=IPV6_FRAGMENT_PER_QUEUE_MAX||ipv6_fragment_count>=IPV6_FRAGMENT_TOTAL_MAX||
		piece_charge>IPV6_FRAGMENT_MEMORY_MAX-ipv6_fragment_memory
	){
		if(created){
			(void)ipv6_fragment_detach_locked(queue);
			rejected=queue;
		}
		r=ENOBUFS;
		goto unlock;
	}
	if((queue->have_last&&((more&&end>=queue->total_length)||(!more&&end!=queue->total_length)||end>queue->total_length))){
		malformed=true;
		goto reject_locked;
	}
	at=&queue->pieces;
	while(*at&&(*at)->offset<offset){
		previous=*at;
		at=&(*at)->next;
	}
	if((previous&&previous->offset+previous->length>offset)||(*at&&end>(*at)->offset)){
		malformed=true;
		goto reject_locked;
	}
	if(!more){
		for(ipv6_fragment_piece*it=queue->pieces;it;it=it->next)
			if(it->offset+it->length>end){
				malformed=true;
				break;
			}
		if(malformed)goto reject_locked;
		queue->have_last=true;
		queue->total_length=end;
	}
	piece->next=*at;
	*at=piece;
	piece=NULL;
	queue->received+=data_length;
	queue->fragment_count++;
	queue->charge+=piece_charge;
	ipv6_fragment_count++;
	ipv6_fragment_memory+=piece_charge;
	if(queue->have_last&&queue->received==queue->total_length&&queue->pieces&&queue->pieces->offset==0){
		size_t cursor=0;
		for(ipv6_fragment_piece*it=queue->pieces;it;it=it->next){
			if(it->offset!=cursor){
				cursor=SIZE_MAX;
				break;
			}
			cursor+=it->length;
		}
		if(cursor==queue->total_length){
			(void)ipv6_fragment_detach_locked(queue);
			completed=queue;
		}
	}
	goto unlock;

	reject_locked:
	(void)ipv6_fragment_detach_locked(queue);
	rejected=queue;
	r=EPROTO;
	unlock:
	spinlock_unlock(&ipv6_fragment_lock);
	free(piece);
	ipv6_fragment_queue_destroy_list(evicted);
	evicted = NULL;
	ipv6_fragment_queue_destroy(allocated);
	ipv6_fragment_queue_destroy(rejected);
	if(r)return SETERR(r);
	if(!completed)return EINPROGRESS;
	return ipv6_fragment_build(completed,out,length,boundary);
}

int ipv6_extension_header(
	uint8_t next,const uint8_t*payload,size_t remaining,
	size_t*length,uint8_t*following
){
	size_t bytes;
	if(unlikely(!payload||!length||!following||remaining<2))RET(EPROTO);
	if(unlikely(next==IPPROTO_FRAGMENT))RET(EINVAL);
	bytes=((size_t)payload[1]+1U)*8U;
	if(unlikely(bytes>remaining))RET(EPROTO);
	if(next==IPPROTO_ROUTING&&bytes>=4&&payload[3])RET(EOPNOTSUPP);
	if(next==IPPROTO_HOPOPTS||next==IPPROTO_DSTOPTS){
		size_t offset=2;
		while(offset<bytes){
			uint8_t type=payload[offset];
			size_t option_length;
			if(type==0){
				offset++;
				continue;
			}
			if(bytes-offset<2)RET(EPROTO);
			option_length=(size_t)payload[offset+1]+2U;
			if(option_length>bytes-offset)RET(EPROTO);
			if(type==5&&option_length!=4)RET(EPROTO);
			if(type!=1&&type!=5&&(type&0xc0U))RET(EOPNOTSUPP);
			offset+=option_length;
		}
	}
	*following=payload[0];
	*length=bytes;
	return 0;
}

static int ipv6_quoted_transport(
	const void*packet,size_t length,struct ipv6hdr*header,uint8_t*protocol,
	const uint8_t**transport,size_t*transport_length
){
	const uint8_t*payload;
	size_t payload_length,offset=0,extension_length;
	uint8_t next;
	unsigned extensions=0,stage=0;
	bool seen_hop=false,seen_routing=false,seen_fragment=false;
	bool seen_pre_destination=false,seen_final_destination=false;
	int r;
	if(unlikely(!packet||!header||!protocol||!transport||!transport_length||length<sizeof(*header)))RET(EINVAL);
	memcpy(header,packet,sizeof(*header));
	if(unlikely(header->version!=6||ipv6_address_multicast(&header->saddr)||ipv6_address_unspecified(&header->daddr)))RET(EPROTO);
	payload=(const uint8_t*)packet+sizeof(*header);
	payload_length=MIN((size_t)ntohs(header->payload_len),length-sizeof(*header));
	*protocol=header->nexthdr;
	while(*protocol==IPPROTO_HOPOPTS||*protocol==IPPROTO_ROUTING||*protocol==IPPROTO_DSTOPTS||*protocol==IPPROTO_FRAGMENT){
		if(unlikely(++extensions>8||offset>payload_length))RET(EPROTO);
		if(*protocol==IPPROTO_FRAGMENT){
			ipv6_fragment_header fragment;
			uint16_t flags;
			if(unlikely(seen_fragment||stage==2||stage>3||payload_length-offset<sizeof(fragment)))RET(EPROTO);
			memcpy(&fragment,payload+offset,sizeof(fragment));
			flags=ntohs(fragment.offset_flags);
			if(unlikely(fragment.reserved||(flags&0x0006U)))RET(EPROTO);
			if(flags&0xfff8U)RET(ENODATA);
			seen_fragment=true;
			stage=4;
			offset+=sizeof(fragment);
			*protocol=fragment.next_header;
			continue;
		}
		switch(*protocol){
			case IPPROTO_HOPOPTS:
				if(unlikely(seen_hop||offset||stage!=0))RET(EPROTO);
				seen_hop=true;
				stage=1;
				break;
			case IPPROTO_ROUTING:
				if(unlikely(seen_routing||stage>2))RET(EPROTO);
				seen_routing=true;
				stage=3;
				break;
			case IPPROTO_DSTOPTS:
				if(stage<=1){
					if(unlikely(seen_pre_destination))RET(EPROTO);
					seen_pre_destination=true;
					stage=2;
				}else{
					if(unlikely(stage==2||seen_final_destination))RET(EPROTO);
					seen_final_destination=true;
					stage=5;
				}
				break;
		}
		r=ipv6_extension_header(
			*protocol,payload+offset,payload_length-offset,
			&extension_length,&next
		);
		if(r)return errno?:EPROTO;
		offset+=extension_length;
		*protocol=next;
	}
	if(*protocol==IPPROTO_NONE||*protocol==IPPROTO_AH||*protocol==IPPROTO_ESP)RET(ENOPROTOOPT);
	if(unlikely(offset>payload_length))RET(EPROTO);
	*transport=payload+offset;
	*transport_length=payload_length-offset;
	return 0;
}

int ipv6_icmp_transport_error(
	net_device*dev,const struct ipv6hdr*outer,const void*payload,size_t length
){
	struct icmp6_hdr icmp;
	struct ipv6hdr embedded;
	const uint8_t*transport=NULL;
	size_t transport_length=0;
	uint8_t protocol=0;
	uint32_t path_mtu=0,ifindex=0;
	inet_flow flow;
	inet_transport_error_info error;
	int error_code;
	int r;
	if(unlikely(!dev||!outer||!payload||length<sizeof(icmp)+sizeof(embedded)||ipv6_address_unspecified(&outer->saddr)))RET(EPROTO);
	memcpy(&icmp,payload,sizeof(icmp));
	memcpy(&embedded,(const uint8_t*)payload+sizeof(icmp),sizeof(embedded));
	if(unlikely(embedded.version!=6))RET(EPROTO);
	if(icmp.icmp6_type==ICMP6_DST_UNREACH)switch(icmp.icmp6_code){
		case ICMP6_DST_UNREACH_NOROUTE:error_code=ENETUNREACH;break;
		case ICMP6_DST_UNREACH_ADMIN:
		case ICMP6_DST_UNREACH_POLICY:
		case ICMP6_DST_UNREACH_REJECT:error_code=EACCES;break;
		case ICMP6_DST_UNREACH_BEYONDSCOPE:
		case ICMP6_DST_UNREACH_ADDR:error_code=EHOSTUNREACH;break;
		case ICMP6_DST_UNREACH_NOPORT:error_code=ECONNREFUSED;break;
		default:return 0;
	}else if(icmp.icmp6_type==ICMP6_PACKET_TOO_BIG){
		if(icmp.icmp6_code)return 0;
		error_code=EMSGSIZE;
	}else if(icmp.icmp6_type==ICMP6_TIME_EXCEEDED){
		if(icmp.icmp6_code>ICMP6_TIME_EXCEED_REASSEMBLY)return 0;
		error_code=EHOSTUNREACH;
	}else if(
		icmp.icmp6_type==ICMP6_PARAM_PROB&&
		icmp.icmp6_code<=ICMP6_PARAMPROB_OPTION
	)error_code=EPROTO;
	else return 0;
	if(!ipv6_address_is_local(&embedded.saddr))return 0;
	if(error_code==EMSGSIZE){
		r=ipv6_pmtu_update(
			&embedded.saddr,&embedded.daddr,ntohl(icmp.icmp6_mtu),
			&path_mtu,&ifindex
		);
		if(r)return r==ENOMEM||r==ENOSPC?r:0;
		if(!path_mtu)return 0;
	}else ifindex=dev->ifindex;
	r=ipv6_quoted_transport(
		(const uint8_t*)payload+sizeof(icmp),length-sizeof(icmp),
		&embedded,&protocol,&transport,&transport_length
	);
	if(r||transport_length<2U*sizeof(in_port_t))return 0;
	memzero(&flow,sizeof(flow));
	inet_address_set_ipv6(&flow.local.address,embedded.saddr.s6_addr);
	inet_address_set_ipv6(&flow.remote.address,embedded.daddr.s6_addr);
	memcpy(&flow.local.port,transport,sizeof(flow.local.port));
	memcpy(
		&flow.remote.port,transport+sizeof(flow.local.port),
		sizeof(flow.remote.port)
	);
	flow.local.ifindex=ifindex;
	flow.remote.ifindex=ifindex;
	error=(inet_transport_error_info){
		.error=error_code,
		.type=icmp.icmp6_type,
		.code=icmp.icmp6_code,
		.ifindex=ifindex,
		.path_mtu=path_mtu,
		.payload=transport,
		.length=transport_length,
	};
	r=inet_transport_error(protocol,&flow,&error);
	return r==ENOPROTOOPT?0:r;
}

int ipv6_packet_too_big_input(
	net_device*dev,const struct ipv6hdr*outer,const void*payload,size_t length
){
	return ipv6_icmp_transport_error(dev,outer,payload,length);
}
