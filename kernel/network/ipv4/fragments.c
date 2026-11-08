/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Bounded IPv4 fragment reassembly.
 */

#define TAG "ipv4-fragments"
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
#include<netinet/ip.h>
#include<kernel/core/kernel.h>
#include<kernel/net/inet.h>
#include<kernel/net/netdevice.h>
#include<kernel/time/timer.h>
#include "ipv4-private.h"

static ipv4_fragment_queue*ipv4_fragment_find_locked(
	net_device*dev,uint32_t source,uint32_t destination,
	uint16_t identification,uint8_t protocol
){
	ipv4_fragment_queue*queue;
	for(queue=ipv4_fragments;queue;queue=queue->next)
		if(
			queue->dev==dev&&queue->source==source&&
			queue->destination==destination&&
			queue->identification==identification&&queue->protocol==protocol
		)return queue;
	return NULL;
}

static bool ipv4_fragment_detach_locked(ipv4_fragment_queue*queue){
	ipv4_fragment_queue**at;
	if(!queue)return false;
	for(at=&ipv4_fragments;*at&&*at!=queue;at=&(*at)->next);
	if(!*at)return false;
	*at=queue->next;
	queue->next=NULL;
	return true;
}

static void ipv4_fragment_queue_destroy(ipv4_fragment_queue*queue){
	ipv4_fragment_piece*piece;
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
	spinlock_lock(&ipv4_fragment_lock);
	if(WARN_ON(ipv4_fragment_queue_count==0))ipv4_fragment_queue_count=0;
	else ipv4_fragment_queue_count--;
	if(WARN_ON(ipv4_fragment_count<fragments))ipv4_fragment_count=0;
	else ipv4_fragment_count-=fragments;
	if(WARN_ON(ipv4_fragment_memory<charge))ipv4_fragment_memory=0;
	else ipv4_fragment_memory-=charge;
	spinlock_unlock(&ipv4_fragment_lock);
}

static void ipv4_fragment_unaccount_locked(ipv4_fragment_queue *queue)
{
	if (!queue || !queue->accounted)
		return;
	queue->accounted = false;
	if (ipv4_fragment_queue_count)
		ipv4_fragment_queue_count--;
	if (ipv4_fragment_count >= queue->fragment_count)
		ipv4_fragment_count -= queue->fragment_count;
	else
		ipv4_fragment_count = 0;
	if (ipv4_fragment_memory >= queue->charge)
		ipv4_fragment_memory -= queue->charge;
	else
		ipv4_fragment_memory = 0;
}

static void ipv4_fragment_touch_locked(ipv4_fragment_queue *queue)
{
	if (!queue || queue == ipv4_fragments)
		return;
	(void)ipv4_fragment_detach_locked(queue);
	queue->next = ipv4_fragments;
	ipv4_fragments = queue;
}

static size_t ipv4_fragment_source_count_locked(net_device *dev,
						 uint32_t source)
{
	ipv4_fragment_queue *queue;
	size_t count = 0;

	for (queue = ipv4_fragments; queue; queue = queue->next)
		if (queue->dev == dev && queue->source == source)
			count++;
	return count;
}

static ipv4_fragment_queue *ipv4_fragment_evict_locked(
	net_device *dev, uint32_t source, bool per_source)
{
	ipv4_fragment_queue **at, **oldest = NULL, *queue;

	for (at = &ipv4_fragments; *at; at = &(*at)->next)
		if (!per_source ||
		    ((*at)->dev == dev && (*at)->source == source))
			oldest = at;
	if (!oldest)
		return NULL;
	queue = *oldest;
	*oldest = queue->next;
	queue->next = NULL;
	ipv4_fragment_unaccount_locked(queue);
	return queue;
}

/*
 * The fragment lock owns all linked queues. This transfers an unlinked,
 * unaccounted queue to the caller, which must destroy it after unlocking.
 */
static void ipv4_fragment_queue_destroy_list(ipv4_fragment_queue *queues)
{
	ipv4_fragment_queue *queue, *next;

	for (queue = queues; queue; queue = next) {
		next = queue->next;
		queue->next = NULL;
		ipv4_fragment_queue_destroy(queue);
	}
}

static ipv4_fragment_queue*ipv4_fragment_queue_new(
	net_device*dev,const void*packet,const struct iphdr*header,
	size_t header_length,size_t offset,uint64_t now
){
	ipv4_fragment_queue*queue;
	if(unlikely(
		!dev||!packet||!header||header_length<IPV4_HEADER_LENGTH||
		header_length>UINT16_MAX||offset>UINT16_MAX-header_length
	)){
		SETERR(EINVAL);
		return NULL;
	}
	queue=zalloc(sizeof(*queue));
	if(unlikely(!queue))return NULL;
	queue->dev=netdev_get(dev);
	if(unlikely(!queue->dev)){
		free(queue);
		if(!errno)SETERR(ENOMEM);
		return NULL;
	}
	queue->source=header->saddr;
	queue->destination=header->daddr;
	queue->identification=ntohs(header->id);
	queue->protocol=header->protocol;
	queue->expires_at_ms=now+IPV4_FRAGMENT_TIMEOUT_MS;
	queue->charge=sizeof(*queue);
	if(!offset){
		queue->prefix=malloc(header_length);
		if(unlikely(!queue->prefix)){
			netdev_put(queue->dev);
			free(queue);
			return NULL;
		}
		memcpy(queue->prefix,packet,header_length);
		queue->prefix_length=header_length;
		queue->charge+=header_length;
		queue->have_first=true;
	}
	return queue;
}

