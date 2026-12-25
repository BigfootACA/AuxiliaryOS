#include "tcp-private.h"

size_t tcp_send_available_locked(const tcp_endpoint*endpoint){
	size_t local_available,window_available,congestion_available;
	uint32_t outstanding,inflight;
	if(
		endpoint->send_bytes>=endpoint->send_limit||
		endpoint->output_retry_count
	)return 0;
	outstanding=tcp_outstanding_locked(endpoint);
	inflight=tcp_inflight_locked(endpoint);
	local_available=endpoint->send_limit-endpoint->send_bytes;
	if(outstanding>=endpoint->snd_wnd||(size_t)inflight>=endpoint->congestion_window)return 0;
	window_available=(size_t)(endpoint->snd_wnd-outstanding);
	congestion_available=endpoint->congestion_window-(size_t)inflight;
	return MIN(local_available,MIN(window_available,congestion_available));
}

size_t tcp_notsent_bytes_locked(const tcp_endpoint*endpoint){
	if(!endpoint||!endpoint->retransmit.head)return 0;
	return endpoint->notsent_bytes;
}

bool tcp_notsent_lowat_ready_locked(const tcp_endpoint*endpoint){
	uint32_t lowat;
	if(!endpoint)return false;
	lowat=endpoint->notsent_lowat?:UINT32_MAX;
	if(lowat==UINT32_MAX)return true;
	return tcp_notsent_bytes_locked(endpoint)<lowat;
}

bool tcp_notsent_lowat_poll_ready_locked(const tcp_endpoint*endpoint){
	uint32_t lowat;
	if(!endpoint)return false;
	lowat=endpoint->notsent_lowat?:UINT32_MAX;
	if(lowat==UINT32_MAX)return true;
	return tcp_notsent_bytes_locked(endpoint)<=(lowat-1U)/2U;
}

static bool tcp_send_tail_appendable_locked(
	const tcp_endpoint*endpoint,const tcp_tx_segment*segment,size_t mss
){
	return endpoint&&segment&&endpoint->retransmit.tail==&segment->node&&
		segment->queued&&!segment->transmitted&&!segment->retransmitted&&
		!segment->sacked&&!segment->acknowledged_payload&&
		!segment->output_retry_pending&&
		segment->payload_length&&segment->payload_length<mss&&
		!(segment->flags&~(TH_ACK|TH_PUSH))&&
		(segment->corked||segment->nagle_pending)&&
		endpoint->snd_nxt==segment->end_sequence;
}

static tcp_tx_segment*tcp_send_tail_locked(
	tcp_endpoint*endpoint,size_t mss
){
	tcp_tx_segment*segment;
	if(!endpoint||!endpoint->retransmit.tail)return NULL;
	container_val(candidate,endpoint->retransmit.tail,tcp_tx_segment,node);
	segment=candidate;
	if(!tcp_send_tail_appendable_locked(endpoint,segment,mss))return NULL;
	return segment;
}

static tcp_tx_segment*tcp_send_tail_get_locked(
	tcp_endpoint*endpoint,size_t mss
){
	return tcp_tx_get(tcp_send_tail_locked(endpoint,mss));
}

static bool tcp_notsent_before_locked(
	const tcp_endpoint*endpoint,const tcp_tx_segment*stop
){
	if(
		!endpoint||!stop||stop->transmitted||
		endpoint->retransmit.tail!=&stop->node
	)return false;
	return endpoint->notsent_bytes>stop->payload_length;
}

bool tcp_send_cork_locked(
	const tcp_endpoint*endpoint,int flags,size_t length,size_t mss,
	bool pending
){
	if(!endpoint||has_bit(flags,MSG_OOB))return false;
	if(!endpoint->cork&&!has_bit(flags,MSG_MORE))return false;
	return pending||length<mss;
}

bool tcp_send_nagle_locked(
	const tcp_endpoint*endpoint,int flags,size_t length,size_t mss,
	bool pending
){
	if(
		!endpoint||pending||endpoint->nodelay||endpoint->cork||
		(flags&(MSG_MORE|MSG_OOB))||length>=mss
	)return false;
	return endpoint->send_bytes>endpoint->notsent_bytes;
}

