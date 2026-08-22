#include "tcp-private.h"

int tcp_send_reset(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,size_t sequence_length
){
	uint8_t hop_limit=flow&&flow->local.address.family==AF_INET6?64:IPDEFTTL;
	if(has_bit(flags,TH_RST))return 0;
	if(has_bit(flags,TH_ACK))return tcp_control_output(
		flow,acknowledgement,0,TH_RST,0,0,hop_limit,false
	);
	return tcp_control_output(
		flow,0,sequence+(uint32_t)sequence_length,TH_RST|TH_ACK,
		0,0,hop_limit,false
	);
}

int tcp_input_endpoint(
	tcp_endpoint*endpoint,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,size_t peer_mss,uint8_t peer_wscale,
	const uint8_t*data,size_t data_length
){
	tcp_rx_chunk*chunk=NULL;
	tcp_tx_segment*retransmit=NULL;
	list_queue retired=list_queue_initiator;
	inet_flow flow;
	uint32_t ack_sequence=0,ack_send_sequence=0;
	uint16_t receive_window=0;
	uint8_t hop_limit=0;
	bool dont_route=false,send_ack=false,send_reset=false;
	bool close_now=false,accept_child=false;
	bool accepted_data=false,duplicate_ack=false;
	int abort_error=0,r=0;
	if(data_length){
		if(unlikely(data_length>SIZE_MAX-sizeof(*chunk)))return SETERR(ENOMEM);
		chunk=malloc(sizeof(*chunk)+data_length);
		if(unlikely(!chunk))return SETERR(ENOMEM);
		chunk->charge=sizeof(*chunk)+data_length;
		chunk->offset=0;
		chunk->length=data_length;
		memcpy(chunk->data,data,data_length);
	}
	spinlock_lock(&endpoint->lock);
	flow=endpoint->flow;
	hop_limit=endpoint->hop_limit;
	dont_route=endpoint->dont_route;
	if(endpoint->segments_in<UINT32_MAX)endpoint->segments_in++;
	if(
		endpoint->closed||endpoint->state==TCP_CLOSE||endpoint->state==TCP_LISTEN
	)goto unlock;
	if(endpoint->state==TCP_SYN_SENT){
		bool ack_set=has_bit(flags,TH_ACK);
		bool ack_acceptable=ack_set&&acknowledgement==endpoint->snd_nxt;
		if(ack_set&&!ack_acceptable){
			if(!has_bit(flags,TH_RST))send_reset=true;
			goto unlock;
		}
		if(has_bit(flags,TH_RST)){
			if(ack_acceptable)abort_error=ECONNREFUSED;
			goto unlock;
		}
		if(!has_bit(flags,TH_SYN)||!ack_acceptable)goto unlock;
		endpoint->irs=sequence;
		endpoint->rcv_nxt=sequence+1U;
		endpoint->peer_mss=MAX((size_t)1,peer_mss);
		tcp_ack_update_locked(
			endpoint,sequence,acknowledgement,window,&retired,&close_now,NULL
		);
		endpoint->snd_wscale=peer_wscale<=TCP_MAX_WINSHIFT?peer_wscale:0;
		endpoint->window_scale_enabled=peer_wscale<=TCP_MAX_WINSHIFT;
		endpoint->state=TCP_ESTABLISHED;
		tcp_congestion_reset_locked(endpoint);
		tcp_keepalive_touch_locked(endpoint,timer_read_milliseconds());
		endpoint->connect_ready=true;
		tcp_owner_state_locked(endpoint,SOCKET_CONNECTED);
		tcp_wake_all_locked(endpoint);
		send_ack=true;
		goto snapshot_ack;
	}
	if(has_bit(flags,TH_RST)){
		if(sequence!=endpoint->rcv_nxt){
			if(tcp_sequence_in_receive_window_locked(endpoint,sequence)){
				send_ack=true;
				goto snapshot_ack;
			}
			goto unlock;
		}
		abort_error=ECONNRESET;
		goto unlock;
	}
	if(endpoint->state==TCP_SYN_RECV){
		if(has_bit(flags,TH_SYN)){
			if(!has_bit(flags,TH_ACK)&&sequence==endpoint->irs&&endpoint->retransmit.head){
				container_val(
					segment,endpoint->retransmit.head,tcp_tx_segment,node
				);
				tcp_retransmit_account_locked(endpoint,segment);
				retransmit=tcp_tx_get(segment);
				goto unlock;
			}
			send_ack=true;
			goto snapshot_ack;
		}
		if(!has_bit(flags,TH_ACK)||acknowledgement!=endpoint->snd_nxt||sequence!=endpoint->rcv_nxt)goto unlock;
		tcp_ack_update_locked(
			endpoint,sequence,acknowledgement,window,&retired,&close_now,NULL
		);
		endpoint->state=TCP_ESTABLISHED;
		tcp_congestion_reset_locked(endpoint);
		tcp_keepalive_touch_locked(endpoint,timer_read_milliseconds());
		if(endpoint->defer_accept_retries){
			uint64_t timeout=(uint64_t)tcp_defer_accept_seconds(
				endpoint->defer_accept_retries
			)*1000U;
			endpoint->defer_accept_pending=true;
			endpoint->defer_deadline=timer_read_milliseconds()+timeout;
			wait_queue_wake(&tcp_timer_wait);
		}else accept_child=true;
		tcp_wake_all_locked(endpoint);
	}
	if(endpoint->state==TCP_TIME_WAIT&&has_bit(flags,TH_FIN)&&sequence+(uint32_t)data_length+1U==endpoint->rcv_nxt){
		endpoint->state_deadline=timer_read_milliseconds()+TCP_TIME_WAIT_MS;
		wait_queue_wake(&tcp_timer_wait);
		send_ack=true;
		goto snapshot_ack;
	}
	/* RFC 5961: challenge an unexpected SYN in a synchronized state. */
	if(has_bit(flags,TH_SYN)){
		send_ack=true;
		goto snapshot_ack;
	}
	if(tcp_seq_after(sequence,endpoint->rcv_nxt)){
		send_ack=true;
		goto snapshot_ack;
	}
	if(tcp_seq_before(sequence,endpoint->rcv_nxt)){
		size_t sequence_space=data_length+
			(has_bit(flags,TH_FIN)?1U:0U);
		uint32_t duplicate=endpoint->rcv_nxt-sequence;
		if((size_t)duplicate>=sequence_space||duplicate>data_length){
			send_ack=true;
			goto snapshot_ack;
		}
		if(chunk)chunk->offset+=(size_t)duplicate;
		data_length-=(size_t)duplicate;
	}
	if(!has_bit(flags,TH_ACK))goto unlock;
	if(tcp_seq_after(acknowledgement,endpoint->snd_nxt)){
		send_ack=true;
		goto snapshot_ack;
	}
	duplicate_ack=tcp_duplicate_ack_locked(
		endpoint,sequence,acknowledgement,flags,window,data_length
	);
	tcp_keepalive_touch_locked(endpoint,timer_read_milliseconds());
	tcp_ack_update_locked(
		endpoint,sequence,acknowledgement,window,&retired,&close_now,
		&retransmit
	);
	if(duplicate_ack)
		retransmit=tcp_duplicate_ack_update_locked(endpoint);
	if(data_length||has_bit(flags,TH_FIN)){
		size_t receive_window=tcp_receive_window_bytes_locked(endpoint);
		size_t accepted_length=MIN(data_length,receive_window);
		bool fin_acceptable=has_bit(flags,TH_FIN)&&
			accepted_length==data_length&&accepted_length<receive_window;
		bool receive_state=!endpoint->peer_fin&&(
			endpoint->state==TCP_ESTABLISHED||
			endpoint->state==TCP_FIN_WAIT1||
			endpoint->state==TCP_FIN_WAIT2
		);
		if(accepted_length&&endpoint->read_shutdown&&(endpoint->released||endpoint->state!=TCP_ESTABLISHED)){
			send_reset=true;
			abort_error=ECONNRESET;
			goto unlock;
		}
		if(!receive_state){
			send_ack=true;
			goto snapshot_ack;
		}
		if(accepted_length){
			if(
				chunk->charge<=endpoint->receive_limit&&
				endpoint->receive_charge<=
				endpoint->receive_limit-chunk->charge&&
				accepted_length<=endpoint->receive_limit&&
				endpoint->receive_bytes<=
				endpoint->receive_limit-accepted_length
			){
				chunk->length=chunk->offset+accepted_length;
				list_queue_push(&endpoint->receive,&chunk->node);
				endpoint->receive_bytes+=accepted_length;
				endpoint->receive_charge+=chunk->charge;
				endpoint->bytes_received_total=
					UINT64_MAX-accepted_length<endpoint->bytes_received_total?
						UINT64_MAX:
						endpoint->bytes_received_total+accepted_length;
				if(endpoint->data_segments_in<UINT32_MAX)
					endpoint->data_segments_in++;
				endpoint->rcv_nxt+=(uint32_t)accepted_length;
				accepted_data=true;
				chunk=NULL;
				wait_queue_wake_all(&endpoint->read_wait);
			}
		}
		if(fin_acceptable&&(!data_length||accepted_data)){
			endpoint->rcv_nxt++;
			endpoint->peer_fin=true;
			wait_queue_wake_all(&endpoint->read_wait);
			switch(endpoint->state){
				case TCP_ESTABLISHED:endpoint->state=TCP_CLOSE_WAIT;break;
				case TCP_FIN_WAIT1:
					if(endpoint->fin_acked)
						tcp_enter_time_wait_locked(endpoint);
					else endpoint->state=TCP_CLOSING;
					break;
				case TCP_FIN_WAIT2:tcp_enter_time_wait_locked(endpoint);break;
				default:break;
			}
		}
		if(
			(endpoint->defer_accept_pending&&(accepted_data||endpoint->peer_fin))
		){
			endpoint->defer_accept_pending=false;
			endpoint->defer_deadline=0;
			accept_child=true;
		}
		if(
			has_bit(flags,TH_FIN)||!accepted_data||has_bit(flags,TH_PUSH)||
			endpoint->quickack||endpoint->ack_pending
		){
			send_ack=true;
			endpoint->ack_pending=false;
			endpoint->ack_deadline=0;
		}else{
			endpoint->ack_pending=true;
			endpoint->ack_deadline=timer_read_milliseconds()+
				tcp_delayed_ack_timeout_locked(endpoint);
			wait_queue_wake(&tcp_timer_wait);
		}
	}
	snapshot_ack:
	if(send_ack){
		endpoint->ack_pending=false;
		endpoint->ack_deadline=0;
		ack_sequence=endpoint->rcv_nxt;
		ack_send_sequence=endpoint->snd_nxt;
		receive_window=tcp_receive_window_locked(endpoint);
		flow=endpoint->flow;
		hop_limit=endpoint->hop_limit;
		dont_route=endpoint->dont_route;
	}
	unlock:
	spinlock_unlock(&endpoint->lock);
	if(chunk)free(chunk);
	tcp_tx_retired_put(&retired);
	if(abort_error){
		if(retransmit){
			tcp_tx_put(retransmit);
			retransmit=NULL;
		}
		tcp_endpoint_abort(endpoint,abort_error);
		if(!send_reset)return 0;
		r=tcp_send_reset(
			&flow,sequence,acknowledgement,flags,
			data_length+(has_bit(flags,TH_SYN)?1U:0U)+
				(has_bit(flags,TH_FIN)?1U:0U)
		);
		return r;
	}
	if(send_reset)return tcp_send_reset(
		&flow,sequence,acknowledgement,flags,
		data_length+(has_bit(flags,TH_SYN)?1U:0U)+
			(has_bit(flags,TH_FIN)?1U:0U)
	);
	if(accept_child&&!tcp_child_accept_ready(endpoint)){
		bool pending;
		spinlock_lock(&endpoint->lock);
		pending=endpoint->on_syn_queue;
		spinlock_unlock(&endpoint->lock);
		if(pending)tcp_endpoint_abort(endpoint,ECONNABORTED);
		return 0;
	}
	if(retransmit){
		r=tcp_retransmit_output(endpoint,retransmit);
		tcp_tx_put(retransmit);
	}
	if(send_ack){
		int ack_result=tcp_control_output(
			&flow,ack_send_sequence,ack_sequence,TH_ACK,receive_window,0,
			hop_limit,dont_route
		);
		if(!r)r=ack_result;
	}
	if(close_now){
		(void)tcp_child_unlink(endpoint);
		tcp_table_remove(endpoint);
	}
	if(r)return SETERR(r);
	return 0;
}

