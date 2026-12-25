#include "unix-private.h"
#include<kernel/security/security.h>
#include<kernel/time/timer.h>
#include<kernel/task/handoff.h>
#include<kernel/task/restart.h>

static int unix_release(socket*sock){
	unix_endpoint*endpoint=sock?sock->private:NULL;
	if(!endpoint)return 0;
	sock->private=NULL;
	unix_endpoint_close(endpoint);
	unix_endpoint_put(endpoint); /* socket ownership */
	return 0;
}

static int unix_bind(socket*sock,const socket_address*address){
	unix_endpoint*endpoint=sock?sock->private:NULL;
	unix_name name;
	file*node=NULL;
	int r;
	if(unlikely(!endpoint))RET(EINVAL);
	if((r=unix_address_parse(address,false,&name))!=0)return r;
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed||endpoint->bound||endpoint->connecting){
		spinlock_unlock(&endpoint->lock);
		RET(endpoint->closed?EBADF:EINVAL);
	}
	/* Reserve this socket against a concurrent bind while path creation runs. */
	endpoint->bound=true;
	endpoint->abstract=name.abstract;
	endpoint->local=name.address;
	spinlock_unlock(&endpoint->lock);
	if(!name.abstract&&(r=unix_path_create(name.path,&node))!=0)goto fail;
	if((r=unix_registry_add(endpoint,&name,node))!=0){
		if(node){
			file_remove(node);
			file_unref(node);
		}
		goto fail;
	}
	return 0;
	fail:
	spinlock_lock(&endpoint->lock);
	endpoint->bound=false;
	endpoint->abstract=false;
	unix_address_unnamed(&endpoint->local);
	spinlock_unlock(&endpoint->lock);
	return SETERR(r);
}

static int unix_listen(socket*sock,int backlog){
	unix_endpoint*endpoint=sock?sock->private:NULL;
	unix_endpoint*peer;
	if(unlikely(!endpoint))RET(EINVAL);
	if(unlikely(endpoint->type!=SOCK_STREAM&&endpoint->type!=SOCK_SEQPACKET))
		RET(EOPNOTSUPP);
	peer=unix_peer_get(endpoint);
	if(peer){
		unix_endpoint_put(peer);
		RET(EINVAL);
	}
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed){
		spinlock_unlock(&endpoint->lock);
		RET(EBADF);
	}
	if(!endpoint->bound){
		spinlock_unlock(&endpoint->lock);
		RET(EINVAL);
	}
	if(endpoint->connecting){
		spinlock_unlock(&endpoint->lock);
		RET(EINVAL);
	}
	if(backlog<1)backlog=1;
	if((unsigned)backlog>UNIX_BACKLOG_MAX)backlog=UNIX_BACKLOG_MAX;
	endpoint->backlog=(unsigned)backlog;
	endpoint->owner_credentials=unix_current_credentials();
	endpoint->listening=true;
	wait_queue_wake(&endpoint->write_wait);
	spinlock_unlock(&endpoint->lock);
	return 0;
}

static void unix_connecting_set(unix_endpoint*endpoint,bool value){
	spinlock_lock(&endpoint->lock);
	endpoint->connecting=value;
	spinlock_unlock(&endpoint->lock);
}

