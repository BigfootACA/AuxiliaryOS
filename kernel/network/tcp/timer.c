#include "tcp-private.h"
#include<kernel/task/handoff.h>
#include<kernel/task/wait-event.h>

int tcp_getsockopt(
	socket*sock,int level,int option,socket_buffer*value,socklen_t*length
){
	tcp_endpoint*endpoint=sock?sock->private:NULL;
	struct tcp_info info;
	inet_flow flow;
	inet_route route;
	bool need_mtu=false;
	int number=0,r=0;
	if(unlikely(!endpoint||!value||!length))RET(EINVAL);
	if(level==SOL_TCP&&option==TCP_INFO){
		spinlock_lock(&endpoint->lock);
		tcp_info_snapshot_locked(endpoint,&info);
		spinlock_unlock(&endpoint->lock);
		return tcp_option_write_info(value,length,&info);
	}
	if(level==SOL_TCP&&option==TCP_CONGESTION)
		return tcp_congestion_get(value,length);
	if(level==SOL_TCP&&option==TCP_CC_INFO){
		*length=0;
		return 0;
	}
	if(level==SOL_TCP&&option==TCP_ULP){
		*length=0;
		return 0;
	}
	spinlock_lock(&endpoint->lock);
	if(level==SOL_SOCKET){
		switch(option){
			case SO_REUSEADDR:number=endpoint->reuse_address;break;
			case SO_REUSEPORT:number=endpoint->reuse_port;break;
			case SO_DONTROUTE:number=endpoint->dont_route;break;
			case SO_KEEPALIVE:number=endpoint->keepalive;break;
			case SO_RCVBUF:number=(int)MIN(endpoint->receive_limit,(size_t)INT_MAX);break;
			case SO_SNDBUF:number=(int)MIN(endpoint->send_limit,(size_t)INT_MAX);break;
			default:r=ENOPROTOOPT;break;
		}
	}else if(level==SOL_TCP){
		switch(option){
			case TCP_NODELAY:number=endpoint->nodelay;break;
			case TCP_THIN_DUPACK:number=0;break;
			case TCP_THIN_LINEAR_TIMEOUTS:number=endpoint->thin_lto;break;
			case TCP_INQ:number=endpoint->recvmsg_inq;break;
			case TCP_MAXSEG:
				number=(int)MIN(
					endpoint->state==TCP_CLOSE||endpoint->state==TCP_LISTEN?
						(endpoint->user_mss?:endpoint->local_mss):
						MIN(endpoint->local_mss,endpoint->peer_mss),
					(size_t)INT_MAX
				);
				break;
			case TCP_KEEPIDLE:number=(int)endpoint->keepalive_idle;break;
			case TCP_KEEPINTVL:number=(int)endpoint->keepalive_interval;break;
			case TCP_KEEPCNT:number=(int)endpoint->keepalive_count;break;
			case TCP_SYNCNT:number=(int)endpoint->syn_retries;break;
			case TCP_LINGER2:number=endpoint->linger2?:TCP_FIN_WAIT2_MS/1000U;break;
			case TCP_DEFER_ACCEPT:number=(int)tcp_defer_accept_seconds(endpoint->defer_accept_retries);break;
			case TCP_CORK:number=endpoint->cork?1:0;break;
			case TCP_QUICKACK:number=endpoint->quickack?1:0;break;
			case TCP_TIMESTAMP:
				number=(int)((uint32_t)timer_read_milliseconds()&~UINT32_C(1));
				break;
			case TCP_FASTOPEN:number=0;break;
			case TCP_FASTOPEN_CONNECT:number=0;break;
			case TCP_FASTOPEN_NO_COOKIE:number=endpoint->fastopen_no_cookie;break;
			case TCP_USER_TIMEOUT:number=(int)endpoint->user_timeout_ms;break;
			case TCP_IS_MPTCP:number=0;break;
			case TCP_RTO_MAX_MS:number=(int)endpoint->rto_max_ms;break;
			case TCP_RTO_MIN_US:number=(int)(endpoint->rto_min_ms*1000U);break;
			case TCP_DELACK_MAX_US:number=(int)(endpoint->delack_max_ms*1000U);break;
			case TCP_NOTSENT_LOWAT:number=(int)endpoint->notsent_lowat;break;
			case TCP_WINDOW_CLAMP:number=(int)MIN(endpoint->window_clamp,(size_t)INT_MAX);break;
			default:r=ENOPROTOOPT;break;
		}
	}else if(level==SOL_IP&&sock->domain==AF_INET){
		if(option==IP_TOS)number=endpoint->tos;
		else if(option==IP_MTU_DISCOVER)number=endpoint->pmtudisc;
		else if(option==IP_TTL)number=endpoint->hop_limit;
		else if(
			option==IP_MTU&&endpoint->state!=TCP_CLOSE&&endpoint->state!=TCP_LISTEN
		){
			flow=endpoint->flow;
			need_mtu=true;
		}
		else r=option==IP_MTU?ENOTCONN:ENOPROTOOPT;
	}else if(level==SOL_IPV6&&sock->domain==AF_INET6){
		if(option==IPV6_TCLASS)number=endpoint->traffic_class;
		else if(option==IPV6_MTU_DISCOVER)number=endpoint->pmtudisc;
		else if(option==IPV6_UNICAST_HOPS)number=endpoint->hop_limit;
		else if(option==IPV6_V6ONLY)number=endpoint->v6_only;
		else if(
			option==IPV6_MTU&&endpoint->state!=TCP_CLOSE&&endpoint->state!=TCP_LISTEN
		){
			flow=endpoint->flow;
			need_mtu=true;
		}
		else r=option==IPV6_MTU?ENOTCONN:ENOPROTOOPT;
	}else r=ENOPROTOOPT;
	spinlock_unlock(&endpoint->lock);
	if(r)return SETERR(r);
	if(need_mtu){
		if((r=inet_flow_route(&flow,&route,false))!=0)return r;
		number=(int)MIN(route.path_mtu,(size_t)INT_MAX);
	}
	return tcp_option_write_int(value,length,number);
}