bool tcp_nagle_flush_ready_locked(const tcp_endpoint*endpoint){
	const list*node;
	bool pending=false;
	if(!endpoint||endpoint->closed||endpoint->cork)return false;
	for(node=endpoint->retransmit.head;node;node=node->next){
		container_val(segment,node,tcp_tx_segment,node);
		if(
			segment->transmitted||segment->corked||
			segment->output_retry_pending
		)return false;
		if(!segment->nagle_pending)return false;
		pending=true;
	}
	return pending;
}

/* endpoint->send_lock is held by the caller. */
int tcp_flush_nagle_locked(tcp_endpoint*endpoint){
	tcp_tx_segment*segment=NULL;
	inet_flow flow;
	uint8_t hop_limit=0;
	bool dont_route=false;
	int r=0;
	if(!endpoint)return EINVAL;
	spinlock_lock(&endpoint->lock);
	endpoint->nagle_flush_pending=false;
	if(tcp_nagle_flush_ready_locked(endpoint)&&endpoint->retransmit.head){
		container_val(candidate,endpoint->retransmit.head,tcp_tx_segment,node);
		segment=tcp_tx_get(candidate);
		flow=endpoint->flow;
		hop_limit=endpoint->hop_limit;
		dont_route=endpoint->dont_route;
	}
	spinlock_unlock(&endpoint->lock);
	if(segment){
		r=tcp_tx_output(endpoint,&flow,segment,hop_limit,true,dont_route);
		if(!r)tcp_segment_ack_sent(endpoint,segment);
		tcp_tx_initial_output_result(endpoint,segment,r);
		tcp_tx_put(segment);
		if(r&&tcp_output_error_retryable(r))r=0;
		else if(r)tcp_endpoint_abort(endpoint,r);
	}
	return r;
}

/*
 * Loopback hands a packet in below the output that sent it, so the caller may
 * hold send_lock already, or the send_lock of the peer.  Leave the flush to the
 * timer rather than wait for a lock that is taken.
 */
int tcp_flush_nagle(tcp_endpoint*endpoint){
	int r;
	if(!endpoint)return EINVAL;
	if(mutex_trylock(&endpoint->send_lock)!=0){
		spinlock_lock(&endpoint->lock);
		endpoint->nagle_flush_pending=true;
		spinlock_unlock(&endpoint->lock);
		wait_queue_wake(&tcp_timer_wait);
		return 0;
	}
	r=tcp_flush_nagle_locked(endpoint);
	tcp_send_unlock(endpoint);
	return r;
}

/* endpoint->lock and send_lock are held; return with both held. */
static int tcp_send_wait_locked(tcp_endpoint*endpoint,uint64_t deadline){
	int r;
	uint64_t now,remaining;
	now=timer_read_milliseconds();
	if(endpoint->send_waiters<UINT_MAX)endpoint->send_waiters++;
	tcp_chrono_refresh_locked(endpoint,now);
	tcp_send_unlock(endpoint);
	if(!deadline)r=wait_queue_wait_guarded(
		&endpoint->write_wait,&endpoint->lock
	);
	else{
		now=timer_read_milliseconds();
		if(now>=deadline)r=ETIMEDOUT;
		else{
			remaining=deadline-now;
			r=wait_queue_wait_guarded_timeout(
				&endpoint->write_wait,&endpoint->lock,remaining
			);
		}
	}
	/* Preserve the send_lock -> endpoint->lock acquisition order. */
	spinlock_unlock(&endpoint->lock);
	(void)mutex_lock_uninterruptible(&endpoint->send_lock);
	spinlock_lock(&endpoint->lock);
	if(endpoint->send_waiters)endpoint->send_waiters--;
	tcp_chrono_refresh_locked(endpoint,timer_read_milliseconds());
	if(r==ETIMEDOUT)r=EAGAIN;
	return r;
}