int tcp_segment_output(
	const inet_flow*flow,const tcp_tx_segment*segment,uint8_t hop_limit,
	bool nonblock,bool dont_route
){
	inet_flow selected;
	inet_route route;
	struct tcphdr header;
	const uint8_t*data;
	size_t header_length,max_payload,offset=0;
	int r;
	if(unlikely(!flow||!segment))RET(EINVAL);
	r=inet_flow_output(
		flow,IPPROTO_TCP,segment->packet,segment->length,hop_limit,
		nonblock,false,dont_route
	);
	if(r!=EMSGSIZE||!segment->payload_length||(segment->flags&(TH_SYN|TH_URG)))return r;
	selected=*flow;
	if(inet_flow_route(&selected,&route,dont_route)!=0)return errno?:r;
	if(route.transport_mtu<=TCP_HEADER_MIN||segment->length<=route.transport_mtu)return r;
	header_length=segment->length-segment->payload_length;
	if(unlikely(header_length<TCP_HEADER_MIN||header_length>segment->length))
		return r;
	memcpy(&header,segment->packet,sizeof(header));
	data=segment->packet+header_length;
	max_payload=route.transport_mtu-TCP_HEADER_MIN;
	while(offset<segment->payload_length){
		tcp_tx_segment*part;
		size_t take=MIN(segment->payload_length-offset,max_payload);
		uint8_t flags=segment->flags;
		if(offset+take<segment->payload_length)flags&=~(TH_FIN|TH_PUSH);
		part=tcp_segment_new(
			&selected,segment->sequence+(uint32_t)offset,
			ntohl(header.ack_seq),flags,ntohs(header.window),0,
			data+offset,take
		);
		if(unlikely(!part))return errno?:ENOMEM;
		r=inet_flow_output(
			&selected,IPPROTO_TCP,part->packet,part->length,hop_limit,
			nonblock,false,dont_route
		);
		tcp_tx_put(part);
		if(r)return r;
		offset+=take;
	}
	return 0;
}

