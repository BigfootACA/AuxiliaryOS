#include "tcp-private.h"
#include<kernel/time/timer.h>

int tcp_getname(socket*sock,socket_address*address,bool peer){
	tcp_endpoint*endpoint=sock?sock->private:NULL;
	inet_endpoint_address result;
	if(unlikely(!endpoint||!address))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	if(peer&&(endpoint->state==TCP_CLOSE||endpoint->state==TCP_LISTEN||inet_address_is_any(&endpoint->flow.remote.address))){
		spinlock_unlock(&endpoint->lock);
		RET(ENOTCONN);
	}
	result=peer?endpoint->flow.remote:endpoint->flow.local;
	if(!peer){
		uint32_t owner_ifindex=tcp_owner_ifindex(endpoint);
		if(endpoint->state==TCP_CLOSE||endpoint->state==TCP_LISTEN)result.address=endpoint->bind_address;
		if(owner_ifindex)result.ifindex=owner_ifindex;
	}
	spinlock_unlock(&endpoint->lock);
	inet_endpoint_present((sa_family_t)sock->domain,&result);
	inet_address_store(address,&result);
	if(address->length)return 0;
	return SETERR(EAFNOSUPPORT);
}

int tcp_connect(socket*sock,const socket_address*address,int flags){
	tcp_endpoint*endpoint=sock?sock->private:NULL;
	inet_endpoint_address remote;
	inet_flow flow;
	inet_route route;
	tcp_tx_segment*syn=NULL;
	uint32_t ifindex,iss;
	uint16_t receive_window;
	uint8_t hop_limit,receive_scale;
	bool dont_route;
	size_t path_mss,user_mss,local_mss;
	uint64_t timeout,deadline=0;
	int r=0;
	if(unlikely(!endpoint||!address||flags&~SOCK_NONBLOCK))RET(EINVAL);
	timeout=socket_send_timeout_ms(sock);
	if(timeout){
		uint64_t now=timer_read_milliseconds();
		deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	}
	CHKRET(inet_address_parse((sa_family_t)sock->domain,address,false,&remote));
	if(unlikely(!remote.port||inet_address_is_any(&remote.address)))RET(EINVAL);
	CHKRET(mutex_lock(&endpoint->state_lock));
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else if(endpoint->state==TCP_SYN_SENT)r=EALREADY;
	else if(endpoint->state!=TCP_CLOSE)r=EISCONN;
	spinlock_unlock(&endpoint->lock);
	if(r)goto done;
	ifindex=__atomic_load_n(&sock->bound_ifindex,__ATOMIC_ACQUIRE);
	if((r=tcp_autobind(endpoint,ifindex))!=0)goto done;
	spinlock_lock(&endpoint->lock);
	flow=endpoint->flow;
	flow.local.address=endpoint->bind_address;
	r=tcp_ifindex_merge(ifindex,endpoint->bound_ifindex,&flow.local.ifindex);
	if(r){
		spinlock_unlock(&endpoint->lock);
		goto done;
	}
	flow.remote=remote;
	r=tcp_flow_normalize_locked(endpoint,&flow);
	hop_limit=endpoint->hop_limit;
	dont_route=endpoint->dont_route;
	user_mss=endpoint->user_mss;
	spinlock_unlock(&endpoint->lock);
	if(r)goto done;
	if((r=inet_flow_route(&flow,&route,dont_route))!=0)goto done;
	if(route.transport_mtu<=TCP_HEADER_MIN){
		r=EMSGSIZE;
		goto done;
	}
	path_mss=route.transport_mtu-TCP_HEADER_MIN;
	path_mss = MAX(path_mss, (size_t)TCP_RECEIVE_MSS_MIN);
	local_mss=user_mss?MIN(user_mss,path_mss):path_mss;
	iss=tcp_new_isn(&flow);
	spinlock_lock(&endpoint->lock);
	endpoint->rcv_wscale=tcp_receive_scale_locked(endpoint);
	receive_window=tcp_syn_receive_window_locked(endpoint);
	receive_scale=endpoint->rcv_wscale;
	spinlock_unlock(&endpoint->lock);
	syn=tcp_segment_new_scaled(
		&flow,iss,0,TH_SYN,receive_window,local_mss,receive_scale,NULL,0
	);
	if(unlikely(!syn)){
		r=errno?:ENOMEM;
		goto done;
	}
	spinlock_lock(&tcp_table_lock);
	if(tcp_tuple_conflict_locked(endpoint,&flow,flow.local.ifindex))r=EADDRNOTAVAIL;
	spinlock_lock(&endpoint->lock);
	if(!r&&(endpoint->closed||endpoint->state!=TCP_CLOSE))r=EBUSY;
	else if(!r){
		endpoint->flow=flow;
		endpoint->iss=iss;
		endpoint->snd_una=iss;
		endpoint->snd_nxt=iss;
		endpoint->irs=0;
		endpoint->rcv_nxt=0;
		endpoint->snd_wl1=0;
		endpoint->snd_wl2=0;
		endpoint->peer_fin=false;
		endpoint->connect_ready=false;
		endpoint->fin_sent=false;
		endpoint->fin_acked=false;
		endpoint->read_shutdown=false;
		endpoint->write_shutdown=false;
		endpoint->error=0;
		endpoint->path_mss=path_mss;
		endpoint->local_mss=local_mss;
		spinlock_lock(&sock->lock);
		sock->error=0;
		spinlock_unlock(&sock->lock);
		endpoint->state=TCP_SYN_SENT;
		tcp_tx_queue_locked(endpoint,syn);
	}
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&tcp_table_lock);
	if(r)goto done;
	/* Keep transient queue pressure on the retransmit path, but fail a
	 * connection immediately when the route or device rejects the SYN. */
	r=tcp_segment_output(&flow,syn,hop_limit,true,dont_route);
	tcp_tx_mark_transmitted(endpoint,syn);
	if(r&&!tcp_output_error_retryable(r)){
		tcp_endpoint_abort(endpoint,r);
		goto done;
	}
	if(r)r=0;
	spinlock_lock(&endpoint->lock);
	if(endpoint->state==TCP_ESTABLISHED){
		spinlock_unlock(&endpoint->lock);
		r=0;
		goto done;
	}
	if(has_bit(flags,SOCK_NONBLOCK)){
		spinlock_unlock(&endpoint->lock);
		r=EINPROGRESS;
		goto done;
	}
	while(endpoint->state==TCP_SYN_SENT&&!endpoint->error){
		if(deadline){
			uint64_t now=timer_read_milliseconds();
			/* Linux leaves the active open running when SO_SNDTIMEO expires. */
			if(now>=deadline)r=EINPROGRESS;
			else r=wait_queue_wait_guarded_timeout(
				&endpoint->state_wait,&endpoint->lock,deadline-now
			);
			if(r==ETIMEDOUT)r=EINPROGRESS;
		}else r=wait_queue_wait_guarded(
			&endpoint->state_wait,&endpoint->lock
		);
		if(r)break;
	}
	if(!r&&endpoint->state!=TCP_ESTABLISHED)r=tcp_take_error_locked(endpoint)?:ECONNREFUSED;
	spinlock_unlock(&endpoint->lock);
	done:
	if(syn)tcp_tx_put(syn);
	mutex_unlock(&endpoint->state_lock);
	if(r)return SETERR(r);
	return 0;
}

