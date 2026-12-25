#include "tcp-private.h"

static tcp_endpoint *tcp_listener_evict_syn_locked(tcp_endpoint *listener)
{
	list *node;

	if (!listener)
		return NULL;
	node = listener->syn_queue.head;
	if (!node)
		return NULL;
	container_val(victim, node, tcp_endpoint, listener_node);
	spinlock_lock(&victim->lock);
	if (victim->listener != listener || !victim->on_syn_queue) {
		spinlock_unlock(&victim->lock);
		return NULL;
	}
	list_queue_remove(&listener->syn_queue, &victim->listener_node);
	if (listener->syn_count)
		listener->syn_count--;
	victim->on_syn_queue = false;
	tcp_endpoint_get(victim);
	if (tcp_table_detach_locked(victim))
		tcp_endpoint_put(victim);
	tcp_endpoint_put(victim);
	spinlock_unlock(&victim->lock);
	return victim;
}

void tcp_tx_retired_put(list_queue*retired){
	list*node;
	while(retired&&(node=list_queue_pop(retired))){
		container_val(segment,node,tcp_tx_segment,node);
		tcp_tx_put(segment);
	}
}

void tcp_tx_detach_all_locked(tcp_endpoint*endpoint,list_queue*detached){
	list*node;
	*detached=endpoint->retransmit;
	endpoint->retransmit=(list_queue)list_queue_initiator;
	endpoint->send_bytes=0;
	tcp_recovery_reset_locked(endpoint);
	for(node=detached->head;node;node=node->next){
		container_val(segment,node,tcp_tx_segment,node);
		segment->queued=false;
	}
	wait_queue_wake_all(&endpoint->write_wait);
}

static tcp_endpoint*tcp_child_listener_get(tcp_endpoint*child){
	tcp_endpoint*listener;
	spinlock_lock(&child->lock);
	listener=tcp_endpoint_get(child->listener);
	spinlock_unlock(&child->lock);
	return listener;
}

/* Returns true when the listener queue reference was removed. */
bool tcp_child_unlink(tcp_endpoint*child){
	tcp_endpoint*listener=tcp_child_listener_get(child);
	bool removed=false,drop_listener=false;
	if(!listener)return false;
	spinlock_lock(&listener->lock);
	spinlock_lock(&child->lock);
	if(child->listener==listener){
		if(child->on_syn_queue){
			list_queue_remove(&listener->syn_queue,&child->listener_node);
			if(listener->syn_count)listener->syn_count--;
			child->on_syn_queue=false;
			removed=true;
		}else if(child->on_accept_queue){
			list_queue_remove(&listener->accept_queue,&child->listener_node);
			if(listener->accept_count)listener->accept_count--;
			child->on_accept_queue=false;
			removed=true;
		}
		child->listener=NULL;
		drop_listener=true;
	}
	spinlock_unlock(&child->lock);
	spinlock_unlock(&listener->lock);
	if(removed)tcp_endpoint_put(child);
	if(drop_listener)tcp_endpoint_put(listener);
	tcp_endpoint_put(listener);
	return removed;
}

bool tcp_child_accept_ready(tcp_endpoint*child){
	tcp_endpoint*listener=tcp_child_listener_get(child);
	bool ready=false,abort=false;
	if(!listener)return false;
	spinlock_lock(&listener->lock);
	spinlock_lock(&child->lock);
	if(
		child->listener==listener&&child->on_syn_queue&&!listener->closed&&listener->state==TCP_LISTEN&&
		(child->state==TCP_ESTABLISHED||child->state==TCP_CLOSE_WAIT)
	){
		list_queue_remove(&listener->syn_queue,&child->listener_node);
		if(listener->syn_count)listener->syn_count--;
		child->on_syn_queue=false;
		list_queue_push(&listener->accept_queue,&child->listener_node);
		listener->accept_count++;
		child->on_accept_queue=true;
		child->defer_accept_retries=0;
		child->defer_accept_pending=false;
		child->defer_deadline=0;
		ready=true;
	}else if(child->listener==listener&&(listener->closed||listener->state!=TCP_LISTEN))abort=true;
	spinlock_unlock(&child->lock);
	if(ready)wait_queue_wake(&listener->accept_wait);
	spinlock_unlock(&listener->lock);
	tcp_endpoint_put(listener);
	return !abort&&ready;
}

