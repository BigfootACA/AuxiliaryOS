#include "unix-private.h"
#include<kernel/security/security.h>
#include<kernel/time/timer.h>
#include<kernel/task/handoff.h>

/* No packet is selected while idle. Release receive serialization before
 * acknowledging freeze, then reacquire it outside the endpoint spinlock.
 * On error both locks are released; on success both are held for rechecking. */
static int unix_receive_wait(unix_endpoint*endpoint,uint64_t deadline){
	uint64_t now=timer_read_milliseconds();
	int error=deadline&&now>=deadline?EAGAIN:0;
	mutex_unlock(&endpoint->receive_lock);
	if(!error)error=sched_handoff_wait(&endpoint->read_wait,&endpoint->lock,NULL,deadline?deadline-now:0);
	spinlock_unlock(&endpoint->lock);
	if(error)return error==ETIMEDOUT?EAGAIN:error;
	if((error=mutex_lock_handoff(&endpoint->receive_lock)))return error;
	spinlock_lock(&endpoint->lock);
	return 0;
}

static int unix_enqueue(
	unix_endpoint*destination,unix_packet*packet,bool nonblock,
	uint64_t deadline
){
	int r=0;
	bool connection;
	if(unlikely(!destination||!packet))RET(EINVAL);
	connection=destination->type==SOCK_STREAM||
		destination->type==SOCK_SEQPACKET;
	if(unlikely(packet->charge>UNIX_BUFFER_SIZE))RET(EMSGSIZE);
	for(;;){
		spinlock_lock(&destination->lock);
		while(destination->queued_bytes>UNIX_BUFFER_SIZE-packet->charge){
			if(destination->closed||destination->read_shutdown){
				r=connection?EPIPE:ECONNREFUSED;
				goto done;
			}
			if(nonblock){
				r=EAGAIN;
				goto done;
			}
			if(deadline){
				uint64_t now=timer_read_milliseconds();
				if(now>=deadline)r=ETIMEDOUT;
				else r=sched_handoff_wait(
					&destination->write_wait,&destination->lock,NULL,deadline-now
				);
				if(r==ETIMEDOUT)r=EAGAIN;
			}else r=sched_handoff_wait(
				&destination->write_wait,&destination->lock,NULL,0
			);
			if(r)goto done;
		}
		if(destination->closed||destination->read_shutdown){
			r=connection?EPIPE:ECONNREFUSED;
			goto done;
		}
		if(!packet->edge_count){
			list_queue_push(&destination->receive,&packet->node);
			destination->queued_bytes+=packet->charge;
			wait_queue_wake(&destination->read_wait);
			spinlock_unlock(&destination->lock);
			return 0;
		}
		spinlock_unlock(&destination->lock);

		spinlock_lock(&unix_global_lock);
		spinlock_lock(&destination->lock);
		if(destination->closed||destination->read_shutdown){
			r=connection?EPIPE:ECONNREFUSED;
			spinlock_unlock(&destination->lock);
			spinlock_unlock(&unix_global_lock);
			return SETERR(r);
		}
		if(destination->queued_bytes>UNIX_BUFFER_SIZE-packet->charge){
			spinlock_unlock(&destination->lock);
			spinlock_unlock(&unix_global_lock);
			continue;
		}
		unix_rights_link_locked(packet,destination);
		list_queue_push(&destination->receive,&packet->node);
		destination->queued_bytes+=packet->charge;
		wait_queue_wake(&destination->read_wait);
		spinlock_unlock(&destination->lock);
		spinlock_unlock(&unix_global_lock);
		return 0;
		done:
		spinlock_unlock(&destination->lock);
		if(r)return SETERR(r);
		return 0;
	}
}

