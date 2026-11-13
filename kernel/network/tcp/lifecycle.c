#include "tcp-private.h"
#include<sys/ioctl.h>
#include<kernel/mm/vma.h>

/* The caller holds send_lock across the data flush and FIN queueing. */
int tcp_send_fin(tcp_endpoint*endpoint){
	tcp_tx_segment*fin;
	inet_flow flow;
	uint32_t sequence,acknowledgement;
	uint16_t window;
	uint8_t hop_limit;
	bool dont_route;
	int state,output_error;
	spinlock_lock(&endpoint->lock);
	if(endpoint->fin_sent){
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	state=endpoint->state;
	if(state!=TCP_ESTABLISHED&&state!=TCP_CLOSE_WAIT){
		spinlock_unlock(&endpoint->lock);
		RET(ENOTCONN);
	}
	if(!endpoint->fin_pending){
		endpoint->fin_pending=true;
		endpoint->fin_retry_deadline=0;
		endpoint->write_shutdown=true;
		tcp_owner_state_locked(endpoint,SOCKET_DISCONNECTING);
	}
	if(endpoint->released&&!endpoint->state_deadline){
		endpoint->state_deadline=timer_read_milliseconds()+TCP_ORPHAN_FIN_MS;
		wait_queue_wake(&tcp_timer_wait);
	}
	/* FIN must follow data held by Nagle or corking. */
	if (endpoint->notsent_bytes) {
		spinlock_unlock(&endpoint->lock);
		output_error = tcp_flush_corked_locked(endpoint);
		if (output_error)
			return SETERR(output_error);
		spinlock_lock(&endpoint->lock);
		if (endpoint->closed || endpoint->fin_sent) {
			spinlock_unlock(&endpoint->lock);
			return 0;
		}
		if (endpoint->notsent_bytes) {
			endpoint->fin_retry_deadline = timer_read_milliseconds() + TCP_RETRY_SCAN_MS;
			spinlock_unlock(&endpoint->lock);
			wait_queue_wake(&tcp_timer_wait);
			return 0;
		}
	}
	if(!tcp_send_window_allows_locked(endpoint,1)){
		if(!endpoint->retransmit.head)tcp_persist_start_locked(endpoint);
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	flow=endpoint->flow;
	sequence=endpoint->snd_nxt;
	acknowledgement=endpoint->rcv_nxt;
	window=tcp_receive_window_locked(endpoint);
	hop_limit=endpoint->hop_limit;
	dont_route=endpoint->dont_route;
	spinlock_unlock(&endpoint->lock);
	fin=tcp_segment_new(&flow,sequence,acknowledgement,TH_FIN|TH_ACK,window,0,NULL,0);
	if(unlikely(!fin)){
		spinlock_lock(&endpoint->lock);
		if(endpoint->fin_pending&&!endpoint->fin_sent&&!endpoint->closed)
			endpoint->fin_retry_deadline=timer_read_milliseconds()+TCP_RETRY_SCAN_MS;
		spinlock_unlock(&endpoint->lock);
		wait_queue_wake(&tcp_timer_wait);
		return 0;
	}
	spinlock_lock(&endpoint->lock);
	if(endpoint->fin_sent){
		spinlock_unlock(&endpoint->lock);
		tcp_tx_put(fin);
		return 0;
	}
	if(!endpoint->fin_pending||endpoint->closed){
		spinlock_unlock(&endpoint->lock);
		tcp_tx_put(fin);
		return 0;
	}
	if(endpoint->snd_nxt!=sequence||!tcp_send_window_allows_locked(endpoint,1)){
		if(!endpoint->retransmit.head)tcp_persist_start_locked(endpoint);
		spinlock_unlock(&endpoint->lock);
		tcp_tx_put(fin);
		return 0;
	}
	if(endpoint->state!=TCP_ESTABLISHED&&endpoint->state!=TCP_CLOSE_WAIT){
		spinlock_unlock(&endpoint->lock);
		tcp_tx_put(fin);
		return 0;
	}
	endpoint->fin_pending=false;
	endpoint->fin_retry_deadline=0;
	endpoint->fin_sent=true;
	endpoint->write_shutdown=true;
	endpoint->state_deadline=0;
	endpoint->state=endpoint->state==TCP_ESTABLISHED?TCP_FIN_WAIT1:TCP_LAST_ACK;
	tcp_tx_queue_locked(endpoint,fin);
	spinlock_unlock(&endpoint->lock);
	/* Once queued, transport ownership survives a transient output failure.
	 * A deterministic output failure must still close the endpoint so a
	 * shutdown cannot leave an unsendable FIN in the retransmit queue. */
	output_error=tcp_segment_output(&flow,fin,hop_limit,true,dont_route);
	if(!output_error)tcp_ack_sent(endpoint,acknowledgement,0);
	tcp_tx_initial_output_result(endpoint,fin,output_error);
	if(output_error&&!tcp_output_error_retryable(output_error))
		tcp_endpoint_abort(endpoint,output_error);
	tcp_tx_put(fin);
	if(output_error&&!tcp_output_error_retryable(output_error))
		return SETERR(output_error);
	return 0;
}

static void tcp_listener_drain(tcp_endpoint*listener){
	list_queue children=list_queue_initiator;
	list*node;
	spinlock_lock(&listener->lock);
	while((node=list_queue_pop(&listener->syn_queue))){
		container_val(child,node,tcp_endpoint,listener_node);
		spinlock_lock(&child->lock);
		child->on_syn_queue=false;
		if(child->listener==listener)child->listener=NULL;
		spinlock_unlock(&child->lock);
		list_queue_push(&children,node);
	}
	while((node=list_queue_pop(&listener->accept_queue))){
		container_val(child,node,tcp_endpoint,listener_node);
		spinlock_lock(&child->lock);
		child->on_accept_queue=false;
		if(child->listener==listener)child->listener=NULL;
		spinlock_unlock(&child->lock);
		list_queue_push(&children,node);
	}
	listener->syn_count=0;
	listener->accept_count=0;
	spinlock_unlock(&listener->lock);
	while((node=list_queue_pop(&children))){
		container_val(child,node,tcp_endpoint,listener_node);
		inet_flow flow;
		uint32_t sequence=0,acknowledgement=0;
		uint8_t hop_limit=0;
		bool dont_route=false,reset=false;
		spinlock_lock(&child->lock);
		if(child->state==TCP_ESTABLISHED||child->state==TCP_CLOSE_WAIT){
			flow=child->flow;
			sequence=tcp_acceptable_sequence_locked(child);
			acknowledgement=child->rcv_nxt;
			hop_limit=child->hop_limit;
			dont_route=child->dont_route;
			reset=true;
		}
		spinlock_unlock(&child->lock);
		tcp_endpoint_abort(child,ECONNABORTED);
		if(reset)(void)tcp_control_output(&flow,sequence,acknowledgement,
			TH_RST|TH_ACK,0,0,hop_limit,dont_route);
		tcp_endpoint_put(listener);
		tcp_endpoint_put(child);
	}
}

int tcp_release(socket*sock){
	tcp_endpoint*endpoint=sock?sock->private:NULL;
	list_queue receive=list_queue_initiator;
	list_queue out_of_order=list_queue_initiator;
	inet_flow reset_flow;
	list*node;
	uint32_t reset_sequence=0,reset_acknowledgement=0;
	uint8_t reset_hop_limit=0;
	bool reset_dont_route=false;
	bool listener=false,abort=false,remove=false,need_fin=false;
	bool active_reset=false,linger_on=false,linger_abort=false;
	bool linger_timeout_abort=false;
	uint64_t linger_timeout=0;
	int fin_error=0;
	if(!endpoint)return 0;
	sock->private=NULL;
	spinlock_lock(&sock->lock);
	linger_on=sock->linger_on;
	linger_timeout=sock->linger_ms;
	spinlock_unlock(&sock->lock);
	linger_abort=linger_on&&!linger_timeout;
	/* Publish closure before waiting behind blocked send/recv operations. */
	spinlock_lock(&endpoint->lock);
	endpoint->released=true;
	endpoint->read_shutdown=true;
	endpoint->write_shutdown=true;
	if(endpoint->state==TCP_FIN_WAIT2&&!endpoint->state_deadline){
		if(!linger_abort){
			uint64_t now=timer_read_milliseconds();
			uint64_t timeout=tcp_fin_wait2_timeout_ms_locked(endpoint);
			endpoint->state_deadline=timeout?now+timeout:now;
			wait_queue_wake(&tcp_timer_wait);
		}
	}
	tcp_wake_all_locked(endpoint);
	spinlock_unlock(&endpoint->lock);
	(void)mutex_lock_uninterruptible(&endpoint->state_lock);
	(void)mutex_lock_uninterruptible(&endpoint->send_lock);
	(void)mutex_lock_uninterruptible(&endpoint->receive_lock);
	spinlock_lock(&endpoint->lock);
	listener=endpoint->state==TCP_LISTEN;
	active_reset=(endpoint->receive_bytes||endpoint->out_of_order_bytes)&&(
		endpoint->state==TCP_ESTABLISHED||endpoint->state==TCP_CLOSE_WAIT||endpoint->state==TCP_FIN_WAIT1||
		endpoint->state==TCP_FIN_WAIT2||endpoint->state==TCP_CLOSING||endpoint->state==TCP_LAST_ACK
	);
	active_reset=active_reset||(
		linger_abort&&(
			endpoint->state==TCP_ESTABLISHED||endpoint->state==TCP_CLOSE_WAIT||
			endpoint->state==TCP_FIN_WAIT1||endpoint->state==TCP_FIN_WAIT2||
			endpoint->state==TCP_CLOSING||endpoint->state==TCP_LAST_ACK
		)
	);
	if(active_reset){
		reset_flow=endpoint->flow;
		reset_sequence=tcp_acceptable_sequence_locked(endpoint);
		reset_acknowledgement=endpoint->rcv_nxt;
		reset_hop_limit=endpoint->hop_limit;
		reset_dont_route=endpoint->dont_route;
	}
	need_fin=!active_reset&&!endpoint->fin_sent&&(endpoint->state==TCP_ESTABLISHED||endpoint->state==TCP_CLOSE_WAIT);
	spinlock_unlock(&endpoint->lock);
	if(active_reset){
		/* Retire retransmits and remove the tuple before the final RST. */
		tcp_endpoint_abort(endpoint,0);
		(void)tcp_control_output(&reset_flow,reset_sequence,reset_acknowledgement,TH_RST|TH_ACK,0,0,reset_hop_limit,reset_dont_route);
	}else if(need_fin)fin_error=tcp_send_fin(endpoint);
	if (linger_on && linger_timeout && !fin_error && need_fin) {
		mutex_unlock(&endpoint->send_lock);
#ifdef CONFIG_FULL_SELFTEST
		if(endpoint->test_linger_wait)
			endpoint->test_linger_wait(endpoint,endpoint->test_linger_data);
#endif
	}
	if(linger_on&&linger_timeout&&!fin_error&&need_fin){
		uint64_t now=timer_read_milliseconds();
		uint64_t deadline=linger_timeout>UINT64_MAX-now?
			UINT64_MAX:now+linger_timeout;
		spinlock_lock(&endpoint->lock);
		while(
			endpoint->state==TCP_FIN_WAIT1||endpoint->state==TCP_CLOSING||
			endpoint->state==TCP_LAST_ACK
		){
			int wait_error;
			now=timer_read_milliseconds();
			if(now>=deadline){
				linger_timeout_abort=true;
				break;
			}
			wait_error=wait_queue_wait_guarded_timeout(
				&endpoint->state_wait,&endpoint->lock,deadline-now
			);
			if(wait_error){
				linger_timeout_abort=true;
				break;
			}
		}
		if(
			endpoint->state==TCP_FIN_WAIT1||endpoint->state==TCP_CLOSING||
			endpoint->state==TCP_LAST_ACK
		)linger_timeout_abort=true;
		spinlock_unlock(&endpoint->lock);
		if(linger_timeout_abort)tcp_endpoint_abort(endpoint,0);
	}
	if (linger_on && linger_timeout && !fin_error && need_fin)
		(void)mutex_lock_uninterruptible(&endpoint->send_lock);
	spinlock_lock(&endpoint->lock);
	/* Keep creator_uid after detaching the socket for REUSEPORT checks. */
	endpoint->creator_uid = sock->creator_uid;
	endpoint->owner=NULL;
	receive=endpoint->receive;
	endpoint->receive=(list_queue)list_queue_initiator;
	out_of_order=endpoint->out_of_order;
	endpoint->out_of_order=(list_queue)list_queue_initiator;
	endpoint->receive_bytes=0;
	endpoint->receive_charge=0;
	endpoint->out_of_order_bytes=0;
	endpoint->out_of_order_charge=0;
	endpoint->out_of_order_chunks = 0;
	if(listener){
		endpoint->state=TCP_CLOSE;
		endpoint->closed=true;
		remove=true;
	}else if(fin_error||endpoint->state==TCP_SYN_SENT||endpoint->state==TCP_SYN_RECV)abort=true;
	else if(endpoint->state==TCP_CLOSE){
		endpoint->closed=true;
		remove=true;
	}
	tcp_wake_all_locked(endpoint);
	spinlock_unlock(&endpoint->lock);
	mutex_unlock(&endpoint->receive_lock);
	mutex_unlock(&endpoint->send_lock);
	mutex_unlock(&endpoint->state_lock);
	while((node=list_queue_pop(&receive))){
		container_val(chunk,node,tcp_rx_chunk,node);
		tcp_rx_free(chunk);
	}
	while((node=list_queue_pop(&out_of_order))){
		container_val(chunk,node,tcp_rx_chunk,node);
		tcp_rx_free(chunk);
	}
	if(listener)tcp_listener_drain(endpoint);
	if(abort)tcp_endpoint_abort(endpoint,0);
	else if(remove)tcp_table_remove(endpoint);
	tcp_endpoint_put(endpoint);
	return 0;
}

int tcp_shutdown(socket*sock,int how){
	tcp_endpoint*endpoint=sock?sock->private:NULL;
	bool shut_read=how==SHUT_RD||how==SHUT_RDWR;
	bool shut_write=how==SHUT_WR||how==SHUT_RDWR;
	int state,r=0;
	if(unlikely(!endpoint))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	state=endpoint->state;
	if(state==TCP_LISTEN&&shut_read){
		endpoint->state=TCP_CLOSE;
		endpoint->read_shutdown=true;
		tcp_wake_all_locked(endpoint);
		spinlock_unlock(&endpoint->lock);
		tcp_listener_drain(endpoint);
		spinlock_lock(&sock->lock);
		sock->accepting=false;
		spinlock_unlock(&sock->lock);
		return 0;
	}
	if(state==TCP_CLOSE||state==TCP_LISTEN||state==TCP_SYN_SENT||state==TCP_SYN_RECV){
		spinlock_unlock(&endpoint->lock);
		RET(ENOTCONN);
	}
	if(shut_read)endpoint->read_shutdown=true;
	if(shut_write)endpoint->write_shutdown=true;
	tcp_wake_all_locked(endpoint);
	spinlock_unlock(&endpoint->lock);
	if(shut_write){
		(void)mutex_lock_uninterruptible(&endpoint->send_lock);
		r=tcp_send_fin(endpoint);
		mutex_unlock(&endpoint->send_lock);
	}
	if(r)return SETERR(r);
	return 0;
}

int tcp_ioctl(
	socket*sock,uint64_t action,uint64_t value,struct mm_struct*mm,
	intn_t*result
){
	tcp_endpoint*endpoint=sock?sock->private:NULL;
	int at_mark;
	if(action!=SIOCATMARK)return inet_socket_ioctl(sock,action,value,mm,result);
	if(unlikely(!endpoint||!value))RET(EFAULT);
	spinlock_lock(&endpoint->lock);
	at_mark=tcp_urgent_at_mark_locked(endpoint)?1:0;
	spinlock_unlock(&endpoint->lock);
	if(mm){
		if(mm_copy_to_user(mm,(uintn_t)value,&at_mark,sizeof(at_mark))!=0)
			RET(EFAULT);
	}else memcpy((void*)(uintptr_t)value,&at_mark,sizeof(at_mark));
	if(result)*result=0;
	return 0;
}

uint32_t tcp_poll(socket*sock,poll_table*table){
	tcp_endpoint*endpoint=sock?sock->private:NULL;
	uint32_t mask=0;
	size_t receive_lowat;
	bool error,oob_inline;
	if(unlikely(!endpoint))return POLLNVAL;
	poll_wait_key(sock->file,&endpoint->read_wait,table,POLLIN|POLLRDNORM|POLLPRI|POLLRDHUP|POLLERR|POLLHUP);
	poll_wait_key(sock->file,&endpoint->accept_wait,table,POLLIN|POLLRDNORM|POLLERR|POLLHUP);
	poll_wait_key(sock->file,&endpoint->write_wait,table,POLLOUT|POLLWRNORM|POLLERR|POLLHUP);
	poll_wait_key(sock->file,&endpoint->state_wait,table,POLLOUT|POLLWRNORM|POLLERR|POLLHUP);
	spinlock_lock(&sock->lock);
	receive_lowat=sock->receive_lowat?:1;
	error=sock->error!=0;
	oob_inline=sock->oob_inline;
	spinlock_unlock(&sock->lock);
	spinlock_lock(&endpoint->lock);
	if(endpoint->state==TCP_LISTEN){
		if(endpoint->accept_queue.head)mask|=POLLIN|POLLRDNORM;
	}else{
		if(endpoint->receive_bytes>=receive_lowat||endpoint->peer_fin||endpoint->read_shutdown)
			mask|=POLLIN|POLLRDNORM;
		if(
			!oob_inline&&tcp_urgent_at_mark_locked(endpoint)&&
			endpoint->receive_bytes<=receive_lowat&&
			!endpoint->peer_fin&&!endpoint->read_shutdown
		)mask&=~(POLLIN|POLLRDNORM);
		if(endpoint->urgent_data&TCP_URG_VALID)mask|=POLLPRI;
		if(endpoint->peer_fin||endpoint->read_shutdown)mask|=POLLRDHUP;
		if(
			endpoint->connect_ready||endpoint->write_shutdown||endpoint->closed||endpoint->state==TCP_CLOSE||
			((endpoint->state==TCP_ESTABLISHED||endpoint->state==TCP_CLOSE_WAIT)&&
				tcp_send_available_locked(endpoint)&&
				tcp_notsent_lowat_poll_ready_locked(endpoint))
		)mask|=POLLOUT|POLLWRNORM;
	}
	if(endpoint->closed||endpoint->state==TCP_CLOSE||endpoint->state==TCP_TIME_WAIT)mask|=POLLHUP;
	if(error)mask|=POLLERR;
	spinlock_unlock(&endpoint->lock);
	return mask;
}