static int unix_connect_connection(
	socket *sock,unix_endpoint*source,unix_endpoint*listener,int flags
){
	int security_error=security_unix_stream_connect(sock,listener);
	if(security_error)return security_error;
	unix_endpoint*server=NULL,*existing;
	socket_address listener_name,source_name;
	struct ucred listener_credentials;
	struct security_identity listener_security;
	int r=0;
	if(unlikely(source==listener))RET(EINVAL);
	existing=unix_peer_get(source);
	if(existing){
		unix_endpoint_put(existing);
		RET(EISCONN);
	}
	spinlock_lock(&source->lock);
	if(source->connecting){
		spinlock_unlock(&source->lock);
		RET(EALREADY);
	}
	if(source->listening){
		spinlock_unlock(&source->lock);
		RET(EINVAL);
	}
	source->connecting=true;
	source_name=source->local;
	spinlock_unlock(&source->lock);
	if(unlikely(!(server=unix_endpoint_new(source->type)))){
		r=ENOMEM;
		goto done;
	}
	/* The child is still private, so publish its pending owner before peers. */
	server->listener=unix_get(listener);
	retry_listener:
	spinlock_lock(&listener->lock);
	while(listener->pending.count>=listener->backlog){
		if(listener->closed||!listener->listening){
			r=ECONNREFUSED;
			goto unlock_listener;
		}
		if(has_bit(flags,SOCK_NONBLOCK)){
			r=EAGAIN;
			goto unlock_listener;
		}
		if((r=sched_handoff_wait(
			&listener->write_wait,&listener->lock,NULL,0
		))!=0)goto unlock_listener;
	}
	if(listener->closed||!listener->listening){
		r=ECONNREFUSED;
		goto unlock_listener;
	}
	if(listener->type!=source->type){
		r=EPROTOTYPE;
		goto unlock_listener;
	}
	spinlock_unlock(&listener->lock);

	spinlock_lock(&unix_global_lock);
	spinlock_lock(&listener->lock);
	if(listener->closed||!listener->listening)r=ECONNREFUSED;
	else if(listener->type!=source->type)r=EPROTOTYPE;
	else if(listener->pending.count>=listener->backlog){
		spinlock_unlock(&listener->lock);
		spinlock_unlock(&unix_global_lock);
		goto retry_listener;
	}
	if(r){
		spinlock_unlock(&listener->lock);
		spinlock_unlock(&unix_global_lock);
		goto done;
	}
	listener_name=listener->local;
	listener_credentials=listener->owner_credentials;
	listener_security=listener->security;
	server->local=listener_name;
	server->owner_credentials=listener_credentials;
	server->security=listener_security;
	server->peer_name=source_name;
	server->peer_credentials=unix_current_credentials();
	server->peer_security=source->security;
	server->has_peer_credentials=true;
	r=unix_peer_link_locked(source,server,true);
	if(!r){
		list_queue_push(&listener->pending,&server->pending_node);
		wait_queue_wake(&listener->accept_wait);
	}
	spinlock_unlock(&listener->lock);
	if(!r){
		/*
		 * The child can be accepted, closed and freed from here on. Closing it takes
		 * the global lock before it marks the source, so that comes after this.
		 */
		server=NULL;
		spinlock_lock(&source->lock);
		source->peer_name=listener_name;
		source->peer_credentials=listener_credentials;
		source->peer_security=listener_security;
		source->has_peer_credentials=true;
		source->peer_write_closed=false;
		source->peer_closed=false;
		wait_queue_wake_all(&source->write_wait);
		spinlock_unlock(&source->lock);
	}
	spinlock_unlock(&unix_global_lock);
	goto done;

	unlock_listener:
	spinlock_unlock(&listener->lock);
	done:
	unix_connecting_set(source,false);
	if(server){
		unix_endpoint_close(server);
		unix_endpoint_put(server);
	}
	if(r==EINTR&&!socket_send_timeout_ms(sock))syscall_restart_mark(SYSCALL_RESTART_SYS);
	if(r)return SETERR(r);
	return 0;
}

static int unix_connect(
	socket*sock,const socket_address*address,int flags
){
	unix_endpoint*source=sock?sock->private:NULL,*destination=NULL;
	unix_name name;
	socket_address destination_name;
	struct ucred destination_credentials;
	sa_family_t family;
	int r=0;
	if(unlikely(!source||!address))RET(EINVAL);
	if((r=unix_address_parse(address,true,&name))!=0)return r;
	memcpy(&family,name.address.data,sizeof(family));
	if(family==AF_UNSPEC){
		if(source->type!=SOCK_DGRAM)RET(EINVAL);
		unix_peer_replace(source,NULL);
		spinlock_lock(&source->lock);
		unix_address_unnamed(&source->peer_name);
		source->has_peer_credentials=false;
		spinlock_unlock(&source->lock);
		spinlock_lock(&sock->lock);
		sock->state=SOCKET_UNCONNECTED;
		spinlock_unlock(&sock->lock);
		return 0;
	}
	destination=unix_registry_lookup(&name,&r);
	if(r)return r;
	if(destination->type!=source->type){
		r=EPROTOTYPE;
		goto done;
	}
	if(source->type==SOCK_DGRAM){
		spinlock_lock(&destination->lock);
		if(destination->closed)r=ECONNREFUSED;
		else{
			destination_name=destination->local;
			destination_credentials=destination->owner_credentials;
		}
		spinlock_unlock(&destination->lock);
		if(!r){
			spinlock_lock(&source->lock);
			source->peer_name=destination_name;
			source->peer_credentials=destination_credentials;
			source->peer_security=destination->security;
			source->has_peer_credentials=true;
			spinlock_unlock(&source->lock);
			unix_peer_replace(source,destination);
		}
	}else r=unix_connect_connection(sock,source,destination,flags);
	done:
	unix_endpoint_put(destination);
	if(r)return SETERR(r);
	return 0;
}