static int unix_stream_capacity(
	unix_endpoint*destination,size_t overhead,size_t*available
){
	int r=0;
	if(unlikely(!destination||!available))RET(EINVAL);
	*available=0;
	if(overhead>=UNIX_BUFFER_SIZE)return 0;
	spinlock_lock(&destination->lock);
	if(destination->closed||destination->read_shutdown)r=EPIPE;
	else if(destination->queued_bytes<=UNIX_BUFFER_SIZE-overhead)
		*available=UNIX_BUFFER_SIZE-overhead-destination->queued_bytes;
	spinlock_unlock(&destination->lock);
	if(r)return SETERR(r);
	return 0;
}

static unix_endpoint*unix_send_target(
	unix_endpoint*source,const socket_message*message,int*error
){
	unix_endpoint*destination=NULL,*filter=NULL;
	unix_name name;
	int r=0;
	if(source->type==SOCK_STREAM||source->type==SOCK_SEQPACKET){
		if(message->has_name){
			r=EISCONN;
			goto done;
		}
		if(!(destination=unix_peer_get(source))){
			spinlock_lock(&source->lock);
			r=source->peer_write_closed?EPIPE:ENOTCONN;
			spinlock_unlock(&source->lock);
		}
		goto done;
	}
	if(message->has_name){
		if((r=unix_address_parse(&message->name,false,&name))!=0)goto done;
		destination=unix_registry_lookup(&name,&r);
	}else if(!(destination=unix_peer_get(source)))r=EDESTADDRREQ;
	if(!destination)goto done;
	if(destination->type!=SOCK_DGRAM){
		r=EPROTOTYPE;
		goto fail;
	}
	/* A connected datagram receiver only accepts its selected peer. */
	filter=unix_peer_get(destination);
	if(filter&&filter!=source){
		r=ECONNREFUSED;
		goto fail;
	}
	done:
	if(filter)unix_endpoint_put(filter);
	if(error)*error=r;
	if(r)SETERR(r);
	return destination;
	fail:
	if(filter)unix_endpoint_put(filter);
	filter=NULL;
	unix_endpoint_put(destination);
	destination=NULL;
	goto done;
}

int unix_sendmsg(
	socket*sock,socket_message*message,size_t*sent
){
	unix_endpoint*source=sock?sock->private:NULL,*destination=NULL;
	unix_packet*packet=NULL;
	file**files=NULL;
	uid_t rights_owner = unix_current_credentials().uid;
	size_t file_count=0,done=0,chunk=0,available=0,overhead=0;
	uint32_t unsupported_flags;
	uint64_t timeout,deadline=0;
	int r=0;
	bool nonblock;
	if(sent)*sent=0;
	if(unlikely(!source||!message))RET(EINVAL);
	unsupported_flags=message->flags&~(
		MSG_DONTWAIT|MSG_NOSIGNAL|MSG_EOR
	);
	if(unlikely(unsupported_flags))RET(EOPNOTSUPP);
	spinlock_lock(&source->lock);
	if(source->closed||source->write_shutdown)r=EPIPE;
	spinlock_unlock(&source->lock);
	if(r)goto done;
	if((r=unix_control_import(message,&files,&file_count))!=0)goto done;
	destination=unix_send_target(source,message,&r);
	if(r)goto done;
	if(source->type==SOCK_DGRAM){
		r=security_unix_may_send(sock,destination);
		if(r)goto done;
	}
	nonblock=has_bit(message->flags,MSG_DONTWAIT);
	timeout=socket_send_timeout_ms(sock);
	if(timeout){
		uint64_t now=timer_read_milliseconds();
		deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	}
	if(source->type==SOCK_STREAM){
		/* Stream ancillary data must accompany data, as on Linux. */
		if(!message->length)goto done;
		while(done<message->length){
			r=unix_packet_charge(
				files,file_count,0,&overhead
			);
			if(r)goto done;
			if(overhead>=UNIX_BUFFER_SIZE){
				r=EMSGSIZE;
				goto done;
			}
			r=unix_stream_capacity(
				destination,overhead,&available
			);
			if(r)goto done;
			if(!available&&nonblock){
				r=EAGAIN;
				goto done;
			}
			chunk=available?MIN(
				MIN(message->length-done,(size_t)UNIX_STREAM_CHUNK),available
			):1;
			packet = unix_packet_new(source, message, done, chunk,
						 files, file_count, rights_owner);
			if(unlikely(!packet)){
				r=errno?:ENOMEM;
				goto done;
			}
			files=NULL;
			file_count=0;
			if((r=unix_enqueue(destination,packet,nonblock,deadline))!=0)goto done;
			packet=NULL;
			done+=chunk;
		}
	}else{
		if(unlikely(message->length>UNIX_BUFFER_SIZE)){
			r=EMSGSIZE;
			goto done;
		}
		packet = unix_packet_new(source, message, 0, message->length,
					 files, file_count, rights_owner);
		if(unlikely(!packet)){
			r=errno?:ENOMEM;
			goto done;
		}
		files=NULL;
		file_count=0;
		if((r=unix_enqueue(destination,packet,nonblock,deadline))!=0)goto done;
		packet=NULL;
		done=message->length;
	}
	done:
	if(packet)unix_packet_free(packet);
	unix_file_array_free(files, file_count, rights_owner);
	if(destination)unix_endpoint_put(destination);
	if(sent)*sent=done;
	if(done)return 0;
	if(r==EPIPE&&!has_bit(message->flags,MSG_NOSIGNAL))
		signal_raise(SIGPIPE,SI_KERNEL,0);
	if(r)return SETERR(r);
	return 0;
}