static const socket_operations tcp_operations={
	.release=tcp_release,
	.set_bound_ifindex=tcp_set_bound_ifindex,
	.bind=tcp_bind,
	.connect=tcp_connect,
	.listen=tcp_listen,
	.accept=tcp_accept,
	.getname=tcp_getname,
	.sendmsg=tcp_sendmsg,
	.recvmsg=tcp_recvmsg,
	.setsockopt=tcp_setsockopt,
	.getsockopt=tcp_getsockopt,
	.shutdown=tcp_shutdown,
	.ioctl=tcp_ioctl,
	.poll=tcp_poll,
};

int tcp_socket_create(socket*sock,int protocol){
	tcp_endpoint*endpoint;
	if(unlikely(!sock||sock->type!=SOCK_STREAM||protocol!=IPPROTO_TCP))
		RET(EPROTONOSUPPORT);
	if(unlikely(!inet_network_get((sa_family_t)sock->domain)))
		return errno?:EAFNOSUPPORT;
	endpoint=tcp_endpoint_new(sock,(sa_family_t)sock->domain);
	if(unlikely(!endpoint))return errno?:ENOMEM;
	sock->private=endpoint;
	sock->protocol=IPPROTO_TCP;
	sock->ops=&tcp_operations;
	return 0;
}

static uint64_t tcp_timer_after(uint64_t start,unsigned delay_ms){
	return delay_ms>UINT64_MAX-start?UINT64_MAX:start+delay_ms;
}

uint64_t tcp_resource_probe_deadline(uint64_t now){
	return tcp_timer_after(now,TCP_RESOURCE_PROBE_MS);
}