int tcp_retransmit_snapshot(
	tcp_endpoint*endpoint,const tcp_tx_segment*segment,
	tcp_tx_segment**copy,inet_flow*flow,uint8_t*hop_limit,bool*dont_route
){
	const uint8_t*data;
	uint32_t sequence;
	uint32_t acknowledgement;
	uint16_t window;
	uint8_t flags,window_scale;
	size_t header_length,payload_offset=0,payload_length,mss;
	if(unlikely(
		!endpoint||!segment||!copy||!flow||!hop_limit||!dont_route
	))RET(EINVAL);
	*copy=NULL;
	spinlock_lock(&endpoint->lock);
	if(!segment->queued||endpoint->closed){
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	header_length=segment->length-segment->payload_length;
	if(unlikely(
		header_length<TCP_HEADER_MIN||header_length>segment->length
	)){
		spinlock_unlock(&endpoint->lock);
		RET(EINVAL);
	}
	*flow=endpoint->flow;
	sequence=segment->sequence;
	flags=segment->flags;
	if(has_bit(flags,TH_SYN)&&tcp_seq_after(endpoint->snd_una,sequence)){
		flags&=~TH_SYN;
		sequence++;
	}
	if(
		segment->payload_length&&
		tcp_seq_after(endpoint->snd_una,sequence)
	){
		payload_offset=MIN(
			(size_t)(endpoint->snd_una-sequence),segment->payload_length
		);
		sequence+=(uint32_t)payload_offset;
	}
	payload_length=segment->payload_length-payload_offset;
	if(!payload_length&&!(flags&(TH_SYN|TH_FIN))){
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	acknowledgement=endpoint->rcv_nxt;
	window=has_bit(flags,TH_SYN)?tcp_syn_receive_window_locked(endpoint):
		tcp_receive_window_locked(endpoint);
	mss=has_bit(flags,TH_SYN)?endpoint->local_mss:0;
	window_scale=TCP_WINDOW_SCALE_NONE;
	if(has_bit(flags,TH_SYN)&&
		(endpoint->state==TCP_SYN_SENT||endpoint->window_scale_enabled))
		window_scale=endpoint->rcv_wscale;
	*hop_limit=endpoint->hop_limit;
	*dont_route=endpoint->dont_route;
	data=segment->packet+header_length+payload_offset;
	spinlock_unlock(&endpoint->lock);
	*copy=tcp_segment_new_scaled(
		flow,sequence,acknowledgement,flags,window,mss,window_scale,
		data,payload_length
	);
	if(unlikely(!*copy))return errno?:ENOMEM;
	return 0;
}

int tcp_retransmit_output(
	tcp_endpoint*endpoint,const tcp_tx_segment*segment
){
	tcp_tx_segment*copy;
	inet_flow flow;
	uint8_t hop_limit;
	bool dont_route;
	int r=tcp_retransmit_snapshot(
		endpoint,segment,&copy,&flow,&hop_limit,&dont_route
	);
	if(r||!copy)return r;
	r=tcp_segment_output(&flow,copy,hop_limit,true,dont_route);
	tcp_tx_put(copy);
	return r;
}

int tcp_control_output(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,size_t mss,uint8_t hop_limit,
	bool dont_route
){
	if(unlikely(flags&~(TH_ACK|TH_RST)))RET(EINVAL);
	tcp_tx_segment*segment=tcp_segment_new(
		flow,sequence,acknowledgement,flags,window,mss,NULL,0
	);
	int r;
	if(!segment)return errno?:ENOMEM;
	r=tcp_segment_output(flow,segment,hop_limit,true,dont_route);
	tcp_tx_put(segment);
	return r;
}

static bool tcp_address_bindable(
	const inet_address*address,uint32_t ifindex
){
	inet_address native;
	uint32_t ipv4;
	if(!address)return false;
	native=*address;
	if(inet_address_is_ipv4_mapped(address,&ipv4))
		inet_address_set_ipv4(&native,ipv4);
	return inet_address_is_any(&native)||
		inet_address_is_local(&native,ifindex);
}

int tcp_set_bound_ifindex(socket*sock,uint32_t ifindex){
	tcp_endpoint*endpoint=sock?sock->private:NULL;
	inet_flow flow;
	int r=0;
	if(unlikely(!endpoint))RET(EINVAL);
	CHKRET(mutex_lock(&endpoint->state_lock));
	spinlock_lock(&tcp_table_lock);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else if(endpoint->bound){
		flow=endpoint->flow;
		flow.local.ifindex=ifindex;
		if(endpoint->state==TCP_LISTEN){
			if(tcp_listener_ifindex_conflict_locked(endpoint,ifindex))
				r=EADDRINUSE;
		}else if(endpoint->state==TCP_CLOSE){
			if(tcp_bind_conflict_locked(
				endpoint,&endpoint->bind_address,endpoint->flow.local.port,ifindex
			))r=EADDRINUSE;
		}else if(tcp_tuple_conflict_locked(endpoint,&flow,ifindex))
			r=EADDRINUSE;
		if(!r){
			endpoint->bound_ifindex=ifindex;
			endpoint->flow.local.ifindex=ifindex;
		}
	}
	if(!r)__atomic_store_n(&sock->bound_ifindex,ifindex,__ATOMIC_RELEASE);
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&tcp_table_lock);
	mutex_unlock(&endpoint->state_lock);
	if(r)return SETERR(r);
	return 0;
}

int tcp_bind(socket*sock,const socket_address*address){
	tcp_endpoint*endpoint=sock?sock->private:NULL;
	inet_endpoint_address local;
	uint32_t ifindex;
	int r;
	if(unlikely(!endpoint||!address))RET(EINVAL);
	CHKRET(inet_address_parse(
		(sa_family_t)sock->domain,address,false,&local
	));
	if((r=tcp_ifindex_merge(
		local.ifindex,
		__atomic_load_n(&sock->bound_ifindex,__ATOMIC_ACQUIRE),&ifindex
	))!=0)return r;
	if(!tcp_address_bindable(&local.address,ifindex))RET(EADDRNOTAVAIL);
	CHKRET(mutex_lock(&endpoint->state_lock));
	spinlock_lock(&tcp_table_lock);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else if(endpoint->state!=TCP_CLOSE)r=EINVAL;
	else if(endpoint->v6_only&&inet_address_is_ipv4_mapped(&local.address,NULL))r=EINVAL;
	else r=tcp_bind_port_locked(
		endpoint,&local.address,local.port,ifindex
	);
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&tcp_table_lock);
	mutex_unlock(&endpoint->state_lock);
	if(r)return SETERR(r);
	return 0;
}