static int unix_recv_packet(
	unix_endpoint*endpoint,socket_message*message,size_t*received,
	uint64_t deadline
){
	unix_packet*packet;
	list*l;
	size_t take,reported;
	int r=0;
	bool peek=has_bit(message->flags,MSG_PEEK);
	bool free_packet=false;
	if(received)*received=0;
	if(unlikely((r=mutex_lock_handoff(&endpoint->receive_lock))!=0))return r;
	spinlock_lock(&endpoint->lock);
	while(!(l=endpoint->receive.head)){
		if(
			endpoint->read_shutdown||endpoint->closed||
			(endpoint->type==SOCK_SEQPACKET&&endpoint->peer_write_closed)
		)
			goto empty;
		if(has_bit(message->flags,MSG_DONTWAIT)){
			r=EAGAIN;
			goto empty;
		}
		if((r=unix_receive_wait(endpoint,deadline)))return SETERR(r);
	}
	container_val(found,l,unix_packet,node);
	packet=found;
	take=MIN(message->length,packet->length-packet->offset);
	if(take<packet->length-packet->offset)message->result_flags|=MSG_TRUNC;
	if(endpoint->type==SOCK_SEQPACKET)message->result_flags|=MSG_EOR;
	if(message->has_name)message->name=packet->source;
	spinlock_unlock(&endpoint->lock);
	if((r=unix_control_check(packet))!=0)goto unlocked;
	if(take){
		r=socket_message_write(message,0,packet->data+packet->offset,take);
		if(unlikely(r)){
			r=EFAULT;
			goto unlocked;
		}
	}
	if((r=unix_control_emit(endpoint,message,packet))!=0)goto unlocked;
	reported=has_bit(message->flags,MSG_TRUNC)?
		packet->length-packet->offset:take;
	if(!peek){
		spinlock_lock(&endpoint->lock);
		list_queue_remove(&endpoint->receive,&packet->node);
		if(endpoint->queued_bytes>=packet->charge)
			endpoint->queued_bytes-=packet->charge;
		else endpoint->queued_bytes=0;
		wait_queue_wake(&endpoint->write_wait);
		spinlock_unlock(&endpoint->lock);
		free_packet=true;
	}
	if(received)*received=reported;
	mutex_unlock(&endpoint->receive_lock);
	if(free_packet)unix_packet_free(packet);
	return 0;
	empty:
	spinlock_unlock(&endpoint->lock);
	unlocked:
	mutex_unlock(&endpoint->receive_lock);
	if(r)return SETERR(r);
	return 0;
}