/* endpoint->lock is held by the caller. */
uint64_t tcp_timer_deadline_locked(const tcp_endpoint*endpoint,uint64_t now){
	const list*node;
	uint64_t deadline=UINT64_MAX;
	if(__atomic_load_n(&endpoint->timer_deferred,__ATOMIC_SEQ_CST))return UINT64_MAX;
	if(endpoint->closed)return endpoint->registered?now:UINT64_MAX;
	if(endpoint->nagle_flush_pending)return now;
	if(
		endpoint->state==TCP_TIME_WAIT&&endpoint->state_deadline
	)deadline=MIN(deadline,endpoint->state_deadline);
	if(
		endpoint->state==TCP_FIN_WAIT2&&endpoint->released&&
		endpoint->state_deadline
	)deadline=MIN(deadline,endpoint->state_deadline);
	if(
		endpoint->released&&endpoint->fin_pending&&endpoint->state_deadline
	)deadline=MIN(deadline,endpoint->state_deadline);
	if(endpoint->defer_accept_pending&&endpoint->defer_deadline)
		deadline=MIN(deadline,endpoint->defer_deadline);
	if(endpoint->ack_pending&&endpoint->ack_deadline)
		deadline=MIN(deadline,endpoint->ack_deadline);
	if(
		endpoint->fin_pending&&
		tcp_send_window_allows_locked(endpoint,1)
	)deadline=MIN(deadline,endpoint->fin_retry_deadline?:now);
	for(
		node=endpoint->output_retry_count?endpoint->retransmit.head:NULL;
		node;node=node->next
	){
		container_val(segment,node,tcp_tx_segment,node);
		if(segment->transmitted)continue;
		if(
			segment->output_retry_pending&&segment->deadline
		)deadline=MIN(deadline,segment->deadline);
		break;
	}
	if(endpoint->retransmit.head){
		container_val(oldest,endpoint->retransmit.head,tcp_tx_segment,node);
		if(!oldest->transmitted){
			if(oldest->output_retry_pending&&oldest->deadline)
				deadline=MIN(deadline,oldest->deadline);
			return deadline;
		}
		deadline=MIN(deadline,oldest->deadline);
		if(endpoint->user_timeout_ms)deadline=MIN(
			deadline,tcp_timer_after(
				oldest->transmit_started_ms,endpoint->user_timeout_ms
			)
		);
		if(endpoint->persist_active&&endpoint->user_timeout_ms)deadline=MIN(
			deadline,tcp_timer_after(
				endpoint->persist_started_ms,endpoint->user_timeout_ms
			)
		);
		return deadline;
	}
	if(endpoint->persist_active){
		if(endpoint->persist_deadline)
			deadline=MIN(deadline,endpoint->persist_deadline);
		if(endpoint->user_timeout_ms)deadline=MIN(
			deadline,tcp_timer_after(
				endpoint->persist_started_ms,endpoint->user_timeout_ms
			)
		);
	}
	if(
		endpoint->keepalive&&tcp_keepalive_state_locked(endpoint)&&
		!endpoint->persist_active&&endpoint->keepalive_deadline
	)deadline=MIN(deadline,endpoint->keepalive_deadline);
	return deadline;
}

/* 0 until it is woken: whoever arms an earlier deadline wakes tcp_timer_wait. */
uint64_t tcp_timer_wait_delay_ms(
	uint64_t now,uint64_t next_deadline,size_t due_count
){
	if(due_count)return 1U;
	if(next_deadline==UINT64_MAX)return 0;
	return next_deadline>now?next_deadline-now:1U;
}

static size_t tcp_timer_snapshot(
	tcp_endpoint*items[TCP_WORK_BATCH],uint64_t now,uint64_t*next_deadline
){
	tcp_endpoint*endpoint;
	size_t count=0;
	*next_deadline=UINT64_MAX;
	spinlock_lock(&tcp_table_lock);
	for(unsigned bucket=0;bucket<TCP_HASH_SIZE&&count<TCP_WORK_BATCH;bucket++){
		for(
			endpoint=tcp_table[bucket];endpoint&&count<TCP_WORK_BATCH;
			endpoint=endpoint->table_next
		){
			uint64_t deadline;
			spinlock_lock(&endpoint->lock);
			deadline=tcp_timer_deadline_locked(endpoint,now);
			spinlock_unlock(&endpoint->lock);
			if(deadline<=now)items[count++]=tcp_endpoint_get(endpoint);
			else *next_deadline=MIN(*next_deadline,deadline);
		}
	}
	spinlock_unlock(&tcp_table_lock);
	return count;
}