static int unix_socketpair(socket*first,socket*second){
	unix_endpoint*a=first?first->private:NULL,*b=second?second->private:NULL;
	struct ucred credentials=unix_current_credentials();
	int r;
	if(unlikely(!a||!b||a->type!=b->type))RET(EINVAL);
	if((r=unix_peer_link(a,b,true))!=0)return r;
	spinlock_lock(&a->lock);
	a->peer_credentials=credentials;
	a->peer_security=b->security;
	a->has_peer_credentials=true;
	spinlock_unlock(&a->lock);
	spinlock_lock(&b->lock);
	b->peer_credentials=credentials;
	b->peer_security=a->security;
	b->has_peer_credentials=true;
	spinlock_unlock(&b->lock);
	return 0;
}

static int unix_accept(
	socket*sock,socket*accepted,int flags,socket_address*peer
){
	unix_endpoint*listener=sock?sock->private:NULL,*child,*pending_listener;
	list*l;
	uint64_t timeout,deadline=0;
	int r=0;
	if(unlikely(!listener||!accepted||accepted->private))RET(EINVAL);
	timeout=socket_receive_timeout_ms(sock);
	if(timeout){
		uint64_t now=timer_read_milliseconds();
		deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	}
	spinlock_lock(&listener->lock);
	while(!(l=listener->pending.head)){
		if(listener->closed||!listener->listening){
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
			else r=sched_handoff_wait(
				&listener->accept_wait,&listener->lock,NULL,deadline-now
			);
			if(r==ETIMEDOUT)r=EAGAIN;
		}else r=sched_handoff_wait(
			&listener->accept_wait,&listener->lock,NULL,0
		);
		if(r)goto done;
	}
	l=list_queue_pop(&listener->pending);
	container_val(found,l,unix_endpoint,pending_node);
	child=found;
	accepted->private=child; /* transfer pending ownership to the socket */
	if(peer)*peer=child->peer_name;
	wait_queue_wake(&listener->write_wait);
	done:
	spinlock_unlock(&listener->lock);
	if(!r){
		spinlock_lock(&unix_global_lock);
		pending_listener=child->listener;
		child->listener=NULL;
		unix_rights_schedule_locked();
		spinlock_unlock(&unix_global_lock);
		if(pending_listener)unix_endpoint_put(pending_listener);
	}
	if(r)return SETERR(r);
	return 0;
}

static int unix_getname(
	socket*sock,socket_address*address,bool peer
){
	unix_endpoint*endpoint=sock?sock->private:NULL;
	if(unlikely(!endpoint||!address))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	if(peer&&!endpoint->has_peer_credentials){
		spinlock_unlock(&endpoint->lock);
		RET(ENOTCONN);
	}
	*address=peer?endpoint->peer_name:endpoint->local;
	spinlock_unlock(&endpoint->lock);
	return 0;
}

static int unix_option_copy(
	socket_buffer*value,socklen_t*length,const void*data,size_t size
){
	size_t copy;
	if(unlikely(!value||!length||(!data&&size)))RET(EINVAL);
	copy=MIN((size_t)*length,size);
	if(copy&&socket_buffer_write(value,0,data,copy)!=0)RET(EFAULT);
	*length=(socklen_t)copy;
	return 0;
}

static int unix_setsockopt(
	socket*sock,int level,int option,const socket_buffer*value
){
	unix_endpoint*endpoint=sock?sock->private:NULL;
	int enabled;
	if(unlikely(!endpoint||!value))RET(EINVAL);
	if(level!=SOL_SOCKET||option!=SO_PASSCRED)RET(ENOPROTOOPT);
	if(unlikely(value->length<sizeof(enabled)))RET(EINVAL);
	if(socket_buffer_read(value,0,&enabled,sizeof(enabled))!=0)RET(EFAULT);
	__atomic_store_n(&endpoint->passcred,enabled!=0,__ATOMIC_RELEASE);
	return 0;
}