static int unix_recv_stream(
	unix_endpoint*endpoint,socket_message*message,size_t*received,
	uint64_t deadline
){
	unix_packet*packet;
	list*l;
	size_t done=0,take;
	int r=0;
	bool peek=has_bit(message->flags,MSG_PEEK);
	bool waitall=has_bit(message->flags,MSG_WAITALL);
	struct ucred credentials={0};
	if(received)*received=0;
	if(!message->length)return 0;
	if(unlikely((r=mutex_lock_handoff(&endpoint->receive_lock))!=0))return r;
	while(done<message->length){
		spinlock_lock(&endpoint->lock);
		while(!(l=endpoint->receive.head)){
			if(
				endpoint->read_shutdown||endpoint->closed||endpoint->peer_write_closed
			)goto eof;
			if(done&&!waitall)goto eof;
			if(has_bit(message->flags,MSG_DONTWAIT)){
				r=EAGAIN;
				goto eof;
			}
			if((r=unix_receive_wait(endpoint,deadline)))goto out_unlocked;
		}
		container_val(found,l,unix_packet,node);
		packet=found;
		/* One recvmsg reports one sender and one set of passed files. */
		bool passcred=__atomic_load_n(&endpoint->passcred,__ATOMIC_ACQUIRE);
		if(done&&((passcred&&(credentials.pid!=packet->credentials.pid||
			credentials.uid!=packet->credentials.uid||credentials.gid!=packet->credentials.gid))||
			(!packet->control_consumed&&packet->file_count)))goto eof;
		if(!done)credentials=packet->credentials;
		take=MIN(message->length-done,packet->length-packet->offset);
		if(done==0&&message->has_name)message->name=packet->source;
		spinlock_unlock(&endpoint->lock);
		if(done==0&&(r=unix_control_check(packet))!=0)break;
		if(take){
			r=socket_message_write(message,done,packet->data+packet->offset,take);
			if(unlikely(r)){
				r=EFAULT;
				break;
			}
		}
		if(done==0&&(r=unix_control_emit(endpoint,message,packet))!=0)break;
		done+=take;
		if(peek)break;
		spinlock_lock(&endpoint->lock);
		packet->offset+=take;
		size_t released=take;
		if(packet->offset==packet->length&&packet->charge>=packet->length)
			released+=packet->charge-packet->length;
		if(endpoint->queued_bytes>=released)endpoint->queued_bytes-=released;
		else endpoint->queued_bytes=0;
		if(packet->offset==packet->length){
			list_queue_remove(&endpoint->receive,&packet->node);
		}else if(!packet->control_consumed)packet->control_consumed=true;
		wait_queue_wake(&endpoint->write_wait);
		spinlock_unlock(&endpoint->lock);
		if(packet->offset==packet->length){
			mutex_unlock(&endpoint->receive_lock);
			unix_packet_free(packet);
			if((r=mutex_lock_handoff(&endpoint->receive_lock)))goto out_unlocked;
		}
		if(!waitall){
			spinlock_lock(&endpoint->lock);
			if(!endpoint->receive.head){
				spinlock_unlock(&endpoint->lock);
				break;
			}
			spinlock_unlock(&endpoint->lock);
		}
	}
	goto out;
	eof:
	spinlock_unlock(&endpoint->lock);
	out:
	mutex_unlock(&endpoint->receive_lock);
	out_unlocked:
	if(received)*received=done;
	if(done)return 0;
	if(r)return SETERR(r);
	return 0;
}

