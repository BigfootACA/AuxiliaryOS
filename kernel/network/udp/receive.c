/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * UDP receive fanout, endpoint selection, and transport errors.
 */

#define TAG "udp-receive"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<netinet/in.h>
#include<netinet/udp.h>
#include<kernel/net/inet.h>
#include "udp-private.h"

static int udp_match_score_locked(
	const udp_endpoint*endpoint,const inet_flow*flow,
	net_device*dev,bool multicast
){
	inet_address bind_address;
	uint32_t bound_ifindex;
	uint32_t ifindex=dev?dev->ifindex:(flow?flow->local.ifindex:0);
	int score=0;
	if(
		!endpoint||!flow||!endpoint->bound||endpoint->closed||endpoint->read_shutdown||
		endpoint->flow.local.port!=flow->local.port
	)return -1;
	if(!udp_binding_wire_address(endpoint,flow->local.address.family,&bind_address))return -1;
	if(
		multicast&&
		!udp_endpoint_multicast_match_locked(endpoint,dev,&flow->local.address)
	)return -1;
	if(!inet_address_is_any(&bind_address)){
		if(!inet_address_equal(&bind_address,&flow->local.address))return -1;
		score+=4;
	}
	if(udp_endpoint_ifindex_locked(endpoint,&bound_ifindex)!=0)return -1;
	if(bound_ifindex){
		if(
			bound_ifindex!=ifindex&&
			!(inet_ifindex_loopback(ifindex)&&
			inet_address_is_local(&flow->local.address,bound_ifindex))
		)return -1;
		score+=4;
	}
	if(endpoint->connected){
		if(
			inet_address_is_any(&bind_address)&&
			!inet_address_equal(&endpoint->flow.local.address,&flow->local.address)
		)return -1;
		if(endpoint->flow.local.ifindex&&endpoint->flow.local.ifindex!=ifindex)return -1;
		if(
			endpoint->flow.remote.port!=flow->remote.port||
			!inet_address_equal(&endpoint->flow.remote.address,&flow->remote.address)
		)return -1;
		score+=8;
	}
	return score;
}

static void udp_endpoint_array_put(udp_endpoint**endpoints,size_t count){
	if(!endpoints)return;
	for(size_t i=0;i<count;i++)udp_endpoint_put(endpoints[i]);
}

static int udp_fanout_collect(
	const inet_flow*flow,net_device*dev,bool multicast,bool zero_checksum,
	udp_endpoint**initial,size_t initial_capacity,
	udp_endpoint***out,size_t*out_count
){
	udp_endpoint**selected=initial,**grown;
	udp_endpoint*endpoint;
	size_t capacity=initial_capacity,count,used;
	bool overflow;
	if(unlikely(!flow||!initial||!initial_capacity||!out||!out_count))RET(EINVAL);
	*out=initial;
	*out_count=0;
	for(;;){
		count=0;
		used=0;
		overflow=false;
		spinlock_lock(&udp_table_lock);
		for(endpoint=udp_table[udp_port_hash(flow->local.port)];endpoint;endpoint=endpoint->hash_next){
			int score;
			spinlock_lock(&endpoint->lock);
			score=udp_match_score_locked(endpoint,flow,dev,multicast);
			if(score>=0&&zero_checksum&&!endpoint->no_check6_rx)score=-1;
			if(score>=0){
				if(unlikely(count==SIZE_MAX))overflow=true;
				else{
					if(count<capacity){
						selected[count]=udp_endpoint_get(endpoint);
						used++;
					}
					count++;
				}
			}
			spinlock_unlock(&endpoint->lock);
		}
		spinlock_unlock(&udp_table_lock);
		if(unlikely(overflow)){
			udp_endpoint_array_put(selected,used);
			if(selected!=initial)free(selected);
			RET(EOVERFLOW);
		}
		if(count<=capacity){
			*out=selected;
			*out_count=count;
			return 0;
		}
		udp_endpoint_array_put(selected,used);
		if(unlikely(count>SIZE_MAX/sizeof(*selected))){
			if(selected!=initial)free(selected);
			RET(EOVERFLOW);
		}
		grown=malloc(count*sizeof(*selected));
		if(unlikely(!grown)){
			if(selected!=initial)free(selected);
			RET(ENOMEM);
		}
		if(selected!=initial)free(selected);
		selected=grown;
		capacity=count;
	}
}