int tcp_sendmsg(socket*sock,socket_message*message,size_t*sent){
	tcp_endpoint*endpoint=sock?sock->private:NULL;
	size_t done=0;
	uint64_t timeout,deadline=0;
	bool oob;
	int r=0;
	if(sent)*sent=0;
	if(unlikely(!endpoint||!message))RET(EINVAL);
	if(unlikely(message->flags&~(
		MSG_DONTWAIT|MSG_DONTROUTE|MSG_NOSIGNAL|MSG_MORE|MSG_OOB|
		MSG_EOR|MSG_CONFIRM|MSG_BATCH
	)))RET(EOPNOTSUPP);
	if(!message->length)return 0;
	oob=has_bit(message->flags,MSG_OOB);
	timeout=socket_send_timeout_ms(sock);
	if(timeout){
		uint64_t now=timer_read_milliseconds();
		deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	}
	CHKRET(mutex_lock(&endpoint->send_lock));
	if(oob&&(r=tcp_flush_corked_locked(endpoint))!=0)goto unlock_send;
	while(done<message->length){
		inet_flow flow;
		tcp_tx_segment*segment,*tail=NULL;
		size_t available,take,mss;
		uint32_t sequence,acknowledgement;
		uint16_t receive_window;
		uint8_t hop_limit,segment_flags;
		bool cork,dont_route,nagle,pending_corked,flushed_corked=false;
		spinlock_lock(&endpoint->lock);
		if(endpoint->state==TCP_ESTABLISHED)endpoint->connect_ready=false;
		if(endpoint->error){
			if(done)goto locked;
			if((r=tcp_take_error_locked(endpoint)))goto locked;
		}
		for(;;){
			available=tcp_send_available_locked(endpoint);
			mss=tcp_effective_mss_locked(endpoint);
			if(
				available&&(
					tcp_notsent_lowat_ready_locked(endpoint)||
					(!oob&&tcp_send_tail_locked(endpoint,mss))
				)
			)break;
			if(endpoint->error){
				if(done)goto locked;
				if((r=tcp_take_error_locked(endpoint)))goto locked;
			}
			if(endpoint->closed||endpoint->state==TCP_CLOSE||endpoint->state==TCP_TIME_WAIT){
				r=ECONNRESET;
				goto locked;
			}
			if(endpoint->write_shutdown){
				r=EPIPE;
				goto locked;
			}
			if(endpoint->state!=TCP_ESTABLISHED&&endpoint->state!=TCP_CLOSE_WAIT){
				r=ENOTCONN;
				goto locked;
			}
			if(!endpoint->retransmit.head&&!tcp_send_window_allows_locked(endpoint,1))tcp_persist_start_locked(endpoint);
			if(has_bit(message->flags,MSG_DONTWAIT)){
				r=EAGAIN;
				goto locked;
			}
			if((r=tcp_send_wait_locked(endpoint,deadline))!=0)goto locked;
		}
		if(endpoint->error){
			if(done)goto locked;
			if((r=tcp_take_error_locked(endpoint)))goto locked;
		}
		if(endpoint->write_shutdown){
			r=EPIPE;
			goto locked;
		}
		if(endpoint->state!=TCP_ESTABLISHED&&endpoint->state!=TCP_CLOSE_WAIT){
			r=ENOTCONN;
			goto locked;
		}
		if(!oob)tail=tcp_send_tail_get_locked(endpoint,mss);
		if(tail)take=MIN(
			message->length-done,
			MIN(available,mss-tail->payload_length)
		);
		else take=MIN(message->length-done,MIN(available,mss));
		flow=endpoint->flow;
		sequence=tail?tail->sequence:endpoint->snd_nxt;
		acknowledgement=endpoint->rcv_nxt;
		receive_window=tcp_receive_window_locked(endpoint);
		hop_limit=endpoint->hop_limit;
		segment_flags=tail?tail->flags&~TH_PUSH:TH_ACK;
		dont_route=endpoint->dont_route||has_bit(message->flags,MSG_DONTROUTE);
		spinlock_unlock(&endpoint->lock);
		if(done+take==message->length){
			if(!has_bit(message->flags,MSG_MORE)||oob)segment_flags|=TH_PUSH;
			if(oob)segment_flags|=TH_URG;
		}
		if(tail)segment=tcp_segment_append_message(
			&flow,tail,acknowledgement,segment_flags,receive_window,
			message,done,take
		);
		else segment=tcp_segment_new_message(
			&flow,sequence,acknowledgement,segment_flags,receive_window,0,
			message,done,take
		);
		if(unlikely(!segment)){
			r=errno?:ENOMEM;
			if(tail)tcp_tx_put(tail);
			break;
		}
		spinlock_lock(&endpoint->lock);
		if(endpoint->error){
			if(done||((r=tcp_take_error_locked(endpoint))!=0)){
				spinlock_unlock(&endpoint->lock);
				tcp_tx_put(segment);
				if(tail)tcp_tx_put(tail);
				break;
			}
		}
		if(
			endpoint->write_shutdown||
			(endpoint->state!=TCP_ESTABLISHED&&endpoint->state!=TCP_CLOSE_WAIT)
		){
			spinlock_unlock(&endpoint->lock);
			tcp_tx_put(segment);
			if(tail)tcp_tx_put(tail);
			r=EPIPE;
			break;
		}
		mss=tcp_effective_mss_locked(endpoint);
		if(
			(tail&&(
				!tcp_send_tail_appendable_locked(endpoint,tail,mss)||
				segment->payload_length>mss
			))||(!tail&&endpoint->snd_nxt!=sequence)
		){
			spinlock_unlock(&endpoint->lock);
			tcp_tx_put(segment);
			if(tail)tcp_tx_put(tail);
			continue;
		}
		if(tcp_send_available_locked(endpoint)<take){
			spinlock_unlock(&endpoint->lock);
			tcp_tx_put(segment);
			if(tail)tcp_tx_put(tail);
			if(has_bit(message->flags,MSG_DONTWAIT)){
				r=EAGAIN;
				break;
			}
			continue;
		}
		pending_corked=tail?tcp_notsent_before_locked(endpoint,tail):
			tcp_notsent_bytes_locked(endpoint)!=0;
		cork=tcp_send_cork_locked(
			endpoint,message->flags,segment->payload_length,mss,pending_corked
		);
		nagle=tcp_send_nagle_locked(
			endpoint,message->flags,segment->payload_length,mss,pending_corked
		);
		segment->corked=cork;
		segment->nagle_pending=nagle;
		if(tail){
			if(!tcp_tx_replace_tail_locked(endpoint,tail,segment,take)){
				spinlock_unlock(&endpoint->lock);
				tcp_tx_put(segment);
				tcp_tx_put(tail);
				continue;
			}
		}else tcp_tx_queue_locked(endpoint,segment);
		tcp_keepalive_touch_locked(endpoint,timer_read_milliseconds());
		spinlock_unlock(&endpoint->lock);
		if(cork||nagle)r=0;
		else if(pending_corked){
			flushed_corked=true;
			r=tcp_flush_corked_locked(endpoint);
		}
		else{
			r=tcp_tx_output(
				endpoint,&flow,segment,hop_limit,has_bit(message->flags,MSG_DONTWAIT),dont_route
			);
			if(!r)tcp_ack_sent(endpoint,acknowledgement,0);
			tcp_tx_initial_output_result(endpoint,segment,r);
		}
		if(r&&!tcp_output_error_retryable(r)){
			/* The segment is queued, but a deterministic link or route
			 * failure makes this endpoint unusable.  Abort it now instead
			 * of reporting bytes that can never be retransmitted. */
			if(!flushed_corked)tcp_endpoint_abort(endpoint,r);
			tcp_tx_put(segment);
			if(tail)tcp_tx_put(tail);
			if(!done)break;
			r=0;
			break;
		}
		done+=take;
		tcp_tx_put(segment);
		if(tail)tcp_tx_put(tail);
		continue;
		locked:
		spinlock_unlock(&endpoint->lock);
		break;
	}
	unlock_send:
	tcp_send_unlock(endpoint);
	if(sent)*sent=done;
	if(done)return 0;
	if(r==EPIPE&&!has_bit(message->flags,MSG_NOSIGNAL))signal_raise(SIGPIPE,SI_KERNEL,0);
	if(r)return SETERR(r);
	return 0;
}