void tcp_endpoint_abort(tcp_endpoint*endpoint,int error){
	list_queue detached=list_queue_initiator;
	if(!endpoint)return;
	spinlock_lock(&endpoint->lock);
	if(endpoint->state!=TCP_CLOSE||!endpoint->closed){
		endpoint->state=TCP_CLOSE;
		endpoint->closed=true;
		endpoint->read_shutdown=true;
		endpoint->write_shutdown=true;
		endpoint->fin_pending=false;
		endpoint->fin_retry_deadline=0;
		endpoint->defer_deadline=0;
		endpoint->defer_accept_pending=false;
		endpoint->ack_deadline=0;
		endpoint->ack_pending=false;
		endpoint->keepalive_deadline=0;
		endpoint->keepalive_probes=0;
		tcp_persist_stop_locked(endpoint);
		if(error)tcp_owner_error_locked(endpoint,error);
		tcp_owner_state_locked(endpoint,SOCKET_DISCONNECTING);
		tcp_tx_detach_all_locked(endpoint,&detached);
		tcp_wake_all_locked(endpoint);
	}
	spinlock_unlock(&endpoint->lock);
	(void)tcp_child_unlink(endpoint);
	tcp_table_remove(endpoint);
	tcp_tx_retired_put(&detached);
}

void tcp_enter_time_wait_locked(tcp_endpoint*endpoint){
	endpoint->state=TCP_TIME_WAIT;
	endpoint->state_deadline=timer_read_milliseconds()+TCP_TIME_WAIT_MS;
	endpoint->keepalive_deadline=0;
	endpoint->keepalive_probes=0;
	endpoint->fin_pending=false;
	endpoint->fin_retry_deadline=0;
	endpoint->defer_deadline=0;
	endpoint->defer_accept_pending=false;
	endpoint->ack_deadline=0;
	endpoint->ack_pending=false;
	tcp_persist_stop_locked(endpoint);
	tcp_owner_state_locked(endpoint,SOCKET_DISCONNECTING);
	wait_queue_wake(&tcp_timer_wait);
	tcp_wake_all_locked(endpoint);
}

void tcp_ack_update_locked(
	tcp_endpoint*endpoint,uint32_t sequence,uint32_t acknowledgement,uint16_t window,
	list_queue*retired,bool*close_now,tcp_tx_segment**retransmit
){
	uint32_t previous_una=endpoint->snd_una;
	bool update_window;
	if(!tcp_seq_between(acknowledgement,endpoint->snd_una,tcp_sent_sequence_locked(endpoint)))return;
	update_window=endpoint->state==TCP_SYN_SENT||endpoint->state==TCP_SYN_RECV||tcp_seq_after(sequence,endpoint->snd_wl1)||
		(sequence==endpoint->snd_wl1&&!tcp_seq_before(acknowledgement,endpoint->snd_wl2));
	if(update_window){
		endpoint->snd_wnd=tcp_peer_window_locked(endpoint,window);
		endpoint->snd_wl1=sequence;
		endpoint->snd_wl2=acknowledgement;
	}
	tcp_tx_retire_locked(endpoint,acknowledgement,retired);
	if(tcp_seq_after(endpoint->snd_una,previous_una)){
		uint32_t acknowledged=endpoint->snd_una-previous_una;
		endpoint->duplicate_acks=0;
		if(endpoint->fast_recovery){
			if(!tcp_seq_before(endpoint->snd_una,endpoint->recovery_point)){
				tcp_recovery_reset_locked(endpoint);
				endpoint->congestion_window=MIN(endpoint->slow_start_threshold,endpoint->send_limit);
			}else{
				size_t mss=tcp_effective_mss_locked(endpoint);
				size_t recovery_window;
				if(endpoint->congestion_window>(size_t)acknowledged)
					recovery_window=endpoint->congestion_window-(size_t)acknowledged;
				else recovery_window=0;
				if((size_t)acknowledged>=mss)recovery_window=tcp_recovery_add_locked(endpoint,recovery_window,mss);
				else recovery_window=MIN(recovery_window,endpoint->send_limit);
				endpoint->congestion_window=MAX(recovery_window,MIN(mss,endpoint->send_limit));
				tcp_tx_segment*oldest=tcp_first_unsacked_locked(endpoint);
				if(oldest&&(oldest->transmitted||oldest->output_begun)){
					oldest->deadline=timer_read_milliseconds()+oldest->rto_ms;
					wait_queue_wake(&tcp_timer_wait);
					if(retransmit&&!*retransmit){
						tcp_retransmit_account_locked(endpoint,oldest);
						*retransmit=tcp_tx_get(oldest);
					}
				}
			}
			endpoint->congestion_acked=0;
			wait_queue_wake_all(&endpoint->write_wait);
		}else tcp_congestion_ack_locked(endpoint,acknowledged);
	}
	if(tcp_send_window_allows_locked(endpoint,1)){
		tcp_persist_stop_locked(endpoint);
		wait_queue_wake_all(&endpoint->write_wait);
		if(endpoint->fin_pending)wait_queue_wake(&tcp_timer_wait);
	}else if(endpoint->fin_pending&&!endpoint->retransmit.head)tcp_persist_start_locked(endpoint);
	if(endpoint->fin_sent&&acknowledgement==endpoint->snd_nxt)endpoint->fin_acked=true;
	if(!endpoint->fin_acked)return;
	switch(endpoint->state){
		case TCP_FIN_WAIT1:
			if(endpoint->peer_fin)tcp_enter_time_wait_locked(endpoint);
			else{
				endpoint->state=TCP_FIN_WAIT2;
				if(endpoint->released){
					uint64_t now=timer_read_milliseconds();
					uint64_t timeout=tcp_fin_wait2_timeout_ms_locked(endpoint);
					endpoint->state_deadline=timeout?now+timeout:now;
				}else{
					endpoint->state_deadline=0;
					/* The one for this ACK came in a state that has no keepalive. */
					tcp_keepalive_touch_locked(endpoint,timer_read_milliseconds());
				}
				if(endpoint->state_deadline)wait_queue_wake(&tcp_timer_wait);
				tcp_wake_all_locked(endpoint);
			}
			break;
		case TCP_CLOSING:tcp_enter_time_wait_locked(endpoint);break;
		case TCP_LAST_ACK:
			endpoint->state=TCP_CLOSE;
			endpoint->closed=true;
			tcp_owner_state_locked(endpoint,SOCKET_DISCONNECTING);
			tcp_wake_all_locked(endpoint);
			*close_now=true;
			break;
		default:break;
	}
}