static void tcp_timer_process(tcp_endpoint*endpoint,uint64_t now){
	tcp_tx_segment*segment=NULL;
	tcp_tx_segment*persist_segment=NULL;
	inet_flow flow,reset_flow;
	uint32_t probe_sequence=0,probe_acknowledgement=0,sack_generation=0;
	uint32_t reset_sequence=0,reset_acknowledgement=0;
	uint64_t keepalive_activity=0,keepalive_deadline=0;
	uint16_t probe_window=0;
	uint8_t hop_limit=0,reset_hop_limit=0;
	tcp_sack_block sack_blocks[TCP_SACK_BLOCK_MAX];
	size_t sack_count=0;
	bool dont_route=false,reset_dont_route=false;
	bool expire=false,expire_reset=false,timeout=false,timeout_reset=false;
	bool zero_window=false;
	bool abort_output=false,probe=false,try_fin=false,defer_accept=false;
	bool keepalive_probe=false,persist_probe=false;
	bool continue_cork=false,delayed_ack=false,initial_output=false;
	bool sack_reneging=false,flush_nagle;
	int output_error=0;
	/*
	 * One thread runs every connection's timers, and a sender holds send_lock
	 * while it pages its data in: never wait for it. The second try catches
	 * an unlock that came before the mark.
	 */
	if(mutex_trylock(&endpoint->send_lock)!=0){
		__atomic_store_n(&endpoint->timer_deferred,true,__ATOMIC_SEQ_CST);
		if(mutex_trylock(&endpoint->send_lock)!=0)return;
		__atomic_store_n(&endpoint->timer_deferred,false,__ATOMIC_SEQ_CST);
	}
	spinlock_lock(&endpoint->lock);
	flush_nagle=endpoint->nagle_flush_pending;
	if(endpoint->closed){
		expire=endpoint->registered;
		goto unlock;
	}
	if(((endpoint->state==TCP_TIME_WAIT)||
		(endpoint->state==TCP_FIN_WAIT2&&endpoint->released)||
		(endpoint->released&&endpoint->fin_pending))&&
		endpoint->state_deadline&&now>=endpoint->state_deadline){
		expire_reset=tcp_fin_wait2_reset_locked(endpoint);
		if(expire_reset){
			reset_flow=endpoint->flow;
			reset_sequence=tcp_acceptable_sequence_locked(endpoint);
			reset_acknowledgement=endpoint->rcv_nxt;
			reset_hop_limit=endpoint->hop_limit;
			reset_dont_route=endpoint->dont_route;
		}
		endpoint->state=TCP_CLOSE;
		endpoint->closed=true;
		endpoint->read_shutdown=true;
		endpoint->write_shutdown=true;
		endpoint->fin_pending=false;
		endpoint->fin_retry_deadline=0;
		endpoint->ack_deadline=0;
		endpoint->ack_pending=false;
		endpoint->keepalive_deadline=0;
		endpoint->keepalive_probes=0;
		tcp_persist_stop_locked(endpoint);
		tcp_owner_state_locked(endpoint,SOCKET_DISCONNECTING);
		tcp_wake_all_locked(endpoint);
		expire=true;
		goto unlock;
	}
	if(endpoint->defer_accept_pending&&endpoint->defer_deadline&&now>=endpoint->defer_deadline){
		endpoint->defer_accept_pending=false;
		endpoint->defer_deadline=0;
		defer_accept=true;
	}
	if(endpoint->ack_pending&&endpoint->ack_deadline&&now>=endpoint->ack_deadline){
		delayed_ack=true;
		flow=endpoint->flow;
		probe_sequence=tcp_acceptable_sequence_locked(endpoint);
		probe_acknowledgement=endpoint->rcv_nxt;
		probe_window=tcp_receive_window_locked(endpoint);
		hop_limit=endpoint->hop_limit;
		dont_route=endpoint->dont_route;
		endpoint->ack_pending=false;
		endpoint->ack_deadline=0;
	}
	try_fin=endpoint->fin_pending&&
		(!endpoint->fin_retry_deadline||now>=endpoint->fin_retry_deadline)&&
		tcp_send_window_allows_locked(endpoint,1);
	for(
		list*node=endpoint->output_retry_count?endpoint->retransmit.head:NULL;
		node;node=node->next
	){
		container_val(candidate,node,tcp_tx_segment,node);
		if(candidate->transmitted)continue;
		if(
			candidate->output_retry_pending&&candidate->deadline&&
			now>=candidate->deadline
		){
			segment=tcp_tx_get(candidate);
			initial_output=true;
		}
		break;
	}
	if(endpoint->retransmit.head&&!initial_output){
		tcp_tx_segment*oldest=tcp_first_unsacked_locked(endpoint);
		if(!oldest){
			container_val(first,endpoint->retransmit.head,tcp_tx_segment,node);
			oldest=first;
			sack_reneging=true;
		}
		if(
			oldest->transmitted&&
			((endpoint->user_timeout_ms&&tcp_retransmission_expired_locked(endpoint,oldest,now))||
			tcp_persist_timeout_expired_locked(endpoint,now))
		)timeout=true;
		else if(oldest->transmitted&&now>=oldest->deadline){
			if(sack_reneging)tcp_sack_clear_locked(endpoint);
			zero_window=!endpoint->snd_wnd&&
				endpoint->state!=TCP_SYN_SENT&&endpoint->state!=TCP_SYN_RECV;
			if(zero_window){
				probe=true;
				flow=endpoint->flow;
				probe_sequence=endpoint->snd_una-1U;
				probe_acknowledgement=endpoint->rcv_nxt;
				probe_window=tcp_receive_window_locked(endpoint);
				hop_limit=endpoint->hop_limit;
				dont_route=endpoint->dont_route;
				tcp_persist_start_locked(endpoint);
				tcp_persist_probe_locked(endpoint);
				persist_probe=true;
				persist_segment=tcp_tx_get(oldest);
			}else{
				if(tcp_retransmission_expired_locked(
					endpoint,oldest,now
				))timeout=true;
				else{
					segment=tcp_tx_get(oldest);
					if(!oldest->rto_retry_pending)
						tcp_rto_account_locked(endpoint,now);
				}
			}
		}
	}else if(
		!try_fin&&endpoint->persist_active&&
		(tcp_persist_timeout_expired_locked(endpoint,now)||
		(endpoint->persist_deadline&&now>=endpoint->persist_deadline))
	){
		if(tcp_persist_timeout_expired_locked(endpoint,now))timeout=true;
		else{
			probe=true;
			flow=endpoint->flow;
			probe_sequence=endpoint->snd_una-1U;
			probe_acknowledgement=endpoint->rcv_nxt;
			probe_window=tcp_receive_window_locked(endpoint);
			hop_limit=endpoint->hop_limit;
			dont_route=endpoint->dont_route;
			tcp_persist_probe_locked(endpoint);
			persist_probe=true;
		}
	}else if(!try_fin&&endpoint->keepalive&&tcp_keepalive_state_locked(endpoint)&&endpoint->keepalive_deadline&&now>=endpoint->keepalive_deadline){
		if(tcp_keepalive_reset_locked(endpoint,now)){
			timeout=true;
			timeout_reset=true;
			reset_flow=endpoint->flow;
			reset_sequence=tcp_acceptable_sequence_locked(endpoint);
			reset_acknowledgement=endpoint->rcv_nxt;
			reset_hop_limit=endpoint->hop_limit;
			reset_dont_route=endpoint->dont_route;
		}else{
			probe=true;
			flow=endpoint->flow;
			probe_sequence=endpoint->snd_una-1U;
			probe_acknowledgement=endpoint->rcv_nxt;
			probe_window=tcp_receive_window_locked(endpoint);
			hop_limit=endpoint->hop_limit;
			dont_route=endpoint->dont_route;
			keepalive_probe=true;
			keepalive_activity=endpoint->keepalive_last_activity_ms;
			keepalive_deadline=endpoint->keepalive_deadline;
		}
	}
	if(timeout){
		/* Commit the timeout before ACK processing can observe a live socket. */
		delayed_ack=false;
		endpoint->closed=true;
		endpoint->read_shutdown=true;
		endpoint->write_shutdown=true;
		tcp_owner_error_locked(endpoint,ETIMEDOUT);
		tcp_wake_all_locked(endpoint);
	}
	if(probe||delayed_ack)sack_count=tcp_sack_blocks_locked(
		endpoint,sack_blocks,ARRAY_SIZE(sack_blocks),&sack_generation
	);
	unlock:
	spinlock_unlock(&endpoint->lock);
	if(timeout){
		tcp_endpoint_abort(endpoint,ETIMEDOUT);
		if(timeout_reset)(void)tcp_control_output(
			&reset_flow,reset_sequence,reset_acknowledgement,
			TH_RST|TH_ACK,0,0,reset_hop_limit,reset_dont_route
		);
		goto done;
	}
	if(expire){
		(void)tcp_child_unlink(endpoint);
		tcp_table_remove(endpoint);
		if(expire_reset)(void)tcp_control_output(
			&reset_flow,reset_sequence,reset_acknowledgement,
			TH_RST|TH_ACK,0,0,reset_hop_limit,reset_dont_route
		);
		goto done;
	}
	if(defer_accept&&!tcp_child_accept_ready(endpoint)){
		bool pending;
		spinlock_lock(&endpoint->lock);
		pending=endpoint->on_syn_queue;
		spinlock_unlock(&endpoint->lock);
		if(pending)tcp_endpoint_abort(endpoint,ECONNABORTED);
	}
	if(probe){
		int ack_error=tcp_control_output_sack(
			&flow,probe_sequence,probe_acknowledgement,probe_window,
			sack_blocks,sack_count,hop_limit,dont_route
		);
		if(!ack_error)
			tcp_control_ack_sent(endpoint,probe_acknowledgement,sack_generation);
		else if(delayed_ack)
			tcp_ack_output_failed(endpoint,probe_acknowledgement,ack_error);
		if(keepalive_probe){
			uint64_t result_now=timer_read_milliseconds();
			spinlock_lock(&endpoint->lock);
			(void)tcp_keepalive_probe_result_locked(
				endpoint,keepalive_activity,keepalive_deadline,
				result_now,ack_error
			);
			spinlock_unlock(&endpoint->lock);
		}
		if(persist_probe){
			uint64_t result_now=timer_read_milliseconds();
			spinlock_lock(&endpoint->lock);
			(void)tcp_persist_probe_result_locked(
				endpoint,persist_segment,result_now,ack_error
			);
			spinlock_unlock(&endpoint->lock);
		}
		if(persist_segment)tcp_tx_put(persist_segment);
	}
	if(delayed_ack&&!probe){
		int ack_error=tcp_control_output_sack(
			&flow,probe_sequence,probe_acknowledgement,probe_window,
			sack_blocks,sack_count,hop_limit,dont_route
		);
		if(!ack_error)
			tcp_control_ack_sent(endpoint,probe_acknowledgement,sack_generation);
		else tcp_ack_output_failed(
			endpoint,probe_acknowledgement,ack_error
		);
	}
	if(segment){
		uint64_t next=timer_read_milliseconds();
		output_error=tcp_retransmit_output(endpoint,segment);
		spinlock_lock(&endpoint->lock);
		if(segment->queued&&!endpoint->closed){
			if(initial_output&&!segment->transmitted){
				continue_cork=!output_error&&segment->corked;
				tcp_tx_initial_output_result_locked(
					endpoint,segment,output_error
				);
				if(output_error&&!tcp_output_error_retryable(output_error))
					abort_output=true;
			}else if(!output_error){
				segment->rto_retry_pending=false;
				tcp_congestion_timeout_locked(endpoint);
				segment->retries++;
				tcp_retransmit_account_locked(endpoint,segment);
				segment->rto_ms=tcp_retransmit_advance_rto_locked(endpoint,segment);
				segment->deadline=next+segment->rto_ms;
			}else if(tcp_output_error_retryable(output_error)){
				segment->rto_retry_pending=true;
				segment->deadline=tcp_resource_probe_deadline(next);
			}else abort_output=true;
		}
		spinlock_unlock(&endpoint->lock);
		if(abort_output)tcp_endpoint_abort(endpoint,output_error);
	}
	if(segment)tcp_tx_put(segment);
	if(flush_nagle)(void)tcp_flush_nagle_locked(endpoint);
	if(continue_cork)(void)tcp_flush_corked_locked(endpoint);
	if(try_fin)(void)tcp_send_fin(endpoint);
	done:
	tcp_send_unlock(endpoint);
}