static int tcp_control_append_inq(socket_message*message,int value){
	struct cmsghdr header;
	size_t offset,space,cmsg_length,emitted,payload_offset,available,copy;
	if(unlikely(!message))RET(EINVAL);
	offset=message->control_length;
	space=CMSG_SPACE(sizeof(value));
	cmsg_length=CMSG_LEN(sizeof(value));
	if(offset>message->control.length){
		message->result_flags|=MSG_CTRUNC;
		return 0;
	}
	available=message->control.length-offset;
	if(available<sizeof(header)){
		message->result_flags|=MSG_CTRUNC;
		return 0;
	}
	emitted=MIN(cmsg_length,available);
	header=(struct cmsghdr){
		.cmsg_len=emitted,
		.cmsg_level=SOL_TCP,
		.cmsg_type=TCP_CM_INQ,
	};
	if(socket_buffer_write(&message->control,offset,&header,sizeof(header))!=0)
		RET(EFAULT);
	payload_offset=offset+CMSG_ALIGN(sizeof(header));
	copy=emitted>payload_offset-offset?
		MIN(sizeof(value),emitted-(payload_offset-offset)):0;
	if(copy&&socket_buffer_write(
		&message->control,payload_offset,&value,copy
	)!=0)RET(EFAULT);
	if(available<cmsg_length)message->result_flags|=MSG_CTRUNC;
	message->control_length+=MIN(space,available);
	return 0;
}

