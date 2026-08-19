/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * TCP retransmission queue regression tests.
 */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<netinet/in.h>
#include<netinet/tcp.h>
#include"../../../network/tcp/tcp-private.h"
#undef TAG
#define TAG "network-selftest"
#include"network-selftest-private.h"

int network_selftest_tcp(void){
	static const uint8_t payload[64]={
		0x54,0x43,0x50,0x20,0x70,0x61,0x72,0x74,
		0x69,0x61,0x6c,0x20,0x41,0x43,0x4b,
	};
	const uint32_t sequence=UINT32_MAX-31U;
	const uint32_t syn_sequence=UINT32_C(0x10203040);
	const uint32_t acknowledgement=UINT32_C(0x50607080);
	tcp_endpoint*endpoint=NULL;
	tcp_tx_segment*segment=NULL,*syn_segment=NULL,*wrap_segment=NULL;
	tcp_tx_segment*fin_segment=NULL,*copy=NULL;
	list_queue retired=list_queue_initiator;
	inet_flow flow={0},snapshot_flow={0};
	uint8_t hop_limit=0;
	bool dont_route=true;
	int failed=0;
	#define check(condition,message) NETWORK_SELFTEST_CHECK(failed,condition,message)

	inet_address_set_ipv4(&flow.local.address,htonl(UINT32_C(0xc0000201)));
	inet_address_set_ipv4(&flow.remote.address,htonl(UINT32_C(0xc0000202)));
	flow.local.port=htons(42001);
	flow.remote.port=htons(42002);
	endpoint=tcp_endpoint_new(NULL,AF_INET);
	check(endpoint!=NULL,"allocate a TCP partial-ACK endpoint");
	if(!endpoint)goto done;
	segment=tcp_segment_new(
		&flow,sequence,0,TH_ACK|TH_FIN,4096,0,payload,sizeof(payload)
	);
	check(segment!=NULL,"allocate a TCP partial-ACK segment");
	if(!segment)goto done;
	spinlock_lock(&endpoint->lock);
	endpoint->flow=flow;
	endpoint->snd_una=sequence;
	endpoint->snd_nxt=sequence;
	endpoint->rcv_nxt=acknowledgement;
	endpoint->hop_limit=37;
	endpoint->dont_route=false;
	tcp_tx_queue_locked(endpoint,segment);
	tcp_tx_retire_locked(endpoint,sequence+32U,&retired);
	check(
		endpoint->retransmit.head==&segment->node&&segment->queued&&
		segment->acknowledged_payload==32U&&endpoint->send_bytes==32U&&
		endpoint->bytes_acked_total==32U&&endpoint->snd_una==sequence+32U,
		"account a partial cumulative TCP acknowledgement"
	);
	tcp_tx_retire_locked(endpoint,sequence+32U,&retired);
	check(
		segment->acknowledged_payload==32U&&endpoint->send_bytes==32U&&
		endpoint->bytes_acked_total==32U&&endpoint->snd_una==sequence+32U,
		"ignore a repeated cumulative TCP acknowledgement"
	);
	spinlock_unlock(&endpoint->lock);
	check(
		tcp_retransmit_snapshot(
			endpoint,segment,&copy,&snapshot_flow,&hop_limit,&dont_route
		)==0&&copy!=NULL,
		"rebuild a partially acknowledged TCP segment"
	);
	if(copy){
		const struct tcphdr*header=(const struct tcphdr*)copy->packet;
		size_t header_length=(size_t)header->doff*4U;
		check(
			copy->sequence==sequence+32U&&copy->payload_length==32U&&
			has_bit(copy->flags,TH_FIN)&&
			ntohl(header->seq)==sequence+32U&&
			ntohl(header->ack_seq)==acknowledgement&&
			ntohs(header->window)==TCP_MAXWIN&&hop_limit==37&&
			!dont_route&&!memcmp(&snapshot_flow,&flow,sizeof(flow))&&
			header_length<=copy->length&&
			!memcmp(copy->packet+header_length,payload+32,32),
			"refresh TCP sequence, ACK, window, and unacknowledged payload"
		);
		tcp_tx_put(copy);
		copy=NULL;
	}
	spinlock_lock(&endpoint->lock);
	tcp_tx_retire_locked(
		endpoint,sequence+(uint32_t)sizeof(payload),&retired
	);
	check(
		endpoint->retransmit.head==&segment->node&&segment->queued&&
		endpoint->send_bytes==0&&segment->acknowledged_payload==sizeof(payload)&&
		endpoint->bytes_acked_total==sizeof(payload),
		"retain FIN after all payload bytes are acknowledged"
	);
	spinlock_unlock(&endpoint->lock);
	check(
		tcp_retransmit_snapshot(
			endpoint,segment,&copy,&snapshot_flow,&hop_limit,&dont_route
		)==0&&copy!=NULL&&copy->sequence==sequence+sizeof(payload)&&
		copy->payload_length==0&&copy->flags==(TH_ACK|TH_FIN),
		"rebuild FIN after all preceding payload is acknowledged"
	);
	if(copy){
		tcp_tx_put(copy);
		copy=NULL;
	}
	spinlock_lock(&endpoint->lock);
	tcp_tx_retire_locked(
		endpoint,sequence+(uint32_t)sizeof(payload)+1U,&retired
	);
	check(
		list_queue_empty(&endpoint->retransmit)&&!segment->queued&&
		endpoint->send_bytes==0&&
		endpoint->bytes_acked_total==sizeof(payload),
		"retire FIN without counting it as acknowledged payload"
	);
	spinlock_unlock(&endpoint->lock);
	check(
		tcp_retransmit_snapshot(
			endpoint,segment,&copy,&snapshot_flow,&hop_limit,&dont_route
		)==0&&copy==NULL,
		"skip a retransmission snapshot after ACK dequeue"
	);
	syn_segment=tcp_segment_new(
		&flow,syn_sequence,0,TH_SYN|TH_ACK,4096,1460,
		payload,16
	);
	check(syn_segment!=NULL,"allocate a TCP SYN payload segment");
	if(syn_segment){
		spinlock_lock(&endpoint->lock);
		endpoint->snd_una=syn_sequence;
		endpoint->snd_nxt=syn_sequence;
		tcp_tx_queue_locked(endpoint,syn_segment);
		tcp_tx_retire_locked(endpoint,syn_sequence+9U,&retired);
		check(
			syn_segment->acknowledged_payload==8U&&
			endpoint->send_bytes==8U&&
			endpoint->bytes_acked_total==sizeof(payload)+8U,
			"exclude SYN sequence space from payload ACK accounting"
		);
		spinlock_unlock(&endpoint->lock);
		check(
			tcp_retransmit_snapshot(
				endpoint,syn_segment,&copy,&snapshot_flow,
				&hop_limit,&dont_route
			)==0&&copy!=NULL&&copy->sequence==syn_sequence+9U&&
			copy->payload_length==8U&&!has_bit(copy->flags,TH_SYN),
			"trim acknowledged SYN payload from a retransmission"
		);
		if(copy){
			tcp_tx_put(copy);
			copy=NULL;
		}
		spinlock_lock(&endpoint->lock);
		tcp_tx_retire_locked(endpoint,syn_sequence+17U,&retired);
		check(
			list_queue_empty(&endpoint->retransmit)&&
			endpoint->send_bytes==0&&
			endpoint->bytes_acked_total==sizeof(payload)+16U,
			"retire the remaining SYN payload without double accounting"
		);
		spinlock_unlock(&endpoint->lock);
	}
	wrap_segment=tcp_segment_new(
		&flow,UINT32_MAX-4U,0,TH_ACK|TH_FIN,4096,0,payload,8
	);
	check(wrap_segment!=NULL,"allocate a wrapped TCP payload segment");
	if(wrap_segment){
		spinlock_lock(&endpoint->lock);
		endpoint->snd_una=UINT32_MAX-4U;
		endpoint->snd_nxt=UINT32_MAX-4U;
		tcp_tx_queue_locked(endpoint,wrap_segment);
		tcp_tx_retire_locked(endpoint,0U,&retired);
		check(
			wrap_segment->queued&&wrap_segment->acknowledged_payload==5U&&
			endpoint->send_bytes==3U&&endpoint->bytes_acked_total==sizeof(payload)+21U&&
			endpoint->snd_una==0U,
			"account a wrapped partial TCP acknowledgement"
		);
		spinlock_unlock(&endpoint->lock);
		check(
			tcp_retransmit_snapshot(
				endpoint,wrap_segment,&copy,&snapshot_flow,&hop_limit,&dont_route
			)==0&&copy!=NULL&&copy->sequence==0U&&copy->payload_length==3U&&
				has_bit(copy->flags,TH_FIN),
			"rebuild wrapped payload and FIN after a partial ACK"
		);
		if(copy){
			tcp_tx_put(copy);
			copy=NULL;
		}
		spinlock_lock(&endpoint->lock);
		tcp_tx_retire_locked(endpoint,4U,&retired);
		check(
			list_queue_empty(&endpoint->retransmit)&&endpoint->send_bytes==0&&
			endpoint->bytes_acked_total==sizeof(payload)+24U&&
			endpoint->snd_una==4U,
			"retire a wrapped payload and FIN exactly once"
		);
		spinlock_unlock(&endpoint->lock);
	}
	fin_segment=tcp_segment_new(
		&flow,UINT32_MAX,0,TH_ACK|TH_FIN,4096,0,NULL,0
	);
	check(fin_segment!=NULL,"allocate a wrapped FIN-only segment");
	if(fin_segment){
		spinlock_lock(&endpoint->lock);
		endpoint->snd_una=UINT32_MAX;
		endpoint->snd_nxt=UINT32_MAX;
		tcp_tx_queue_locked(endpoint,fin_segment);
		tcp_tx_retire_locked(endpoint,0U,&retired);
		check(
			list_queue_empty(&endpoint->retransmit)&&!fin_segment->queued&&
			endpoint->send_bytes==0&&endpoint->bytes_acked_total==sizeof(payload)+24U&&
			endpoint->snd_una==0U,
			"retire a FIN-only sequence-space wrap without payload accounting"
		);
		spinlock_unlock(&endpoint->lock);
	}

	done:
	if(copy)tcp_tx_put(copy);
	tcp_tx_retired_put(&retired);
	if(segment)tcp_tx_put(segment);
	if(syn_segment)tcp_tx_put(syn_segment);
	if(wrap_segment)tcp_tx_put(wrap_segment);
	if(fin_segment)tcp_tx_put(fin_segment);
	if(endpoint)tcp_endpoint_put(endpoint);
	#undef check
	return failed?EIO:0;
}