/* Release send_lock, and have the timers run that found it taken. */
void tcp_send_unlock(tcp_endpoint*endpoint){
	mutex_unlock(&endpoint->send_lock);
	if(__atomic_exchange_n(&endpoint->timer_deferred,false,__ATOMIC_SEQ_CST))
		wait_queue_wake(&tcp_timer_wait);
}

int tcp_timer_worker(void*arg){
	(void)arg;
	for(;;){
		tcp_endpoint*items[TCP_WORK_BATCH];
		size_t count;
		/*
		 * Every wake of the queue counts, the ones that come while the
		 * timers are looked at too: a deadline armed meanwhile ends the
		 * wait below at once rather than being found at the next one.
		 */
		uint64_t seen=__atomic_load_n(&tcp_timer_wait.generation,__ATOMIC_ACQUIRE);
		uint64_t now=timer_read_milliseconds(),next_deadline;
		count=tcp_timer_snapshot(items,now,&next_deadline);
		for(size_t i=0;i<count;i++){
			tcp_timer_process(items[i],now);
			tcp_endpoint_put(items[i]);
		}
		now=timer_read_milliseconds();
		(void)wait_event_timeout(
			&tcp_timer_wait,
			__atomic_load_n(&tcp_timer_wait.generation,__ATOMIC_ACQUIRE)!=seen,
			tcp_timer_wait_delay_ms(now,next_deadline,count)
		);
	}
	return 0;
}