int tcp_listen(socket*sock,int backlog){
	tcp_endpoint*endpoint=sock?sock->private:NULL;
	uint32_t ifindex,effective;
	int r=0;
	if(unlikely(!endpoint))RET(EINVAL);
	CHKRET(mutex_lock(&endpoint->state_lock));
	ifindex=__atomic_load_n(&sock->bound_ifindex,__ATOMIC_ACQUIRE);
	spinlock_lock(&tcp_table_lock);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else if(endpoint->state!=TCP_CLOSE&&endpoint->state!=TCP_LISTEN)r=EINVAL;
	else if((r=tcp_ifindex_merge(ifindex,endpoint->bound_ifindex,&effective))==0){
		if(!endpoint->bound)r=tcp_bind_port_locked(
			endpoint,&endpoint->bind_address,0,effective,false);
		if(!r&&endpoint->state!=TCP_LISTEN&&tcp_listener_conflict_locked(endpoint))r=EADDRINUSE;
	}
	if(!r){
		endpoint->backlog=(unsigned)MIN(backlog>0?backlog:1,(int)TCP_BACKLOG_MAX);
		endpoint->state=TCP_LISTEN;
		tcp_owner_state_locked(endpoint,SOCKET_UNCONNECTED);
	}
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&tcp_table_lock);
	mutex_unlock(&endpoint->state_lock);
	if(r)return SETERR(r);
	return 0;
}

int tcp_accept(socket*sock,socket*accepted,int flags,socket_address*peer){
	tcp_endpoint*listener=sock?sock->private:NULL,*child=NULL;
	tcp_endpoint*listener_reference=NULL;
	list*node;
	uint32_t bound_ifindex;
	uint64_t timeout,deadline=0;
	int r=0;
	if(unlikely(!listener||!accepted||accepted->private||flags&~(SOCK_NONBLOCK|SOCK_CLOEXEC)))RET(EINVAL);
	timeout=socket_receive_timeout_ms(sock);
	if(timeout){
		uint64_t now=timer_read_milliseconds();
		deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	}
	spinlock_lock(&listener->lock);
	while(!(node=listener->accept_queue.head)){
		if(listener->closed||listener->state!=TCP_LISTEN){
			r=EINVAL;
			goto done;
		}
		if(has_bit(flags,SOCK_NONBLOCK)){
			r=EAGAIN;
			goto done;
		}
		if(deadline){
			uint64_t now=timer_read_milliseconds();
			if(now>=deadline)r=ETIMEDOUT;
			else r=wait_queue_wait_guarded_timeout(
				&listener->accept_wait,&listener->lock,deadline-now
			);
			if(r==ETIMEDOUT)r=EAGAIN;
		}else r=wait_queue_wait_guarded(
			&listener->accept_wait,&listener->lock
		);
		if(r)goto done;
	}
	node=list_queue_pop(&listener->accept_queue);
	if(listener->accept_count)listener->accept_count--;
	container_val(found,node,tcp_endpoint,listener_node);
	child=found;
	spinlock_lock(&child->lock);
	child->on_accept_queue=false;
	listener_reference=child->listener;
	child->listener=NULL;
	child->owner=accepted;
	child->creator_uid=accepted->creator_uid;
	accepted->private=child;
	accepted->protocol=IPPROTO_TCP;
	bound_ifindex=child->bound_ifindex;
	if(peer){
		inet_endpoint_address remote=child->flow.remote;
		inet_endpoint_present((sa_family_t)accepted->domain,&remote);
		inet_address_store(peer,&remote);
	}
	spinlock_unlock(&child->lock);
	done:
	spinlock_unlock(&listener->lock);
	if(listener_reference)tcp_endpoint_put(listener_reference);
	if(!r&&child){
		__atomic_store_n(&accepted->bound_ifindex,bound_ifindex,__ATOMIC_RELEASE);
		spinlock_lock(&accepted->lock);
		accepted->state=SOCKET_CONNECTED;
		spinlock_unlock(&accepted->lock);
	}
	if(r)return SETERR(r);
	return 0;
}