int unix_recvmsg(
	socket*sock,socket_message*message,size_t*received
){
	unix_endpoint*endpoint=sock?sock->private:NULL;
	uint32_t unsupported_flags;
	uint64_t timeout,deadline=0;
	if(received)*received=0;
	if(unlikely(!endpoint||!message))RET(EINVAL);
	unsupported_flags=message->flags&~(
		MSG_DONTWAIT|MSG_PEEK|MSG_TRUNC|MSG_WAITALL|MSG_CMSG_CLOEXEC
	);
	if(unlikely(unsupported_flags))RET(EOPNOTSUPP);
	timeout=socket_receive_timeout_ms(sock);
	if(timeout){
		uint64_t now=timer_read_milliseconds();
		deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	}
	if(endpoint->type==SOCK_STREAM)
		return unix_recv_stream(endpoint,message,received,deadline);
	return unix_recv_packet(endpoint,message,received,deadline);
}

uint32_t unix_poll(socket*sock,poll_table*table){
	unix_endpoint*endpoint=sock?sock->private:NULL,*peer=NULL;
	uint32_t mask=0;
	bool active,closed,connecting,listening,type_connection,type_dgram;
	bool read_shutdown,write_shutdown,peer_write_closed;
	size_t writable_charge;
	if(unlikely(!endpoint))return POLLNVAL;
	poll_wait_key(
		sock->file,&endpoint->read_wait,table,
		POLLIN|POLLRDNORM|POLLRDHUP|POLLHUP
	);
	poll_wait_key(
		sock->file,&endpoint->accept_wait,table,
		POLLIN|POLLRDNORM|POLLHUP
	);
	poll_wait_key(
		sock->file,&endpoint->write_wait,table,
		POLLOUT|POLLWRNORM|POLLERR|POLLHUP
	);
	/* Before the flags: a peer that is gone by now has set them. */
	peer=unix_peer_get(endpoint);
	spinlock_lock(&endpoint->lock);
	listening=endpoint->listening;
	type_dgram=endpoint->type==SOCK_DGRAM;
	type_connection=endpoint->type==SOCK_STREAM||
		endpoint->type==SOCK_SEQPACKET;
	connecting=endpoint->connecting;
	closed=endpoint->closed;
	read_shutdown=endpoint->read_shutdown;
	write_shutdown=endpoint->write_shutdown;
	peer_write_closed=endpoint->peer_write_closed;
	if((listening&&endpoint->pending.head)||(!listening&&endpoint->receive.head)||read_shutdown||peer_write_closed)
		mask|=POLLIN|POLLRDNORM;
	if(read_shutdown||peer_write_closed)mask|=POLLRDHUP;
	if(write_shutdown)mask|=POLLOUT|POLLWRNORM;
	if(read_shutdown&&write_shutdown)mask|=POLLHUP;
	if(endpoint->peer_closed)mask|=POLLOUT|POLLWRNORM|POLLHUP;
	if(closed)mask|=POLLHUP;
	active=!closed&&!write_shutdown&&!listening;
	spinlock_unlock(&endpoint->lock);
	if(!active&&peer)unix_endpoint_put(peer),peer=NULL;
	if(type_dgram&&active&&!peer)mask|=POLLOUT|POLLWRNORM;
	if(type_connection&&active&&!connecting&&!peer)
		mask|=POLLOUT|POLLWRNORM|POLLHUP;
	if(peer){
		poll_wait_ref_key(
			&peer->write_wait,table,peer,
			unix_poll_owner_get,unix_poll_owner_put,false,
			POLLOUT|POLLWRNORM|POLLERR|POLLHUP
		);
		writable_charge=sizeof(unix_packet)+(type_dgram?0:1);
		spinlock_lock(&peer->lock);
		if(
			!peer->closed&&!peer->read_shutdown&&
			peer->queued_bytes<=UNIX_BUFFER_SIZE-writable_charge
		)
			mask|=POLLOUT|POLLWRNORM;
		else if(peer->closed||peer->read_shutdown){
			mask|=POLLOUT|POLLWRNORM;
			if(peer->read_shutdown&&peer_write_closed)mask|=POLLHUP;
		}
		spinlock_unlock(&peer->lock);
		unix_endpoint_put(peer);
	}
	return mask;
}