int tcp_socket_snapshot(
	sa_family_t family,tcp_socket_info*out,size_t capacity,
	size_t*written,size_t*total
){
	size_t used=0,count=0;
	if(unlikely(!written||!total||(capacity&&!out)))RET(EINVAL);
	if(unlikely(family!=AF_UNSPEC&&family!=AF_INET&&family!=AF_INET6))
		RET(EAFNOSUPPORT);
	spinlock_lock(&tcp_table_lock);
	for(unsigned bucket=0;bucket<TCP_HASH_SIZE;bucket++){
		for(
			tcp_endpoint*endpoint=tcp_table[bucket];endpoint;
			endpoint=endpoint->table_next
		){
			tcp_socket_info info={0};
			spinlock_lock(&endpoint->lock);
			if(
				!endpoint->registered||
				(family!=AF_UNSPEC&&endpoint->family!=family)
			){
				spinlock_unlock(&endpoint->lock);
				continue;
			}
			info.flow=endpoint->flow;
			if(info.flow.remote.address.family==AF_UNSPEC)
				info.flow.remote.address.family=endpoint->family;
			inet_endpoint_present(endpoint->family,&info.flow.local);
			inet_endpoint_present(endpoint->family,&info.flow.remote);
			info.inode=endpoint->owner&&endpoint->owner->file?
				endpoint->owner->file->ino:0;
			info.pointer=(uintptr_t)endpoint;
			info.pid=endpoint->owner?endpoint->owner->creator_pid:0;
			info.uid=endpoint->state==TCP_TIME_WAIT?0:endpoint->creator_uid;
			info.refcount=(unsigned)atomic_read(&endpoint->refs);
			info.timeout=MAX(endpoint->keepalive_probes,endpoint->persist_probes);
			info.transmit_queue=tcp_outstanding_locked(endpoint);
			info.receive_queue=endpoint->state==TCP_LISTEN?
				endpoint->accept_count:endpoint->receive_bytes;
			{
				size_t mss=tcp_effective_mss_locked(endpoint);
				unsigned rto_ms=endpoint->rto_ms;
				if(endpoint->retransmit.head){
					container_val(segment,endpoint->retransmit.head,tcp_tx_segment,node);
					rto_ms=segment->rto_ms;
				}
				info.rto=(rto_ms+9U)/10U;
				info.ack_timeout=(tcp_delayed_ack_timeout_locked(endpoint)+9U)/10U;
				info.quickack=(unsigned)endpoint->quickack*2U;
				info.congestion_window=(unsigned)MIN(
					MAX(endpoint->congestion_window/mss,(size_t)1),
					(size_t)UINT_MAX
				);
				if(endpoint->state==TCP_LISTEN)info.slow_start_threshold=0;
				else if(endpoint->slow_start_threshold==SIZE_MAX)
					info.slow_start_threshold=-1;
				else info.slow_start_threshold=(int64_t)MIN(
					endpoint->slow_start_threshold/mss,(size_t)INT64_MAX
				);
			}
			info.state=endpoint->state;
			if(endpoint->retransmit.head){
				container_val(
					oldest,endpoint->retransmit.head,tcp_tx_segment,node
				);
				info.timer_active=1;
				info.timer_expires_ms=oldest->deadline;
				info.retransmits=oldest->retries;
			}else if(endpoint->state==TCP_TIME_WAIT){
				info.timer_active=3;
				info.timer_expires_ms=endpoint->state_deadline;
			}else if(endpoint->persist_active){
				info.timer_active=4;
				info.timer_expires_ms=endpoint->persist_deadline;
			}else if(endpoint->defer_accept_pending){
				info.timer_active=2;
				info.timer_expires_ms=endpoint->defer_deadline;
			}else if(endpoint->keepalive&&endpoint->keepalive_deadline){
				info.timer_active=2;
				info.timer_expires_ms=endpoint->keepalive_deadline;
			}else if(endpoint->state_deadline){
				info.timer_active=2;
				info.timer_expires_ms=endpoint->state_deadline;
			}
			spinlock_unlock(&endpoint->lock);
			if(used<capacity)out[used++]=info;
			count++;
		}
	}
	spinlock_unlock(&tcp_table_lock);
	*written=used;
	*total=count;
	return 0;
}