static int unix_getsockopt(
	socket*sock,int level,int option,socket_buffer*value,socklen_t*length
){
	unix_endpoint*endpoint=sock?sock->private:NULL;
	struct ucred credentials;
	int enabled;
	if(unlikely(!endpoint||!value||!length))RET(EINVAL);
	if(level!=SOL_SOCKET)RET(ENOPROTOOPT);
	spinlock_lock(&endpoint->lock);
	switch(option){
		case SO_PASSCRED:
			enabled=__atomic_load_n(&endpoint->passcred,__ATOMIC_ACQUIRE)?1:0;
			spinlock_unlock(&endpoint->lock);
			return unix_option_copy(value,length,&enabled,sizeof(enabled));
		case SO_PEERCRED:
			if(!endpoint->has_peer_credentials){
				spinlock_unlock(&endpoint->lock);
				RET(ENOTCONN);
			}
			credentials=endpoint->peer_credentials;
			spinlock_unlock(&endpoint->lock);
			return unix_option_copy(
				value,length,&credentials,sizeof(credentials)
			);
		default:
			spinlock_unlock(&endpoint->lock);
			RET(ENOPROTOOPT);
	}
}

static int unix_shutdown(socket*sock,int how){
	unix_endpoint*endpoint=sock?sock->private:NULL,*peer;
	list_queue packets=list_queue_initiator;
	list*l;
	int r=0;
	if(unlikely(!endpoint))RET(EINVAL);
	if(unlikely(!(peer=unix_peer_get(endpoint))))RET(ENOTCONN);
	if(how==SHUT_RD||how==SHUT_RDWR){
		if((r=mutex_lock_handoff(&endpoint->receive_lock))!=0)goto done;
		spinlock_lock(&endpoint->lock);
		endpoint->read_shutdown=true;
		packets=endpoint->receive;
		endpoint->receive=(list_queue)list_queue_initiator;
		endpoint->queued_bytes=0;
		wait_queue_wake(&endpoint->read_wait);
		wait_queue_wake(&endpoint->write_wait);
		spinlock_unlock(&endpoint->lock);
		mutex_unlock(&endpoint->receive_lock);
		while((l=list_queue_pop(&packets))){
			container_val(packet,l,unix_packet,node);
			unix_packet_free(packet);
		}
	}
	if(how==SHUT_WR||how==SHUT_RDWR){
		spinlock_lock(&endpoint->lock);
		endpoint->write_shutdown=true;
		wait_queue_wake_all(&endpoint->write_wait);
		spinlock_unlock(&endpoint->lock);
		unix_peer_notify_closed(peer,false);
	}
	done:
	unix_endpoint_put(peer);
	if(r)return SETERR(r);
	return 0;
}

static void unix_file_ref_changed(void){
	unix_rights_schedule();
}

const socket_operations unix_operations={
	.release=unix_release,
	.bind=unix_bind,
	.connect=unix_connect,
	.socketpair=unix_socketpair,
	.listen=unix_listen,
	.accept=unix_accept,
	.getname=unix_getname,
	.sendmsg=unix_sendmsg,
	.recvmsg=unix_recvmsg,
	.setsockopt=unix_setsockopt,
	.getsockopt=unix_getsockopt,
	.shutdown=unix_shutdown,
	.poll=unix_poll,
	.file_ref_changed=unix_file_ref_changed,
};

int unix_socket_create(socket*sock,int protocol){
	unix_endpoint*endpoint;
	if(unlikely(!sock))RET(EINVAL);
	if(unlikely(protocol!=0))RET(EPROTONOSUPPORT);
	if(
		unlikely(
			sock->type!=SOCK_STREAM&&sock->type!=SOCK_DGRAM&&
			sock->type!=SOCK_SEQPACKET
		)
	)RET(ESOCKTNOSUPPORT);
	if(unlikely(!(endpoint=unix_endpoint_new(sock->type))))RET(ENOMEM);
	sock->private=endpoint;
	sock->ops=&unix_operations;
	return 0;
}

static socket_family unix_family={
	.family=AF_UNIX,
	.create=unix_socket_create,
};
REGISTER_SOCKET_FAMILY(unix_family);