static int tcp_receive_inq(tcp_endpoint*endpoint,socket_message*message){
	bool enabled,peer_fin;
	size_t queued;
	int value;
	spinlock_lock(&endpoint->lock);
	enabled=endpoint->recvmsg_inq;
	queued=endpoint->receive_bytes;
	peer_fin=endpoint->peer_fin;
	spinlock_unlock(&endpoint->lock);
	if(!enabled)return 0;
	value=(int)MIN(queued,(size_t)INT_MAX);
	if(!value&&peer_fin)value=1;
	return tcp_control_append_inq(message,value);
}

size_t tcp_receive_target(socket*sock,size_t length,bool waitall){
	size_t lowat;
	if(unlikely(!sock)||!length)return 0;
	if(waitall)return length;
	spinlock_lock(&sock->lock);
	lowat=sock->receive_lowat?:1;
	spinlock_unlock(&sock->lock);
	return MIN(lowat,length);
}

bool tcp_receive_window_update_locked(
	tcp_endpoint*endpoint,uint16_t previous
){
	uint16_t current;
	bool immediate;
	if(!endpoint)return false;
	current=tcp_receive_window_locked(endpoint);
	immediate=endpoint->ack_pending||(
		current&&(!previous||(uint32_t)current>=(uint32_t)previous*2U)
	);
	if(!immediate)return false;
	endpoint->ack_pending=false;
	endpoint->ack_deadline=0;
	return true;
}

static int tcp_recv_urgent(
	socket*sock,tcp_endpoint*endpoint,socket_message*message,size_t*received
){
	uint16_t urgent_data;
	bool inline_data,peek,truncate;
	int r=0;
	if(received)*received=0;
	spinlock_lock(&sock->lock);
	inline_data=sock->oob_inline;
	spinlock_unlock(&sock->lock);
	peek=has_bit(message->flags,MSG_PEEK);
	truncate=has_bit(message->flags,MSG_TRUNC);
	CHKRET(mutex_lock(&endpoint->receive_lock));
	spinlock_lock(&endpoint->lock);
	urgent_data=endpoint->urgent_data;
	if(inline_data||!urgent_data||urgent_data==TCP_URG_READ)r=EINVAL;
	else if(urgent_data&TCP_URG_VALID){
		if(!peek)endpoint->urgent_data=TCP_URG_READ;
	}else if(
		endpoint->peer_fin||endpoint->read_shutdown||endpoint->closed||
		endpoint->state==TCP_CLOSE
	)r=0;
	else r=EAGAIN;
	spinlock_unlock(&endpoint->lock);
	mutex_unlock(&endpoint->receive_lock);
	if(r)return SETERR(r);
	if(!(urgent_data&TCP_URG_VALID))return 0;
	message->result_flags|=MSG_OOB;
	if(!message->length){
		message->result_flags|=MSG_TRUNC;
		return 0;
	}
	if(!truncate){
		uint8_t byte=(uint8_t)urgent_data;
		if(socket_message_write(message,0,&byte,sizeof(byte))!=0)RET(EFAULT);
	}
	if(received)*received=1;
	return 0;
}