int tcp_passive_open(
	tcp_endpoint*listener,const inet_flow*flow,uint32_t sequence,uint16_t window,
	size_t peer_mss,uint8_t peer_wscale,bool peer_sack_permitted
){
	tcp_endpoint *child = NULL, *other, *evicted = NULL;
	tcp_tx_segment*synack=NULL;
	uint32_t iss;
	uint16_t receive_window;
	uint8_t hop_limit;
	sa_family_t family;
	bool dont_route, duplicate = false;
	inet_flow route_flow,output_flow;
	inet_route route;
	size_t path_mss,user_mss;
	int r=0;
	spinlock_lock(&listener->lock);
	if (listener->closed || listener->state != TCP_LISTEN ||
	    listener->accept_count >= listener->backlog) {
		spinlock_unlock(&listener->lock);
		return 0;
	}
	hop_limit=listener->hop_limit;
	dont_route=listener->dont_route;
	family=listener->family;
	path_mss=flow->local.address.family==AF_INET6?TCP_MSS_DESIRED:TCP_MSS_DEFAULT;
	user_mss=listener->user_mss;
	spinlock_unlock(&listener->lock);
	route_flow=*flow;
	if(inet_flow_route(&route_flow,&route,dont_route)==0&&route.transport_mtu>TCP_HEADER_MIN)
		path_mss=route.transport_mtu-TCP_HEADER_MIN;
	path_mss = MAX(path_mss, (size_t)TCP_RECEIVE_MSS_MIN);
	child=tcp_endpoint_new(NULL,family);
	if(unlikely(!child))return errno?:ENOMEM;
	child->flow=*flow;
	child->bind_address=flow->local.address;
	child->bound=true;
	child->irs=sequence;
	child->rcv_nxt=sequence+1U;
	child->snd_wnd=window;
	child->snd_wscale=peer_wscale<=TCP_MAX_WINSHIFT?peer_wscale:0;
	child->window_scale_enabled=peer_wscale<=TCP_MAX_WINSHIFT;
	child->sack_enabled=peer_sack_permitted;
	child->peer_mss = MAX((size_t)TCP_RECEIVE_MSS_MIN, peer_mss);
	spinlock_lock(&listener->lock);
	child->receive_limit=listener->receive_limit;
	child->window_clamp=listener->window_clamp;
	child->rcv_wscale=tcp_receive_scale_locked(child);
	child->send_limit=listener->send_limit;
	child->notsent_lowat=listener->notsent_lowat;
	child->defer_accept_retries=listener->defer_accept_retries;
	child->bound_ifindex=tcp_owner_ifindex(listener)?:listener->bound_ifindex;
	child->bind_ifindex=listener->bind_ifindex;
	child->path_mss=path_mss;
	child->user_mss=user_mss;
	child->local_mss=user_mss?MIN(user_mss,path_mss):path_mss;
	child->hop_limit=listener->hop_limit;
	child->tos=listener->tos;
	child->traffic_class=listener->traffic_class;
	child->pmtudisc=listener->pmtudisc;
	child->flow.tos=child->tos;
	child->flow.traffic_class=child->traffic_class;
	child->flow.pmtudisc=child->pmtudisc;
	child->flow.output_options=true;
	child->reuse_address=listener->reuse_address;
	child->reuse_port=listener->reuse_port;
	child->creator_uid=listener->creator_uid;
	child->bind_id=listener->bind_id;
	child->dont_route=listener->dont_route;
	child->nodelay=listener->nodelay;
	child->thin_lto=listener->thin_lto;
	child->recvmsg_inq=listener->recvmsg_inq;
	child->fastopen_no_cookie=listener->fastopen_no_cookie;
	child->keepalive=listener->keepalive;
	child->keepalive_idle=listener->keepalive_idle;
	child->keepalive_interval=listener->keepalive_interval;
	child->keepalive_count=listener->keepalive_count;
		child->syn_retries=listener->syn_retries;
		child->user_timeout_ms=listener->user_timeout_ms;
	child->rto_max_ms=listener->rto_max_ms;
	child->rto_min_ms=listener->rto_min_ms;
	child->delack_max_ms=listener->delack_max_ms;
		child->linger2=listener->linger2;
		child->cork=listener->cork;
		child->quickack=listener->quickack;
	child->v6_only=listener->v6_only;
	spinlock_unlock(&listener->lock);
	tcp_congestion_reset_locked(child);
	output_flow=*flow;
	output_flow.tos=child->tos;
	output_flow.traffic_class=child->traffic_class;
	output_flow.pmtudisc=child->pmtudisc;
	output_flow.output_options=true;
	iss=tcp_new_isn(flow);
	child->iss=iss;
	child->snd_una=iss;
	child->snd_nxt=iss;
	receive_window=tcp_syn_receive_window_locked(child);
	synack=tcp_segment_new_scaled(
		&output_flow,iss,child->rcv_nxt,TH_SYN|TH_ACK,receive_window,child->local_mss,
		child->window_scale_enabled?child->rcv_wscale:TCP_WINDOW_SCALE_NONE,NULL,0
	);
	if(unlikely(!synack)){
		r=errno?:ENOMEM;
		goto done;
	}
	spinlock_lock(&tcp_table_lock);
	for(other=tcp_table[tcp_port_hash(flow->local.port)];other;other=other->table_next){
		spinlock_lock(&other->lock);
		duplicate=tcp_exact_match_locked(other,flow,flow->local.ifindex);
		spinlock_unlock(&other->lock);
		if(duplicate)break;
	}
	if(duplicate){
		spinlock_unlock(&tcp_table_lock);
		goto done;
	}
	spinlock_lock(&listener->lock);
	if (listener->closed || listener->state != TCP_LISTEN ||
	    listener->accept_count >= listener->backlog) {
		spinlock_unlock(&listener->lock);
		spinlock_unlock(&tcp_table_lock);
		goto done;
	}
	if (listener->syn_count >=
	    listener->backlog - listener->accept_count) {
		evicted = tcp_listener_evict_syn_locked(listener);
		if (!evicted) {
			spinlock_unlock(&listener->lock);
			spinlock_unlock(&tcp_table_lock);
			goto done;
		}
	}
	spinlock_lock(&child->lock);
	child->state=TCP_SYN_RECV;
	child->listener=tcp_endpoint_get(listener);
	tcp_tx_queue_locked(child,synack);
	tcp_table_insert_locked(child);
	tcp_endpoint_get(child);
	list_queue_push(&listener->syn_queue,&child->listener_node);
	listener->syn_count++;
	child->on_syn_queue=true;
	spinlock_unlock(&child->lock);
	spinlock_unlock(&listener->lock);
	spinlock_unlock(&tcp_table_lock);
	r=tcp_tx_output(child,&output_flow,synack,hop_limit,true,dont_route);
	tcp_tx_mark_transmitted(child,synack);
	if(r&&!tcp_output_error_retryable(r))
		tcp_endpoint_abort(child,r);
	done:
	if (evicted) {
		tcp_endpoint_abort(evicted, 0);
		tcp_endpoint_put(evicted);
	}
	if(synack)tcp_tx_put(synack);
	tcp_endpoint_put(child);
	if(r)return SETERR(r);
	return 0;
}