int tcp_receive(
	const inet_packet_info*info,const void*payload,size_t length
){
	const uint8_t*wire=payload,*data;
	struct tcphdr header;
	inet_flow wire_flow,flow;
	tcp_endpoint*endpoint;
	size_t header_length,data_length,sequence_length,peer_mss;
	uint8_t peer_wscale;
	bool peer_sack_permitted;
	tcp_sack_block peer_sack_blocks[TCP_SACK_BLOCK_MAX];
	size_t peer_sack_count;
	uint32_t sequence,acknowledgement;
	uint16_t checksum,window;
	uint8_t flags;
	int r;
	if(unlikely(!info||!payload||length<TCP_HEADER_MIN))RET(EINVAL);
	if(info->broadcast||info->multicast)return 0;
	memcpy(&header,payload,sizeof(header));
	header_length=(size_t)(wire[12]>>4U)*4U;
	flags=wire[13];
	if(unlikely(header_length<TCP_HEADER_MIN||header_length>length||!header.source||!header.dest))RET(EPROTO);
	memzero(&wire_flow,sizeof(wire_flow));
	wire_flow.local.address=info->source;
	wire_flow.local.port=header.source;
	wire_flow.local.ifindex=info->ifindex;
	wire_flow.remote.address=info->destination;
	wire_flow.remote.port=header.dest;
	wire_flow.remote.ifindex=info->ifindex;
	if(!info->checksum_validated){
		CHKRET(inet_flow_checksum(
			&wire_flow,IPPROTO_TCP,payload,length,&checksum
		));
		if(unlikely(checksum!=0))
			RET(EBADMSG);
	}
	inet_flow_reverse(&flow,&wire_flow);
	sequence=ntohl(header.seq);
	acknowledgement=ntohl(header.ack_seq);
	window=ntohs(header.window);
	data=wire+header_length;
	data_length=length-header_length;
	if(unlikely(data_length>UINT32_MAX-2U))RET(EMSGSIZE);
	sequence_length=data_length+(has_bit(flags,TH_SYN)?1U:0U)+
		(has_bit(flags,TH_FIN)?1U:0U);
	peer_mss=tcp_parse_mss(
		wire+TCP_HEADER_MIN,header_length-TCP_HEADER_MIN,
		flow.local.address.family==AF_INET6?TCP_MSS_DESIRED:TCP_MSS_DEFAULT
	);
	peer_wscale=tcp_parse_window_scale(
		wire+TCP_HEADER_MIN,header_length-TCP_HEADER_MIN
	);
	peer_sack_permitted=tcp_parse_sack_permitted(
		wire+TCP_HEADER_MIN,header_length-TCP_HEADER_MIN
	);
	peer_sack_count=tcp_parse_sack_blocks(
		wire+TCP_HEADER_MIN,header_length-TCP_HEADER_MIN,
		peer_sack_blocks,ARRAY_SIZE(peer_sack_blocks)
	);
	if((endpoint=tcp_lookup_exact(&flow,info->ifindex))){
		r=tcp_input_endpoint(
			endpoint,sequence,acknowledgement,flags,window,peer_mss,peer_wscale,
			peer_sack_permitted,
			peer_sack_blocks,peer_sack_count,
			ntohs(header.urg_ptr),data,data_length,info->gro_size
		);
		tcp_endpoint_put(endpoint);
		return r;
	}
	if(has_bit(flags,TH_SYN)&&!has_bit(flags,TH_ACK)&&!has_bit(flags,TH_RST)&&(endpoint=tcp_lookup_listener(&flow,info->ifindex))){
		/* RFC 9293 does not permit FIN while opening a connection. */
		if(has_bit(flags,TH_FIN)){
			tcp_endpoint_put(endpoint);
			return 0;
		}
		r=tcp_passive_open(
			endpoint,&flow,sequence,window,peer_mss,peer_wscale,
			peer_sack_permitted
		);
		tcp_endpoint_put(endpoint);
		return r;
	}
	return tcp_send_reset(
		&flow,sequence,acknowledgement,flags,sequence_length
	);
}