int tcp_recvmsg(socket*sock,socket_message*message,size_t*received){
	tcp_endpoint*endpoint=sock?sock->private:NULL;
	list*peek_node=NULL;
	size_t peek_offset=0,done=0,target;
	bool oob_inline,peek,peek_started=false,peek_at_end=false,truncate,waitall;
	bool window_update=false;
	uint16_t previous_window=0;
	uint64_t timeout,deadline=0;
	int r=0;
	if(received)*received=0;
	if(unlikely(!endpoint||!message))RET(EINVAL);
	if(unlikely(message->flags&~(MSG_DONTWAIT|MSG_PEEK|MSG_TRUNC|MSG_WAITALL|MSG_CMSG_CLOEXEC|MSG_OOB)))RET(EOPNOTSUPP);
	spinlock_lock(&endpoint->lock);
	if(
		endpoint->state==TCP_LISTEN||endpoint->state==TCP_SYN_SENT||endpoint->state==TCP_SYN_RECV||
		(endpoint->state==TCP_CLOSE&&!endpoint->closed&&!endpoint->peer_fin)
	)r=ENOTCONN;
	spinlock_unlock(&endpoint->lock);
	if(r)return SETERR(r);
	if(message->has_name)message->name.length=0;
	if(has_bit(message->flags,MSG_OOB))
		return tcp_recv_urgent(sock,endpoint,message,received);
	if(!message->length)return tcp_receive_inq(endpoint,message);
	spinlock_lock(&sock->lock);
	oob_inline=sock->oob_inline;
	spinlock_unlock(&sock->lock);
	peek=has_bit(message->flags,MSG_PEEK);
	truncate=has_bit(message->flags,MSG_TRUNC);
	waitall=has_bit(message->flags,MSG_WAITALL);
	target=tcp_receive_target(sock,message->length,waitall);
	timeout=socket_receive_timeout_ms(sock);
	if(timeout){
		uint64_t now=timer_read_milliseconds();
		deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	}
	CHKRET(mutex_lock(&endpoint->receive_lock));
	spinlock_lock(&endpoint->lock);
	previous_window=tcp_receive_window_locked(endpoint);
	spinlock_unlock(&endpoint->lock);
	while(done<message->length){
		tcp_rx_chunk*chunk;
		list*node;
		size_t offset,take;
		uint32_t sequence;
		spinlock_lock(&endpoint->lock);
		for(;;){
			if(peek){
				if(!peek_started)node=endpoint->receive.head;
				else if(peek_at_end)node=peek_node?peek_node->next:NULL;
				else node=peek_node;
				if(node){
					peek_node=node;
					peek_started=true;
					peek_at_end=false;
				}
			}else node=endpoint->receive.head;
			if(node)break;
			if(endpoint->error){
				r=tcp_take_error_locked(endpoint);
				if(r)goto eof;
			}
			if(
				endpoint->state==TCP_LISTEN||endpoint->state==TCP_SYN_SENT||endpoint->state==TCP_SYN_RECV||
				(endpoint->state==TCP_CLOSE&&!endpoint->closed&&!endpoint->peer_fin)
			){
				r=ENOTCONN;
				goto eof;
			}
			if(endpoint->peer_fin||endpoint->read_shutdown||endpoint->closed||endpoint->state==TCP_CLOSE)goto eof;
			if(done>=target)goto eof;
			if(has_bit(message->flags,MSG_DONTWAIT)){
				r=EAGAIN;
				goto eof;
			}
			if(deadline){
				uint64_t now=timer_read_milliseconds();
				if(now>=deadline)r=ETIMEDOUT;
				else r=wait_queue_wait_guarded_timeout(
					&endpoint->read_wait,&endpoint->lock,deadline-now
				);
				if(r==ETIMEDOUT)r=EAGAIN;
			}else r=wait_queue_wait_guarded(
				&endpoint->read_wait,&endpoint->lock
			);
			if(r)goto eof;
		}
		container_val(found,node,tcp_rx_chunk,node);
		chunk=found;
		offset=chunk->offset+(peek?peek_offset:0);
		take=MIN(message->length-done,chunk->length-offset);
		sequence=chunk->sequence+(uint32_t)(peek?peek_offset:0);
		if(
			endpoint->urgent_data&&!oob_inline&&
			endpoint->urgent_sequence==sequence
		){
			if(done)goto eof;
			if(peek){
				peek_offset++;
				if(chunk->offset+peek_offset>=chunk->length){
					peek_offset=0;
					peek_at_end=true;
				}
				spinlock_unlock(&endpoint->lock);
			}else{
				chunk->offset++;
				chunk->sequence++;
				if(endpoint->receive_bytes)endpoint->receive_bytes--;
				endpoint->urgent_data=0;
				window_update=true;
				if(chunk->offset==chunk->length){
					list_queue_remove(&endpoint->receive,&chunk->node);
					endpoint->receive_charge=endpoint->receive_charge>=chunk->charge?
						endpoint->receive_charge-chunk->charge:0;
					spinlock_unlock(&endpoint->lock);
					tcp_rx_free(chunk);
				}else spinlock_unlock(&endpoint->lock);
			}
			continue;
		}
		if(
			endpoint->urgent_data&&!oob_inline&&
			tcp_seq_after(endpoint->urgent_sequence,sequence)&&
			tcp_seq_before(
				endpoint->urgent_sequence,sequence+(uint32_t)take
			)
		)take=(size_t)(endpoint->urgent_sequence-sequence);
		spinlock_unlock(&endpoint->lock);
		if(take&&!truncate&&socket_message_write(message,done,chunk->data+offset,take)!=0){
			r=EFAULT;
			break;
		}
		done+=take;
		spinlock_lock(&endpoint->lock);
		if(peek){
			peek_offset+=take;
			if(chunk->offset+peek_offset>=chunk->length){
				peek_offset=0;
				peek_at_end=true;
			}
		}else{
			chunk->offset+=take;
			chunk->sequence+=(uint32_t)take;
			if(endpoint->receive_bytes>=take)endpoint->receive_bytes-=take;
			else endpoint->receive_bytes=0;
			if(
				endpoint->urgent_data&&
				tcp_seq_after(chunk->sequence,endpoint->urgent_sequence)
			)endpoint->urgent_data=0;
			window_update=true;
			if(chunk->offset==chunk->length){
				list_queue_remove(&endpoint->receive,&chunk->node);
				endpoint->receive_charge=endpoint->receive_charge>=chunk->charge?endpoint->receive_charge-chunk->charge:0;
				spinlock_unlock(&endpoint->lock);
				tcp_rx_free(chunk);
			}else spinlock_unlock(&endpoint->lock);
		}
		if(peek)spinlock_unlock(&endpoint->lock);
	}
	goto out;
	eof:
	spinlock_unlock(&endpoint->lock);
	out:
	mutex_unlock(&endpoint->receive_lock);
	if(window_update){
		inet_flow flow;
		tcp_sack_block sack_blocks[TCP_SACK_BLOCK_MAX];
		uint32_t sequence,acknowledgement,sack_generation=0;
		size_t sack_count;
		uint16_t window;
		uint8_t hop_limit;
		bool dont_route,send_update;
		spinlock_lock(&endpoint->lock);
		send_update=!endpoint->closed&&!endpoint->read_shutdown&&
			endpoint->state!=TCP_CLOSE&&
			tcp_receive_window_update_locked(endpoint,previous_window);
		if(send_update){
			flow=endpoint->flow;
			sequence=tcp_acceptable_sequence_locked(endpoint);
			acknowledgement=endpoint->rcv_nxt;
			window=tcp_receive_window_locked(endpoint);
			hop_limit=endpoint->hop_limit;
			dont_route=endpoint->dont_route;
			sack_count=tcp_sack_blocks_locked(
				endpoint,sack_blocks,ARRAY_SIZE(sack_blocks),
				&sack_generation
			);
		}
		spinlock_unlock(&endpoint->lock);
		if(send_update){
			int update_error=tcp_control_output_sack(
				&flow,sequence,acknowledgement,window,sack_blocks,sack_count,
				hop_limit,dont_route
			);
			if(!update_error)
				tcp_control_ack_sent(endpoint,acknowledgement,sack_generation);
			else tcp_ack_output_failed(
				endpoint,acknowledgement,update_error
			);
		}
	}
	if(done||!r){
		int control_error=tcp_receive_inq(endpoint,message);
		if(control_error==EFAULT&&done)message->control_length=0;
		else if(control_error&&!r)r=control_error;
	}
	if(received)*received=done;
	if(done)return 0;
	if(r)return SETERR(r);
	return 0;
}