void ipv4_fragment_expire(uint64_t now){
	ipv4_fragment_queue*expired=NULL,*queue;
	spinlock_lock(&ipv4_fragment_lock);
	for(ipv4_fragment_queue**at=&ipv4_fragments;*at;){
		queue=*at;
		if(queue->expires_at_ms>now){
			at=&queue->next;
			continue;
		}
		*at=queue->next;
		queue->next=expired;
		expired=queue;
	}
	spinlock_unlock(&ipv4_fragment_lock);
	while(expired){
		queue=expired;
		expired=queue->next;
		queue->next=NULL;
		ipv4_fragment_queue_destroy(queue);
	}
}

void ipv4_fragment_device_cleanup(net_device*dev){
	ipv4_fragment_queue*removed=NULL,*queue;
	if(!dev)return;
	spinlock_lock(&ipv4_fragment_lock);
	for(ipv4_fragment_queue**at=&ipv4_fragments;*at;){
		queue=*at;
		if(queue->dev!=dev){
			at=&queue->next;
			continue;
		}
		*at=queue->next;
		queue->next=removed;
		removed=queue;
	}
	spinlock_unlock(&ipv4_fragment_lock);
	while(removed){
		queue=removed;
		removed=queue->next;
		queue->next=NULL;
		ipv4_fragment_queue_destroy(queue);
	}
}

static int ipv4_fragment_build(
	ipv4_fragment_queue*queue,uint8_t**out,size_t*out_length
){
	ipv4_fragment_piece*piece;
	uint8_t*packet;
	struct iphdr*header;
	size_t bytes,cursor=0;
	int r=0;
	if(unlikely(!queue||!out||!out_length)){
		ipv4_fragment_queue_destroy(queue);
		RET(EINVAL);
	}
	if(unlikely(
		!queue->have_first||!queue->have_last||
		queue->prefix_length>SIZE_MAX-queue->total_length
	)){
		ipv4_fragment_queue_destroy(queue);
		RET(EPROTO);
	}
	bytes=queue->prefix_length+queue->total_length;
	if(unlikely(bytes>UINT16_MAX)){
		ipv4_fragment_queue_destroy(queue);
		RET(EMSGSIZE);
	}
	packet=malloc(bytes);
	if(unlikely(!packet)){
		r=errno?:ENOMEM;
		ipv4_fragment_queue_destroy(queue);
		return SETERR(r);
	}
	memcpy(packet,queue->prefix,queue->prefix_length);
	for(piece=queue->pieces;piece;piece=piece->next){
		if(unlikely(piece->offset!=cursor||piece->length>queue->total_length-cursor)){
			r=EPROTO;
			break;
		}
		memcpy(packet+queue->prefix_length+piece->offset,piece->data,piece->length);
		cursor+=piece->length;
	}
	if(!r&&cursor!=queue->total_length)r=EPROTO;
	if(!r){
		header=(struct iphdr*)packet;
		header->tot_len=htons((uint16_t)bytes);
		header->frag_off=0;
		header->check=0;
		header->check=internet_checksum(packet,queue->prefix_length);
		*out=packet;
		*out_length=bytes;
	}else free(packet);
	ipv4_fragment_queue_destroy(queue);
	if(r)return SETERR(r);
	return 0;
}