int udp_receive(const inet_packet_info*info,const void*payload,size_t length){
	udp_endpoint*single[1],**selected=single,*endpoint,*best=NULL;
	struct udphdr header;
	inet_flow flow;
	inet_flow checksum_flow;
	size_t udp_length,data_length,count=0,best_count=0,target=0;
	uint16_t checksum;
	int best_score=-1,score,r;
	uint64_t best_group=0;
	bool fanout,selected_heap=false,zero_checksum;
	if(unlikely(!info||!payload||length<sizeof(header)))RET(EINVAL);
	memcpy(&header,payload,sizeof(header));
	udp_length=ntohs(header.len);
	if(unlikely(udp_length<sizeof(header)||udp_length>length||!header.dest))RET(EPROTO);
	memzero(&flow,sizeof(flow));
	flow.local.address=info->destination;
	flow.local.port=header.dest;
	flow.local.ifindex=info->ifindex;
	flow.remote.address=info->source;
	flow.remote.port=header.source;
	flow.remote.ifindex=info->ifindex;
	zero_checksum=!header.check&&flow.local.address.family==AF_INET6;
	if(!header.check&&flow.local.address.family!=AF_INET&&!zero_checksum)RET(EBADMSG);
	if(header.check){
		inet_flow_reverse(&checksum_flow,&flow);
		CHKRET(inet_flow_checksum(&checksum_flow,IPPROTO_UDP,payload,udp_length,&checksum));
		if(unlikely(checksum!=0))RET(EBADMSG);
	}
	data_length=udp_length-sizeof(header);
	fanout=info->broadcast||info->multicast;
	if(fanout){
		CHKRET(udp_fanout_collect(
			&flow,info->dev,info->multicast,zero_checksum,
			single,ARRAYLEN(single),&selected,&count
		));
		selected_heap=selected!=single;
		goto deliver;
	}
	spinlock_lock(&udp_table_lock);
	for(endpoint=udp_table[udp_port_hash(header.dest)];endpoint;endpoint=endpoint->hash_next){
		spinlock_lock(&endpoint->lock);
		if (!endpoint->owner) {
			spinlock_unlock(&endpoint->lock);
			continue;
		}
		score=udp_match_score_locked(
			endpoint,&flow,info->dev,false
		);
		if(score>=0&&zero_checksum&&!endpoint->no_check6_rx)score=-1;
		if(score>=0){
			if(score>best_score){
				best=endpoint;
				best_score=score;
				best_count=1;
				best_group=endpoint->reuse_port&&!endpoint->connected?endpoint->reuse_group:0;
			}else if(score==best_score&&best_group&&
			   !endpoint->connected&&endpoint->reuse_group==best_group){
				best_count++;
			}
		}
		spinlock_unlock(&endpoint->lock);
	}
	if(best&&best_count>1&&best_group){
		target=udp_flow_hash(&flow,info->ifindex)%best_count;
		best=NULL;
		count=0;
		for(endpoint=udp_table[udp_port_hash(header.dest)];endpoint;endpoint=endpoint->hash_next){
			spinlock_lock(&endpoint->lock);
			if (!endpoint->owner) {
				spinlock_unlock(&endpoint->lock);
				continue;
			}
			score=udp_match_score_locked(
				endpoint,&flow,info->dev,false
			);
			if(score>=0&&zero_checksum&&!endpoint->no_check6_rx)score=-1;
			bool member=!endpoint->connected&&endpoint->reuse_group==best_group;
			spinlock_unlock(&endpoint->lock);
			if(member&&score==best_score&&count++==target){
				best=endpoint;
				break;
			}
		}
		count=0;
	}
	if(best)selected[count++]=udp_endpoint_get(best);
	spinlock_unlock(&udp_table_lock);
	deliver:
	if(!count){
		if(selected_heap)free(selected);
		return 0;
	}
	r=0;
	for(size_t i=0;i<count;i++){
		int queued=udp_packet_enqueue(
			selected[i],&flow,&info->local_address,info->hop_limit,
			(const uint8_t*)payload+sizeof(header),data_length
		);
		if(queued&&!r)r=queued;
		udp_endpoint_put(selected[i]);
	}
	if(selected_heap)free(selected);
	return r==ENOBUFS||r==ECONNREFUSED?0:r;
}

int udp_transport_error(const inet_flow*flow,const inet_transport_error_info*info){
	udp_endpoint*endpoint;
	if(unlikely(!flow||!info))RET(EINVAL);
	if(!info->error)return 0;
	spinlock_lock(&udp_table_lock);
	for(endpoint=udp_table[udp_port_hash(flow->local.port)];endpoint;endpoint=endpoint->hash_next){
		uint32_t ifindex;
		socket*owner=NULL;
		spinlock_lock(&endpoint->lock);
		if(
			endpoint->bound&&endpoint->connected&&!endpoint->closed&&
			endpoint->flow.local.port==flow->local.port&&endpoint->flow.remote.port==flow->remote.port&&
			inet_address_equal(&endpoint->flow.local.address,&flow->local.address)&&
			inet_address_equal(&endpoint->flow.remote.address,&flow->remote.address)&&
			udp_endpoint_ifindex_locked(endpoint,&ifindex)==0&&(!ifindex||ifindex==info->ifindex)
		)owner=endpoint->owner;
		if(owner){
			spinlock_lock(&owner->lock);
			owner->error=info->error;
			spinlock_unlock(&owner->lock);
			wait_queue_wake_all(&endpoint->read_wait);
		}
		spinlock_unlock(&endpoint->lock);
		if(owner)break;
	}
	spinlock_unlock(&udp_table_lock);
	return 0;
}