int ipv4_fragment_reassemble(
	net_device*dev,const void*packet,const struct iphdr*header,
	size_t header_length,const void*data,size_t data_length,
	size_t offset,bool more,uint8_t**out,size_t*out_length
){
	ipv4_fragment_queue*queue,*allocated,*completed=NULL,*rejected=NULL;
	ipv4_fragment_queue *evicted = NULL, *victim;
	ipv4_fragment_piece*piece,**at,*previous=NULL;
	size_t end,piece_charge,base_charge=0,prefix_charge=0;
	uint64_t now=timer_read_milliseconds();
	bool malformed=false,created=false;
	int r=0;
	if(unlikely(
		!dev||!packet||!header||!data||!data_length||!out||!out_length||
		header_length<IPV4_HEADER_LENGTH
	))RET(EINVAL);
	*out=NULL;
	*out_length=0;
	ipv4_fragment_expire(now);
	if(unlikely(
		header_length>UINT16_MAX||offset>UINT16_MAX-header_length||
		data_length>UINT16_MAX-header_length-offset||
		(more&&(data_length&7U))
	))RET(EPROTO);
	end=offset+data_length;
	piece=malloc(sizeof(*piece)+data_length);
	if(unlikely(!piece))RET(ENOMEM);
	piece->next=NULL;
	piece->offset=offset;
	piece->length=data_length;
	memcpy(piece->data,data,data_length);
	piece_charge=sizeof(*piece)+data_length;
	allocated=ipv4_fragment_queue_new(dev,packet,header,header_length,offset,now);
	if(unlikely(!allocated)){
		free(piece);
		return errno?:ENOMEM;
	}
	spinlock_lock(&ipv4_fragment_lock);
	queue=ipv4_fragment_find_locked(
		dev,header->saddr,header->daddr,ntohs(header->id),header->protocol
	);
	if(!queue){
		base_charge=allocated->charge;
		while (ipv4_fragment_source_count_locked(dev, header->saddr) >=
		       IPV4_FRAGMENT_PER_SOURCE_MAX) {
			victim = ipv4_fragment_evict_locked(
				dev, header->saddr, true);
			if (!victim)
				break;
			victim->next = evicted;
			evicted = victim;
		}
		while (ipv4_fragment_queue_count >= IPV4_FRAGMENT_QUEUE_MAX) {
			victim = ipv4_fragment_evict_locked(dev, 0, false);
			if (!victim)
				break;
			victim->next = evicted;
			evicted = victim;
		}
		while (ipv4_fragment_memory >
		       IPV4_FRAGMENT_MEMORY_MAX - base_charge) {
			victim = ipv4_fragment_evict_locked(dev, 0, false);
			if (!victim)
				break;
			victim->next = evicted;
			evicted = victim;
		}
		if (ipv4_fragment_queue_count >= IPV4_FRAGMENT_QUEUE_MAX ||
		    base_charge > IPV4_FRAGMENT_MEMORY_MAX -
		    ipv4_fragment_memory) {
			r=ENOBUFS;
			goto unlock;
		}
		queue=allocated;
		allocated=NULL;
		created=true;
		queue->accounted=true;
		queue->next=ipv4_fragments;
		ipv4_fragments=queue;
		ipv4_fragment_queue_count++;
		ipv4_fragment_memory+=base_charge;
	} else {
		ipv4_fragment_touch_locked(queue);
	}
	if (allocated && queue->have_first && allocated->have_first &&
	    (queue->prefix_length != allocated->prefix_length ||
	     memcmp(queue->prefix, allocated->prefix,
		    queue->prefix_length))) {
		malformed=true;
	}
	if(malformed){
		(void)ipv4_fragment_detach_locked(queue);
		rejected=queue;
		r=EPROTO;
		goto unlock;
	}
	/* When this packet created the queue, allocated was consumed above and
	 * is NULL. Prefix promotion only applies when a later first fragment
	 * arrives for an existing queue that started mid-datagram. */
	if(allocated&&!queue->have_first&&allocated->have_first){
		prefix_charge=allocated->charge-sizeof(*allocated);
		if(prefix_charge>IPV4_FRAGMENT_MEMORY_MAX-ipv4_fragment_memory){
			r=ENOBUFS;
			goto unlock;
		}
		queue->prefix=allocated->prefix;
		allocated->prefix=NULL;
		queue->prefix_length=allocated->prefix_length;
		queue->charge+=prefix_charge;
		queue->have_first=true;
		ipv4_fragment_memory+=prefix_charge;
	}
	if(
		queue->fragment_count>=IPV4_FRAGMENT_PER_QUEUE_MAX||
		ipv4_fragment_count>=IPV4_FRAGMENT_TOTAL_MAX||
		piece_charge>IPV4_FRAGMENT_MEMORY_MAX-ipv4_fragment_memory
	){
		if(created){
			(void)ipv4_fragment_detach_locked(queue);
			rejected=queue;
		}
		r=ENOBUFS;
		goto unlock;
	}
	if(
		(queue->have_last&&(
			(more&&end>=queue->total_length)||
			(!more&&end!=queue->total_length)||end>queue->total_length
		))
	){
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
		for(ipv4_fragment_piece*it=queue->pieces;it;it=it->next)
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
	ipv4_fragment_count++;
	ipv4_fragment_memory+=piece_charge;
	if(
		queue->have_first&&queue->have_last&&
		queue->received==queue->total_length&&queue->pieces&&
		queue->pieces->offset==0
	){
		size_t cursor=0;
		for(ipv4_fragment_piece*it=queue->pieces;it;it=it->next){
			if(it->offset!=cursor){
				cursor=SIZE_MAX;
				break;
			}
			cursor+=it->length;
		}
		if(cursor==queue->total_length){
			(void)ipv4_fragment_detach_locked(queue);
			completed=queue;
		}
	}
	goto unlock;

	reject_locked:
	(void)ipv4_fragment_detach_locked(queue);
	rejected=queue;
	r=EPROTO;
	unlock:
	spinlock_unlock(&ipv4_fragment_lock);
	free(piece);
	ipv4_fragment_queue_destroy_list(evicted);
	evicted = NULL;
	ipv4_fragment_queue_destroy(allocated);
	ipv4_fragment_queue_destroy(rejected);
	if(r)return SETERR(r);
	if(!completed)return EINPROGRESS;
	return ipv4_fragment_build(completed,out,out_length);
}
