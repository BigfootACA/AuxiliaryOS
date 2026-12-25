/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Local AF_VSOCK endpoint compatibility layer.
 */

#define TAG "vsock"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<linux/sockios.h>
#include<list.h>
#include<sys/socket.h>
#include<sys/un.h>
#include<vm_sockets.h>
#include<kernel/core/atomic.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/task/handoff.h>
#include<kernel/core/sections.h>
#include<kernel/net/socket.h>
#include<kernel/net/vsock.h>
#include<kernel/net/unix.h>
#include<kernel/task/poll.h>
#include<kernel/task/signal.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>

#define VSOCK_LOCAL_NAME_OFFSET 1U
#define VSOCK_LOCAL_NAME_SIZE (VSOCK_LOCAL_NAME_OFFSET+sizeof(uint32_t)+sizeof(uint32_t))
#define VSOCK_ACCEPT_POLL_MS 10U
#define VSOCK_DEFAULT_CONNECT_TIMEOUT_MS 2000U
#define VSOCK_DEFAULT_BUFFER_SIZE (256U*1024U)
#define VSOCK_DEFAULT_BUFFER_MIN_SIZE 128U
#define VSOCK_DEFAULT_BUFFER_MAX_SIZE (256U*1024U)
#define VSOCK_MAX_PORT_RETRIES 24U
#define VSOCK_TIMER_BATCH 64U
#define VSOCK_TIMER_IDLE_MS 1000U

typedef struct vsock_host_packet vsock_host_packet;
typedef struct vsock_socket_state vsock_socket_state;

struct vsock_transport_endpoint{
	atomic_t refs;
	spinlock lock;
	mutex send_lock;
	mutex receive_lock;
	wait_queue read_wait;
	wait_queue write_wait;
	wait_queue accept_wait;
	list_queue receive;
	list_queue pending;
	list pending_node;
	vsock_transport_endpoint*next;
	socket*sock;
	sockaddr_vm local;
	sockaddr_vm peer;
	const vsock_transport_ops*ops;
	void*private;
	size_t queued_bytes;
	uint32_t forward_count;
	uint32_t tx_count;
	uint32_t peer_fwd_count;
	uint32_t peer_buf_alloc;
	uint32_t receive_limit;
	uint64_t tx_completion_generation;
	uint64_t accepted_connect_timeout_ms;
	uint64_t accepted_buffer_min_size;
	uint64_t accepted_buffer_max_size;
	uint64_t connect_deadline;
	int error;
	bool connected;
	bool read_shutdown;
	bool write_shutdown;
	bool local_write_shutdown;
	bool peer_receive_shutdown;
	bool peer_send_shutdown;
	bool closed;
	bool listener;
	bool pending_accept;
	unsigned backlog;
	uint16_t type;
};

struct vsock_socket_state{
	vsock_socket_state*next;
	socket*sock;
	sockaddr_vm local;
	uint64_t connect_timeout_ms;
	uint64_t buffer_size;
	uint64_t buffer_min_size;
	uint64_t buffer_max_size;
	bool bound;
};

struct vsock_host_packet{
	list node;
	size_t offset;
	size_t length;
	uint32_t flags;
	uint8_t data[];
};

static spinlock vsock_transport_lock=spinlock_initiator;
static spinlock vsock_socket_lock=spinlock_initiator;
static wait_queue vsock_timer_wait=wait_queue_initiator("vsock-timer");
static vsock_transport_endpoint*vsock_transport_endpoints;
static vsock_socket_state*vsock_socket_states;
static const vsock_transport_ops*vsock_transport;
static uint64_t vsock_transport_generation;
static task*vsock_timer_task;
static atomic32 vsock_next_port=ATOMIC32_VALUE(UINT16_MAX+1U);

static int vsock_from_unix_address(
	const socket_address*address,sockaddr_vm*out
);
static int vsock_bind(socket*sock,const socket_address*address);

static int vsock_host_listener_request(
	vsock_transport_endpoint*listener,uint64_t src_cid,uint32_t src_port,
	uint16_t type,uint32_t buf_alloc,uint32_t fwd_count
);
static void vsock_host_wake(vsock_transport_endpoint*endpoint);

/* endpoint->lock is held by the caller. */
static void vsock_transport_set_error_locked(
	vsock_transport_endpoint*endpoint,int error
){
	if(unlikely(!endpoint))return;
	endpoint->error=error;
	if(!endpoint->sock)return;
	spinlock_lock(&endpoint->sock->lock);
	endpoint->sock->error=error;
	spinlock_unlock(&endpoint->sock->lock);
}

/* endpoint->lock is held; socket SO_ERROR and I/O consume one shared error. */
static int vsock_transport_take_error_locked(
	vsock_transport_endpoint*endpoint
){
	socket*sock=endpoint?endpoint->sock:NULL;
	int error=endpoint?endpoint->error:0;
	if(!error)return 0;
	if(sock){
		spinlock_lock(&sock->lock);
		if(!sock->error)error=0;
		else sock->error=0;
		spinlock_unlock(&sock->lock);
	}
	endpoint->error=0;
	return error;
}

/* endpoint->lock is held; drop a stale endpoint copy after SO_ERROR. */
static bool vsock_transport_error_pending_locked(
	vsock_transport_endpoint*endpoint
){
	socket*sock=endpoint?endpoint->sock:NULL;
	bool pending=endpoint&&endpoint->error;
	if(!pending||!sock)return pending;
	spinlock_lock(&sock->lock);
	pending=sock->error!=0;
	spinlock_unlock(&sock->lock);
	if(!pending)endpoint->error=0;
	return pending;
}

static vsock_transport_endpoint*vsock_transport_endpoint_get(
	vsock_transport_endpoint*endpoint
){
	if(endpoint)atomic_inc(&endpoint->refs);
	return endpoint;
}

static void vsock_transport_endpoint_put(vsock_transport_endpoint*endpoint);

static vsock_transport_endpoint*vsock_transport_socket_get(socket*sock){
	vsock_transport_endpoint*endpoint;
	if(!sock)return NULL;
	spinlock_lock(&vsock_transport_lock);
	for(endpoint=vsock_transport_endpoints;endpoint;endpoint=endpoint->next)
		if(endpoint->sock==sock){
			vsock_transport_endpoint_get(endpoint);
			break;
		}
	spinlock_unlock(&vsock_transport_lock);
	return endpoint;
}

static int vsock_socket_state_add(socket*sock){
	vsock_socket_state*state;
	if(unlikely(!sock))RET(EINVAL);
	if(unlikely(!(state=zalloc(sizeof(*state)))))RET(ENOMEM);
	state->sock=sock;
	state->local.svm_family=AF_VSOCK;
	state->local.svm_cid=VMADDR_CID_ANY;
	state->local.svm_port=VMADDR_PORT_ANY;
	state->connect_timeout_ms=VSOCK_DEFAULT_CONNECT_TIMEOUT_MS;
	state->buffer_size=VSOCK_DEFAULT_BUFFER_SIZE;
	state->buffer_min_size=VSOCK_DEFAULT_BUFFER_MIN_SIZE;
	state->buffer_max_size=VSOCK_DEFAULT_BUFFER_MAX_SIZE;
	spinlock_lock(&vsock_socket_lock);
	state->next=vsock_socket_states;
	vsock_socket_states=state;
	spinlock_unlock(&vsock_socket_lock);
	return 0;
}

static int vsock_socket_bound_set(socket*sock,uint32_t cid,uint32_t port){
	vsock_socket_state*state;
	spinlock_lock(&vsock_socket_lock);
	for(state=vsock_socket_states;state&&state->sock!=sock;state=state->next);
	if(state){
		state->local.svm_family=AF_VSOCK;
		state->local.svm_cid=cid;
		state->local.svm_port=port;
		state->local.svm_flags=0;
		state->bound=true;
	}
	spinlock_unlock(&vsock_socket_lock);
	return state?0:SETERR(EINVAL);
}

static bool vsock_socket_bound_get(socket*sock,sockaddr_vm*out){
	vsock_socket_state*state;
	bool bound=false;
	if(unlikely(!sock||!out))return false;
	spinlock_lock(&vsock_socket_lock);
	for(state=vsock_socket_states;state&&state->sock!=sock;state=state->next);
	if(state&&state->bound){
		*out=state->local;
		bound=true;
	}
	spinlock_unlock(&vsock_socket_lock);
	return bound;
}

static void vsock_socket_state_remove(socket*sock){
	vsock_socket_state**at,*state=NULL;
	if(!sock)return;
	spinlock_lock(&vsock_socket_lock);
	for(at=&vsock_socket_states;*at&&(*at)->sock!=sock;at=&(*at)->next);
	if(*at){
		state=*at;
		*at=state->next;
		state->next=NULL;
	}
	spinlock_unlock(&vsock_socket_lock);
	free(state);
}

static uint64_t vsock_socket_connect_timeout(socket*sock){
	vsock_socket_state*state;
	uint64_t timeout=VSOCK_DEFAULT_CONNECT_TIMEOUT_MS;
	spinlock_lock(&vsock_socket_lock);
	for(state=vsock_socket_states;state&&state->sock!=sock;state=state->next);
	if(state)timeout=state->connect_timeout_ms;
	spinlock_unlock(&vsock_socket_lock);
	return timeout;
}

static int vsock_socket_set_connect_timeout(socket*sock,uint64_t timeout){
	vsock_socket_state*state;
	spinlock_lock(&vsock_socket_lock);
	for(state=vsock_socket_states;state&&state->sock!=sock;state=state->next);
	if(state)state->connect_timeout_ms=timeout;
	spinlock_unlock(&vsock_socket_lock);
	return state?0:SETERR(EINVAL);
}

static int vsock_socket_buffer_get(socket*sock,int option,uint64_t*out){
	vsock_socket_state*state;
	if(unlikely(!sock||!out))RET(EINVAL);
	spinlock_lock(&vsock_socket_lock);
	for(state=vsock_socket_states;state&&state->sock!=sock;state=state->next);
	if(state)switch(option){
		case SO_VM_SOCKETS_BUFFER_SIZE:*out=state->buffer_size;break;
		case SO_VM_SOCKETS_BUFFER_MIN_SIZE:*out=state->buffer_min_size;break;
		case SO_VM_SOCKETS_BUFFER_MAX_SIZE:*out=state->buffer_max_size;break;
		default:state=NULL;break;
	}
	spinlock_unlock(&vsock_socket_lock);
	return state?0:SETERR(EINVAL);
}

static int vsock_socket_buffer_set(socket*sock,int option,uint64_t value){
	vsock_transport_endpoint*endpoint=vsock_transport_socket_get(sock);
	const vsock_transport_ops*ops=NULL;
	vsock_socket_state*state;
	uint32_t forward_count=0;
	uint64_t before;
	bool notify=false;
	int r=0;
	if(unlikely(!sock))RET(EINVAL);
	if(endpoint)spinlock_lock(&endpoint->lock);
	spinlock_lock(&vsock_socket_lock);
	for(state=vsock_socket_states;state&&state->sock!=sock;state=state->next);
	if(!state){
		r=EINVAL;
		goto done;
	}
	before=state->buffer_size;
	switch(option){
		case SO_VM_SOCKETS_BUFFER_SIZE:state->buffer_size=value;break;
		case SO_VM_SOCKETS_BUFFER_MIN_SIZE:state->buffer_min_size=value;break;
		case SO_VM_SOCKETS_BUFFER_MAX_SIZE:state->buffer_max_size=value;break;
		default:
			r=EINVAL;
			goto done;
	}
	if(state->buffer_size<state->buffer_min_size)
		state->buffer_size=state->buffer_min_size;
	if(state->buffer_size>state->buffer_max_size)
		state->buffer_size=state->buffer_max_size;
	if(
		endpoint&&!endpoint->listener&&state->buffer_size>UINT32_MAX
	)state->buffer_size=UINT32_MAX;
	if(endpoint){
		endpoint->receive_limit=(uint32_t)MIN(
			state->buffer_size,(uint64_t)UINT32_MAX
		);
		if(before!=state->buffer_size&&!endpoint->closed&&!endpoint->listener){
			ops=endpoint->ops;
			forward_count=endpoint->forward_count;
			notify=true;
		}
	}
	done:
	spinlock_unlock(&vsock_socket_lock);
	if(endpoint)spinlock_unlock(&endpoint->lock);
	if(notify&&ops&&ops->credit)(void)ops->credit(endpoint,forward_count);
	vsock_transport_endpoint_put(endpoint);
	return r?SETERR(r):0;
}

static int vsock_socket_state_snapshot(
	socket*sock,uint64_t*connect_timeout,uint64_t*buffer_size,
	uint64_t*buffer_min_size,uint64_t*buffer_max_size
){
	vsock_socket_state*state;
	if(unlikely(
		!sock||!connect_timeout||!buffer_size||!buffer_min_size||
		!buffer_max_size
	))RET(EINVAL);
	spinlock_lock(&vsock_socket_lock);
	for(state=vsock_socket_states;state&&state->sock!=sock;state=state->next);
	if(state){
		*connect_timeout=state->connect_timeout_ms;
		*buffer_size=state->buffer_size;
		*buffer_min_size=state->buffer_min_size;
		*buffer_max_size=state->buffer_max_size;
	}
	spinlock_unlock(&vsock_socket_lock);
	return state?0:SETERR(EINVAL);
}

static int vsock_socket_state_apply(
	socket*sock,uint64_t connect_timeout,uint64_t buffer_size,
	uint64_t buffer_min_size,uint64_t buffer_max_size
){
	vsock_socket_state*state;
	if(unlikely(!sock))RET(EINVAL);
	spinlock_lock(&vsock_socket_lock);
	for(state=vsock_socket_states;state&&state->sock!=sock;state=state->next);
	if(state){
		state->connect_timeout_ms=connect_timeout;
		state->buffer_size=buffer_size;
		state->buffer_min_size=buffer_min_size;
		state->buffer_max_size=buffer_max_size;
	}
	spinlock_unlock(&vsock_socket_lock);
	return state?0:SETERR(EINVAL);
}

static uint32_t vsock_socket_receive_limit(socket*sock){
	uint64_t size=VSOCK_DEFAULT_BUFFER_SIZE;
	(void)vsock_socket_buffer_get(sock,SO_VM_SOCKETS_BUFFER_SIZE,&size);
	return (uint32_t)MIN(size,(uint64_t)UINT32_MAX);
}

static bool vsock_transport_socket_present(socket*sock){
	vsock_transport_endpoint*endpoint=vsock_transport_socket_get(sock);
	if(!endpoint)return false;
	vsock_transport_endpoint_put(endpoint);
	return true;
}

static void vsock_host_packet_free(vsock_host_packet*packet){
	if(packet)free(packet);
}

static void vsock_transport_endpoint_put(vsock_transport_endpoint*endpoint){
	list*node;
	if(!endpoint||!atomic_dec_and_test(&endpoint->refs))return;
	while((node=list_queue_pop(&endpoint->receive))){
		container_val(packet,node,vsock_host_packet,node);
		vsock_host_packet_free(packet);
	}
	free(endpoint);
}

static void vsock_transport_endpoint_remove(vsock_transport_endpoint*endpoint){
	vsock_transport_endpoint**at;
	bool removed=false;
	if(!endpoint)return;
	spinlock_lock(&vsock_transport_lock);
	for(at=&vsock_transport_endpoints;*at&&*at!=endpoint;at=&(*at)->next);
	if(*at){
		*at=endpoint->next;
		endpoint->next=NULL;
		removed=true;
	}
	spinlock_unlock(&vsock_transport_lock);
	if(removed)vsock_transport_endpoint_put(endpoint);
}

static bool vsock_transport_endpoint_detach_closed(
	vsock_transport_endpoint*endpoint,socket*sock
){
	vsock_transport_endpoint**at;
	bool detached=false,removed=false;
	if(unlikely(!endpoint||!sock))return false;
	spinlock_lock(&vsock_transport_lock);
	spinlock_lock(&endpoint->lock);
	if(endpoint->sock==sock&&endpoint->closed){
		endpoint->sock=NULL;
		detached=true;
		for(at=&vsock_transport_endpoints;*at&&*at!=endpoint;at=&(*at)->next);
		if(*at){
			*at=endpoint->next;
			endpoint->next=NULL;
			removed=true;
		}
	}
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&vsock_transport_lock);
	if(removed)vsock_transport_endpoint_put(endpoint); /* registry ownership */
	if(detached)vsock_transport_endpoint_put(endpoint); /* socket ownership */
	return detached;
}

static vsock_transport_endpoint*vsock_transport_lookup(
	uint64_t src_cid,uint32_t src_port,uint64_t dst_cid,uint32_t dst_port
){
	vsock_transport_endpoint*endpoint;
	spinlock_lock(&vsock_transport_lock);
	for(endpoint=vsock_transport_endpoints;endpoint;endpoint=endpoint->next){
		spinlock_lock(&endpoint->lock);
		if(
			!endpoint->closed&&!endpoint->listener&&
			endpoint->local.svm_cid==dst_cid&&
			endpoint->local.svm_port==dst_port&&
			endpoint->peer.svm_cid==src_cid&&endpoint->peer.svm_port==src_port
		){
			vsock_transport_endpoint_get(endpoint);
			spinlock_unlock(&endpoint->lock);
			spinlock_unlock(&vsock_transport_lock);
			return endpoint;
		}
		spinlock_unlock(&endpoint->lock);
	}
	spinlock_unlock(&vsock_transport_lock);
	return NULL;
}

static vsock_transport_endpoint*vsock_transport_listener_lookup(
	uint64_t dst_cid,uint32_t dst_port
){
	vsock_transport_endpoint*endpoint;
	spinlock_lock(&vsock_transport_lock);
	for(endpoint=vsock_transport_endpoints;endpoint;endpoint=endpoint->next){
		spinlock_lock(&endpoint->lock);
		if(vsock_transport&&endpoint->ops==vsock_transport&&
			!endpoint->closed&&endpoint->listener&&
			endpoint->local.svm_cid==dst_cid&&
			endpoint->local.svm_port==dst_port){
			vsock_transport_endpoint_get(endpoint);
			spinlock_unlock(&endpoint->lock);
			spinlock_unlock(&vsock_transport_lock);
			return endpoint;
		}
		spinlock_unlock(&endpoint->lock);
	}
	spinlock_unlock(&vsock_transport_lock);
	return NULL;
}

#ifdef CONFIG_SELFTEST
static unsigned vsock_test_tx_completions;

unsigned vsock_test_tx_complete_count(void){
	return __atomic_load_n(&vsock_test_tx_completions,__ATOMIC_ACQUIRE);
}

void vsock_test_transport_locked(void(*fn)(void*arg),void*arg){
	spinlock_lock(&vsock_transport_lock);
	fn(arg);
	spinlock_unlock(&vsock_transport_lock);
}
#endif

void vsock_transport_tx_complete(const vsock_transport_ops*ops){
	vsock_transport_endpoint*endpoint;
	if(unlikely(!ops))return;
	spinlock_lock(&vsock_transport_lock);
	for(endpoint=vsock_transport_endpoints;endpoint;endpoint=endpoint->next){
		spinlock_lock(&endpoint->lock);
		if(
			endpoint->ops==ops&&!endpoint->closed&&!endpoint->listener
		){
			endpoint->tx_completion_generation++;
			wait_queue_wake_all(&endpoint->write_wait);
		}
		spinlock_unlock(&endpoint->lock);
	}
	spinlock_unlock(&vsock_transport_lock);
#ifdef CONFIG_SELFTEST
	__atomic_add_fetch(&vsock_test_tx_completions,1U,__ATOMIC_RELEASE);
#endif
}

int vsock_transport_register(const vsock_transport_ops*ops){
	vsock_transport_endpoint*endpoint;
	uint32_t local_cid;
	if(unlikely(
		!ops||!ops->name||!*ops->name||!ops->get_local_cid||
		!ops->connect||!ops->send||
		!ops->shutdown||(!ops->reserve!=!ops->release)
	))RET(EINVAL);
	spinlock_lock(&vsock_transport_lock);
	if(vsock_transport){
		spinlock_unlock(&vsock_transport_lock);
		RET(EBUSY);
	}
	local_cid=ops->get_local_cid();
	vsock_transport=ops;
	vsock_transport_generation++;
	for(endpoint=vsock_transport_endpoints;endpoint;endpoint=endpoint->next){
		spinlock_lock(&endpoint->lock);
		if(endpoint->listener&&!endpoint->closed){
			endpoint->local.svm_cid=local_cid;
			endpoint->ops=ops;
		}
		spinlock_unlock(&endpoint->lock);
	}
	spinlock_unlock(&vsock_transport_lock);
	vsock_ipcbus_notify();
	return 0;
}

int vsock_transport_unregister(const vsock_transport_ops*ops){
	list_queue dropped=(list_queue)list_queue_initiator;
	vsock_transport_endpoint*endpoint;
	list*node,*next;
	if(unlikely(!ops))RET(EINVAL);
	spinlock_lock(&vsock_transport_lock);
	if(vsock_transport!=ops){
		spinlock_unlock(&vsock_transport_lock);
		RET(ENOENT);
	}
	vsock_transport=NULL;
	vsock_transport_generation++;
	for(endpoint=vsock_transport_endpoints;endpoint;endpoint=endpoint->next){
		spinlock_lock(&endpoint->lock);
		if(endpoint->ops!=ops){
			spinlock_unlock(&endpoint->lock);
			continue;
		}
		if(endpoint->listener)endpoint->ops=NULL;
		else{
			endpoint->closed=true;
			endpoint->connect_deadline=0;
			if(!vsock_transport_error_pending_locked(endpoint))
				vsock_transport_set_error_locked(endpoint,ECONNRESET);
		}
		vsock_host_wake(endpoint);
		spinlock_unlock(&endpoint->lock);
	}
	for(endpoint=vsock_transport_endpoints;endpoint;endpoint=endpoint->next){
		if(!endpoint->listener)continue;
		spinlock_lock(&endpoint->lock);
		for(node=endpoint->pending.head;node;node=next){
			next=node->next;
			container_val(child,node,vsock_transport_endpoint,pending_node);
			if(child->ops!=ops||!child->closed)continue;
			list_queue_remove(&endpoint->pending,node);
			child->pending_accept=false;
			list_queue_push(&dropped,node);
		}
		spinlock_unlock(&endpoint->lock);
	}
	spinlock_unlock(&vsock_transport_lock);
	vsock_ipcbus_notify();
	while((node=list_queue_pop(&dropped))){
		container_val(child,node,vsock_transport_endpoint,pending_node);
		vsock_transport_endpoint_remove(child);
		vsock_transport_endpoint_put(child);
	}
	return 0;
}

int vsock_transport_reset(const vsock_transport_ops*ops,int error){
	list_queue dropped=(list_queue)list_queue_initiator;
	vsock_transport_endpoint*endpoint;
	list*node,*next;
	uint32_t local_cid;
	if(unlikely(!ops||error<=0))RET(EINVAL);
	spinlock_lock(&vsock_transport_lock);
	if(vsock_transport!=ops){
		spinlock_unlock(&vsock_transport_lock);
		RET(ENOENT);
	}
	local_cid=ops->get_local_cid();
	for(endpoint=vsock_transport_endpoints;endpoint;endpoint=endpoint->next){
		spinlock_lock(&endpoint->lock);
		if(endpoint->ops==ops&&endpoint->listener&&!endpoint->closed)
			endpoint->local.svm_cid=local_cid;
		else if(endpoint->ops==ops&&!endpoint->closed){
			endpoint->connected=false;
			endpoint->connect_deadline=0;
			endpoint->read_shutdown=true;
			endpoint->write_shutdown=true;
			endpoint->closed=true;
			vsock_transport_set_error_locked(endpoint,error);
			if(endpoint->sock){
				spinlock_lock(&endpoint->sock->lock);
				endpoint->sock->state=SOCKET_UNCONNECTED;
				spinlock_unlock(&endpoint->sock->lock);
			}
			vsock_host_wake(endpoint);
		}
		spinlock_unlock(&endpoint->lock);
	}
	for(endpoint=vsock_transport_endpoints;endpoint;endpoint=endpoint->next){
		if(endpoint->ops!=ops||!endpoint->listener)continue;
		spinlock_lock(&endpoint->lock);
		for(node=endpoint->pending.head;node;node=next){
			next=node->next;
			container_val(child,node,vsock_transport_endpoint,pending_node);
			if(!child->closed)continue;
			list_queue_remove(&endpoint->pending,node);
			child->pending_accept=false;
			list_queue_push(&dropped,node);
		}
		spinlock_unlock(&endpoint->lock);
	}
	spinlock_unlock(&vsock_transport_lock);
	vsock_ipcbus_notify();
	while((node=list_queue_pop(&dropped))){
		container_val(child,node,vsock_transport_endpoint,pending_node);
		vsock_transport_endpoint_remove(child);
		vsock_transport_endpoint_put(child);
	}
	return 0;
}

const sockaddr_vm*vsock_transport_local(const vsock_transport_endpoint*endpoint){
	return endpoint?&endpoint->local:NULL;
}

const sockaddr_vm*vsock_transport_peer(const vsock_transport_endpoint*endpoint){
	return endpoint?&endpoint->peer:NULL;
}

uint16_t vsock_transport_type(const vsock_transport_endpoint*endpoint){
	return endpoint?endpoint->type:0U;
}

uint32_t vsock_transport_buffer_size(vsock_transport_endpoint*endpoint){
	uint32_t size=0;
	if(!endpoint)return 0;
	spinlock_lock(&endpoint->lock);
	size=endpoint->receive_limit;
	spinlock_unlock(&endpoint->lock);
	return size;
}

int vsock_transport_credit_state(
	vsock_transport_endpoint*endpoint,uint32_t*buf_alloc,uint32_t*fwd_count
){
	if(unlikely(!endpoint||!buf_alloc||!fwd_count))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	*buf_alloc=endpoint->receive_limit;
	*fwd_count=endpoint->forward_count;
	spinlock_unlock(&endpoint->lock);
	return 0;
}

void*vsock_transport_private(vsock_transport_endpoint*endpoint){
	return endpoint?endpoint->private:NULL;
}

socket*vsock_transport_socket(vsock_transport_endpoint*endpoint){
	return endpoint?endpoint->sock:NULL;
}

static void vsock_host_wake(vsock_transport_endpoint*endpoint){
	wait_queue_wake_all(&endpoint->read_wait);
	wait_queue_wake_all(&endpoint->write_wait);
	wait_queue_wake_all(&endpoint->accept_wait);
}

static void vsock_host_child_close(vsock_transport_endpoint*child){
	const vsock_transport_ops*ops;
	bool was_closed;
	if(unlikely(!child))return;
	spinlock_lock(&child->lock);
	was_closed=child->closed;
	ops=child->ops;
	child->closed=true;
	child->connect_deadline=0;
	vsock_host_wake(child);
	spinlock_unlock(&child->lock);
	if(!was_closed&&ops&&ops->cancel)(void)ops->cancel(child);
	if(!was_closed&&ops&&ops->close)ops->close(child);
}

static uint32_t vsock_transport_credit_locked(
	const vsock_transport_endpoint*endpoint
){
	uint32_t outstanding;
	if(unlikely(!endpoint))return 0;
	outstanding=endpoint->tx_count-endpoint->peer_fwd_count;
	if(outstanding>=endpoint->peer_buf_alloc)return 0;
	return endpoint->peer_buf_alloc-outstanding;
}

/* endpoint->lock is held by the caller. */
static bool vsock_transport_writable_locked(
	const vsock_transport_endpoint*endpoint
){
	if(unlikely(!endpoint||!endpoint->ops))return false;
	return !endpoint->ops->writable||endpoint->ops->writable();
}

static void vsock_transport_update_credit_locked(
	vsock_transport_endpoint*endpoint,uint32_t buf_alloc,uint32_t fwd_count
){
	uint32_t before,after;
	before=vsock_transport_credit_locked(endpoint);
	endpoint->peer_buf_alloc=buf_alloc;
	endpoint->peer_fwd_count=fwd_count;
	after=vsock_transport_credit_locked(endpoint);
	if(after>before)wait_queue_wake_all(&endpoint->write_wait);
}

static void vsock_host_listener_drop_pending(
	vsock_transport_endpoint*listener
){
	list*node;
	vsock_transport_endpoint*child;
	if(!listener)return;
	for(;;){
		spinlock_lock(&listener->lock);
		node=list_queue_pop(&listener->pending);
		if(node){
			container_val(found,node,vsock_transport_endpoint,pending_node);
			child=found;
			child->pending_accept=false;
		}else child=NULL;
		spinlock_unlock(&listener->lock);
		if(!child)break;
		vsock_host_child_close(child);
		vsock_transport_endpoint_remove(child);
		vsock_transport_endpoint_put(child);
	}
}

/* endpoint->lock is held by the caller. */
static int vsock_transport_set_connected_locked(
	vsock_transport_endpoint*endpoint,int error
){
	if(endpoint->closed)return ECANCELED;
	vsock_transport_set_error_locked(endpoint,error);
	endpoint->connected=!error;
	endpoint->connect_deadline=0;
	if(endpoint->sock){
		spinlock_lock(&endpoint->sock->lock);
		if(!error)endpoint->sock->state=SOCKET_CONNECTED;
		spinlock_unlock(&endpoint->sock->lock);
	}
	vsock_host_wake(endpoint);
	return 0;
}

int vsock_transport_set_connected(
	vsock_transport_endpoint*endpoint,int error
){
	int r;
	if(unlikely(!endpoint))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	r=vsock_transport_set_connected_locked(endpoint,error);
	spinlock_unlock(&endpoint->lock);
	return r?SETERR(r):0;
}

int vsock_transport_set_shutdown(vsock_transport_endpoint*endpoint,int how){
	if(unlikely(!endpoint||how<SHUT_RD||how>SHUT_RDWR))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	if(how==SHUT_RD||how==SHUT_RDWR)endpoint->read_shutdown=true;
	if(how==SHUT_WR||how==SHUT_RDWR){
		endpoint->write_shutdown=true;
		endpoint->local_write_shutdown=true;
	}
	vsock_host_wake(endpoint);
	spinlock_unlock(&endpoint->lock);
	return 0;
}

static void vsock_transport_set_peer_shutdown(
	vsock_transport_endpoint*endpoint,uint32_t flags
){
	const vsock_transport_ops*ops=NULL;
	bool close=false;
	if(unlikely(!endpoint))return;
	spinlock_lock(&endpoint->lock);
	if(flags&VSOCK_TRANSPORT_SHUTDOWN_RCV)endpoint->peer_receive_shutdown=true;
	if(flags&VSOCK_TRANSPORT_SHUTDOWN_SEND)endpoint->peer_send_shutdown=true;
	if(
		endpoint->peer_receive_shutdown&&endpoint->peer_send_shutdown&&
		!endpoint->closed
	){
		endpoint->connected=false;
		endpoint->connect_deadline=0;
		endpoint->closed=true;
		ops=endpoint->ops;
		close=true;
		if(endpoint->sock){
			spinlock_lock(&endpoint->sock->lock);
			endpoint->sock->state=SOCKET_UNCONNECTED;
			spinlock_unlock(&endpoint->sock->lock);
		}
	}
	vsock_host_wake(endpoint);
	spinlock_unlock(&endpoint->lock);
	if(close&&ops&&ops->close)ops->close(endpoint);
}

static void vsock_transport_abort_endpoint(
	vsock_transport_endpoint*endpoint,int error
){
	list_queue dropped=(list_queue)list_queue_initiator;
	list*node;
	if(unlikely(!endpoint))return;
	spinlock_lock(&endpoint->lock);
	endpoint->connected=false;
	endpoint->connect_deadline=0;
	endpoint->read_shutdown=true;
	endpoint->write_shutdown=true;
	endpoint->closed=true;
	vsock_transport_set_error_locked(endpoint,error);
	if(endpoint->sock){
		spinlock_lock(&endpoint->sock->lock);
		endpoint->sock->state=SOCKET_UNCONNECTED;
		spinlock_unlock(&endpoint->sock->lock);
	}
	vsock_host_wake(endpoint);
	spinlock_unlock(&endpoint->lock);
	mutex_lock_uninterruptible(&endpoint->receive_lock);
	spinlock_lock(&endpoint->lock);
	while((node=list_queue_pop(&endpoint->receive)))list_queue_push(&dropped,node);
	endpoint->queued_bytes=0;
	spinlock_unlock(&endpoint->lock);
	mutex_unlock(&endpoint->receive_lock);
	while((node=list_queue_pop(&dropped))){
		container_val(packet,node,vsock_host_packet,node);
		vsock_host_packet_free(packet);
	}
}

static bool vsock_transport_expire_connect(
	vsock_transport_endpoint*endpoint,uint64_t now
){
	const vsock_transport_ops*ops=NULL;
	bool expired=false;
	if(unlikely(!endpoint))return false;
	spinlock_lock(&endpoint->lock);
	if(
		!endpoint->connected&&!endpoint->closed&&endpoint->connect_deadline&&
		endpoint->connect_deadline<=now
	){
		endpoint->connect_deadline=0;
		endpoint->read_shutdown=true;
		endpoint->write_shutdown=true;
		endpoint->closed=true;
		vsock_transport_set_error_locked(endpoint,ETIMEDOUT);
		if(endpoint->sock){
			spinlock_lock(&endpoint->sock->lock);
			endpoint->sock->state=SOCKET_UNCONNECTED;
			spinlock_unlock(&endpoint->sock->lock);
		}
		ops=endpoint->ops;
		vsock_host_wake(endpoint);
		expired=true;
	}
	spinlock_unlock(&endpoint->lock);
	if(expired&&ops&&ops->cancel)(void)ops->cancel(endpoint);
	if(expired&&ops&&ops->close)ops->close(endpoint);
	return expired;
}

static size_t vsock_timer_snapshot(
	vsock_transport_endpoint*items[VSOCK_TIMER_BATCH],uint64_t now
){
	vsock_transport_endpoint*endpoint;
	size_t count=0;
	spinlock_lock(&vsock_transport_lock);
	for(
		endpoint=vsock_transport_endpoints;
		endpoint&&count<VSOCK_TIMER_BATCH;endpoint=endpoint->next
	){
		spinlock_lock(&endpoint->lock);
		if(
			!endpoint->connected&&!endpoint->closed&&
			endpoint->connect_deadline&&endpoint->connect_deadline<=now
		)items[count++]=vsock_transport_endpoint_get(endpoint);
		spinlock_unlock(&endpoint->lock);
	}
	spinlock_unlock(&vsock_transport_lock);
	return count;
}

/* vsock_transport_lock is held by the caller. */
static uint64_t vsock_timer_delay_locked(uint64_t now){
	vsock_transport_endpoint*endpoint;
	uint64_t deadline=UINT64_MAX;
	for(endpoint=vsock_transport_endpoints;endpoint;endpoint=endpoint->next){
		spinlock_lock(&endpoint->lock);
		if(
			!endpoint->connected&&!endpoint->closed&&endpoint->connect_deadline
		)deadline=MIN(deadline,endpoint->connect_deadline);
		spinlock_unlock(&endpoint->lock);
	}
	if(deadline==UINT64_MAX)return VSOCK_TIMER_IDLE_MS;
	if(deadline<=now)return 1U;
	return MIN(deadline-now,(uint64_t)VSOCK_TIMER_IDLE_MS);
}

static int vsock_timer_worker(void*arg){
	(void)arg;
	for(;;){
		vsock_transport_endpoint*items[VSOCK_TIMER_BATCH];
		uint64_t now=timer_read_milliseconds(),delay;
		size_t count=vsock_timer_snapshot(items,now);
		for(size_t i=0;i<count;i++){
			(void)vsock_transport_expire_connect(items[i],now);
			vsock_transport_endpoint_put(items[i]);
		}
		now=timer_read_milliseconds();
		spinlock_lock(&vsock_transport_lock);
		delay=vsock_timer_delay_locked(now);
		(void)sched_handoff_wait(
			&vsock_timer_wait,&vsock_transport_lock,NULL,delay
		);
		spinlock_unlock(&vsock_transport_lock);
	}
	return 0;
}

int vsock_transport_forward(
	vsock_transport_endpoint*endpoint,size_t length
){
	const vsock_transport_ops*ops;
	uint32_t count;
	int r=0;
	if(unlikely(!endpoint))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed){
		spinlock_unlock(&endpoint->lock);
		return SETERR(ECONNRESET);
	}
	endpoint->forward_count+=(uint32_t)length;
	count=endpoint->forward_count;
	ops=endpoint->ops;
	spinlock_unlock(&endpoint->lock);
	if(ops&&ops->credit)r=ops->credit(endpoint,count);
	return r;
}

int vsock_transport_rx(
	uint64_t src_cid,uint32_t src_port,uint64_t dst_cid,uint32_t dst_port,
	uint16_t type,uint16_t op,uint32_t flags,uint32_t buf_alloc,
	uint32_t fwd_count,const void*data,size_t length
){
	vsock_transport_endpoint*endpoint;
	vsock_host_packet*packet;
	if(unlikely(length&& !data))RET(EINVAL);
	endpoint=op==VSOCK_TRANSPORT_OP_REQUEST?
		vsock_transport_listener_lookup(dst_cid,dst_port):
		vsock_transport_lookup(src_cid,src_port,dst_cid,dst_port);
	if(!endpoint)RET(ENOENT);
	if(op==VSOCK_TRANSPORT_OP_REQUEST){
		int request_result=vsock_host_listener_request(
			endpoint,src_cid,src_port,type,buf_alloc,fwd_count
		);
		vsock_transport_endpoint_put(endpoint);
		return request_result;
	}
	spinlock_lock(&endpoint->lock);
	if(endpoint->type!=type){
		spinlock_unlock(&endpoint->lock);
		vsock_transport_endpoint_put(endpoint);
		RET(EPROTOTYPE);
	}
	vsock_transport_update_credit_locked(endpoint,buf_alloc,fwd_count);
	if(op==VSOCK_TRANSPORT_OP_RESPONSE){
		int response_result;
		if(endpoint->closed)response_result=ECANCELED;
		else if(endpoint->connected)response_result=EINVAL;
		else response_result=vsock_transport_set_connected_locked(endpoint,0);
		spinlock_unlock(&endpoint->lock);
		vsock_transport_endpoint_put(endpoint);
		return response_result?SETERR(response_result):0;
	}
	if(!endpoint->connected&&op==VSOCK_TRANSPORT_OP_INVALID){
		spinlock_unlock(&endpoint->lock);
		vsock_transport_endpoint_put(endpoint);
		return 0;
	}
	if(!endpoint->connected&&op!=VSOCK_TRANSPORT_OP_RESPONSE&&op!=VSOCK_TRANSPORT_OP_RST){
		spinlock_unlock(&endpoint->lock);
		vsock_transport_abort_endpoint(endpoint,EPROTO);
		vsock_transport_endpoint_put(endpoint);
		RET(EPROTO);
	}
	spinlock_unlock(&endpoint->lock);
	if(op==VSOCK_TRANSPORT_OP_RST){
		vsock_transport_abort_endpoint(endpoint,ECONNRESET);
		vsock_transport_endpoint_put(endpoint);
		return 0;
	}
	if(op==VSOCK_TRANSPORT_OP_SHUTDOWN){
		vsock_transport_set_peer_shutdown(endpoint,flags);
		vsock_transport_endpoint_put(endpoint);
		return 0;
	}
	if(op==VSOCK_TRANSPORT_OP_CREDIT_REQUEST){
		const vsock_transport_ops*ops;
		uint32_t count;
		int credit_result=0;
		spinlock_lock(&endpoint->lock);
		ops=endpoint->ops;
		count=endpoint->forward_count;
		spinlock_unlock(&endpoint->lock);
		if(ops&&ops->credit)credit_result=ops->credit(endpoint,count);
		else credit_result=ENOTSUP;
		vsock_transport_endpoint_put(endpoint);
		return credit_result;
	}
	if(op!=VSOCK_TRANSPORT_OP_RW&&op!=VSOCK_TRANSPORT_OP_CREDIT_UPDATE){
		vsock_transport_endpoint_put(endpoint);
		RET(EOPNOTSUPP);
	}
	if(op==VSOCK_TRANSPORT_OP_RW&&(
		(type==1U&&flags)||
		(type==2U&&(
			(flags&~(VSOCK_TRANSPORT_SEQ_EOM|VSOCK_TRANSPORT_SEQ_EOR))||
			((flags&VSOCK_TRANSPORT_SEQ_EOR)&&!(flags&VSOCK_TRANSPORT_SEQ_EOM))
		))
	)){
		vsock_transport_endpoint_put(endpoint);
		RET(EPROTO);
	}
	if(op==VSOCK_TRANSPORT_OP_CREDIT_UPDATE||!length){
		vsock_transport_endpoint_put(endpoint);
		return 0;
	}
	if(unlikely(length>SIZE_MAX-sizeof(*packet))){
		vsock_transport_endpoint_put(endpoint);
		RET(EOVERFLOW);
	}
	spinlock_lock(&endpoint->lock);
	if(
		endpoint->queued_bytes>endpoint->receive_limit||
		length>endpoint->receive_limit-endpoint->queued_bytes
	){
		spinlock_unlock(&endpoint->lock);
		vsock_transport_abort_endpoint(endpoint,ENOBUFS);
		vsock_transport_endpoint_put(endpoint);
		RET(ENOBUFS);
	}
	spinlock_unlock(&endpoint->lock);
	packet=malloc(sizeof(*packet)+length);
	if(!packet){
		vsock_transport_abort_endpoint(endpoint,ENOMEM);
		vsock_transport_endpoint_put(endpoint);
		RET(ENOMEM);
	}
	packet->offset=0;
	packet->length=length;
	packet->flags=flags;
	memcpy(packet->data,data,length);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed||endpoint->read_shutdown){
		spinlock_unlock(&endpoint->lock);
		vsock_host_packet_free(packet);
		vsock_transport_endpoint_put(endpoint);
		RET(ECONNRESET);
	}
	if(
		endpoint->queued_bytes>endpoint->receive_limit||
		length>endpoint->receive_limit-endpoint->queued_bytes
	){
		spinlock_unlock(&endpoint->lock);
		vsock_host_packet_free(packet);
		vsock_transport_abort_endpoint(endpoint,ENOBUFS);
		vsock_transport_endpoint_put(endpoint);
		RET(ENOBUFS);
	}
	list_queue_push(&endpoint->receive,&packet->node);
	endpoint->queued_bytes+=length;
	vsock_host_wake(endpoint);
	spinlock_unlock(&endpoint->lock);
	vsock_transport_endpoint_put(endpoint);
	return 0;
}

static void*vsock_host_poll_get(void*owner){
	return vsock_transport_endpoint_get(owner);
}

static void vsock_host_poll_put(void*owner){
	vsock_transport_endpoint_put(owner);
}

static const vsock_transport_ops*vsock_transport_current(
	uint64_t*generation
){
	const vsock_transport_ops*ops;
	spinlock_lock(&vsock_transport_lock);
	ops=vsock_transport;
	if(generation)*generation=vsock_transport_generation;
	spinlock_unlock(&vsock_transport_lock);
	return ops;
}

uint32_t vsock_transport_local_cid(void){
	uint32_t cid=VMADDR_CID_ANY;
	spinlock_lock(&vsock_transport_lock);
	if(vsock_transport)cid=vsock_transport->get_local_cid();
	spinlock_unlock(&vsock_transport_lock);
	return cid;
}

const char*vsock_transport_name(void){
	const char*name=NULL;
	spinlock_lock(&vsock_transport_lock);
	if(vsock_transport)name=vsock_transport->name;
	spinlock_unlock(&vsock_transport_lock);
	return name;
}

bool vsock_transport_online(void){
	bool online;
	spinlock_lock(&vsock_transport_lock);
	online=vsock_transport!=NULL;
	spinlock_unlock(&vsock_transport_lock);
	return online;
}

uint32_t vsock_transport_max_payload(void){
	uint32_t max_payload=0;
	spinlock_lock(&vsock_transport_lock);
	if(vsock_transport)max_payload=vsock_transport->max_payload;
	spinlock_unlock(&vsock_transport_lock);
	return max_payload;
}

static int vsock_host_endpoint_register(
	socket*sock,const sockaddr_vm*local,const sockaddr_vm*peer,bool listener,
	bool pending_accept,vsock_transport_endpoint**out
){
	vsock_transport_endpoint*endpoint,*it;
	const vsock_transport_ops*ops;
	uint64_t generation;
	uint32_t local_cid;
	if(unlikely(!local||!out||(!listener&&!peer)))RET(EINVAL);
	*out=NULL;
	ops=vsock_transport_current(&generation);
	if(!ops&&!listener)RET(ENETUNREACH);
	local_cid=VMADDR_CID_ANY;
	if(ops)local_cid=ops->get_local_cid();
	if(!listener&&local_cid==VMADDR_CID_ANY)RET(ENETUNREACH);
	if(unlikely(!(endpoint=zalloc(sizeof(*endpoint)))))RET(ENOMEM);
	atomic_set(&endpoint->refs,1);
	spinlock_init(&endpoint->lock);
	mutex_init(&endpoint->send_lock,"vsock-send");
	mutex_init(&endpoint->receive_lock,"vsock-receive");
	endpoint->read_wait=(wait_queue)wait_queue_initiator("vsock-read");
	endpoint->write_wait=(wait_queue)wait_queue_initiator("vsock-write");
	endpoint->accept_wait=(wait_queue)wait_queue_initiator("vsock-accept");
	endpoint->receive=(list_queue)list_queue_initiator;
	endpoint->pending=(list_queue)list_queue_initiator;
	endpoint->sock=sock;
	endpoint->local=*local;
	endpoint->local.svm_cid=local_cid;
	if(peer)endpoint->peer=*peer;
	endpoint->ops=ops;
	endpoint->listener=listener;
	endpoint->pending_accept=pending_accept;
	endpoint->type=sock&&sock->type==SOCK_SEQPACKET?2U:1U;
	endpoint->receive_limit=sock?
		vsock_socket_receive_limit(sock):VSOCK_DEFAULT_BUFFER_SIZE;
	spinlock_lock(&vsock_transport_lock);
	if(vsock_transport!=ops||vsock_transport_generation!=generation){
		spinlock_unlock(&vsock_transport_lock);
		free(endpoint);
		RET(ENETUNREACH);
	}
	for(it=vsock_transport_endpoints;it;it=it->next)
		if(
			!it->closed&&
			it->local.svm_port==local->svm_port&&
			(listener||!pending_accept||
				(it->peer.svm_cid==endpoint->peer.svm_cid&&
				 it->peer.svm_port==endpoint->peer.svm_port))
		){
			spinlock_unlock(&vsock_transport_lock);
			free(endpoint);
			RET(EADDRINUSE);
		}
	vsock_transport_endpoint_get(endpoint); /* registry ownership */
	endpoint->next=vsock_transport_endpoints;
	vsock_transport_endpoints=endpoint;
	spinlock_unlock(&vsock_transport_lock);
	*out=endpoint;
	return 0;
}

static int vsock_host_endpoint_new(
	socket*sock,const sockaddr_vm*local,const sockaddr_vm*peer,
	vsock_transport_endpoint**out
){
	return vsock_host_endpoint_register(sock,local,peer,false,false,out);
}

static int vsock_host_listener_new(
	socket*sock,const sockaddr_vm*local,vsock_transport_endpoint**out
){
	return vsock_host_endpoint_register(sock,local,NULL,true,false,out);
}

static int vsock_host_listener_request(
	vsock_transport_endpoint*listener,uint64_t src_cid,uint32_t src_port,
	uint16_t type,uint32_t buf_alloc,uint32_t fwd_count
){
	vsock_transport_endpoint*child;
	sockaddr_vm local,peer;
	const vsock_transport_ops*ops;
	uint64_t connect_timeout,buffer_size,buffer_min_size,buffer_max_size;
	int r;
	if(unlikely(!listener))RET(EINVAL);
	spinlock_lock(&listener->lock);
	if(!listener->listener||listener->closed||!listener->sock){
		spinlock_unlock(&listener->lock);
		RET(ECONNREFUSED);
	}
	if(type!=1U&&type!=2U){
		spinlock_unlock(&listener->lock);
		RET(EPROTONOSUPPORT);
	}
	if(listener->type!=type){
		spinlock_unlock(&listener->lock);
		RET(EPROTOTYPE);
	}
	if(listener->pending.count>=listener->backlog){
		spinlock_unlock(&listener->lock);
		RET(EAGAIN);
	}
	local=listener->local;
	ops=listener->ops;
	r=vsock_socket_state_snapshot(
		listener->sock,&connect_timeout,&buffer_size,
		&buffer_min_size,&buffer_max_size
	);
	spinlock_unlock(&listener->lock);
	if(r)return r;
	peer=(sockaddr_vm){
		.svm_family=AF_VSOCK,
		.svm_cid=(uint32_t)src_cid,
		.svm_port=src_port,
	};
	r=vsock_host_endpoint_register(
		NULL,&local,&peer,false,true,&child
	);
	if(r==EADDRINUSE)return 0;
	if(r)return r;
	spinlock_lock(&child->lock);
	child->connected=true;
	child->type=type;
	child->receive_limit=(uint32_t)MIN(buffer_size,(uint64_t)UINT32_MAX);
	child->accepted_connect_timeout_ms=connect_timeout;
	child->accepted_buffer_min_size=buffer_min_size;
	child->accepted_buffer_max_size=buffer_max_size;
	vsock_transport_update_credit_locked(child,buf_alloc,fwd_count);
	spinlock_unlock(&child->lock);
	if(!ops||!ops->accept){
		vsock_transport_endpoint_remove(child);
		vsock_transport_endpoint_put(child);
		RET(ENOTSUP);
	}
	if((r=ops->accept(child))!=0){
		spinlock_lock(&child->lock);
		child->closed=true;
		spinlock_unlock(&child->lock);
		vsock_transport_endpoint_remove(child);
		vsock_transport_endpoint_put(child);
		return r;
	}
	spinlock_lock(&child->lock);
	spinlock_lock(&listener->lock);
	if(child->closed||listener->closed||!listener->listener||
		listener->pending.count>=listener->backlog){
		spinlock_unlock(&listener->lock);
		spinlock_unlock(&child->lock);
		vsock_host_child_close(child);
		vsock_transport_endpoint_remove(child);
		vsock_transport_endpoint_put(child);
		RET(ECONNREFUSED);
	}
	list_queue_push(&listener->pending,&child->pending_node);
	wait_queue_wake(&listener->accept_wait);
	spinlock_unlock(&listener->lock);
	spinlock_unlock(&child->lock);
	return 0;
}

static int vsock_host_connect_wait(vsock_transport_endpoint*endpoint){
	uint64_t deadline,now;
	int r=0;
	spinlock_lock(&endpoint->lock);
	while(
		!endpoint->connected&&!endpoint->closed&&
		!vsock_transport_error_pending_locked(endpoint)
	){
		deadline=endpoint->connect_deadline;
		if(deadline){
			now=timer_read_milliseconds();
			if(now>=deadline){
				spinlock_unlock(&endpoint->lock);
				(void)vsock_transport_expire_connect(endpoint,now);
				spinlock_lock(&endpoint->lock);
				continue;
			}
			r=wait_queue_wait_guarded_timeout(
				&endpoint->write_wait,&endpoint->lock,deadline-now
			);
			if(r==ETIMEDOUT)r=0;
		}else r=wait_queue_wait_guarded(&endpoint->write_wait,&endpoint->lock);
		if(r)break;
	}
	if(!r&&!endpoint->connected)
		r=vsock_transport_error_pending_locked(endpoint)?
			vsock_transport_take_error_locked(endpoint):ECONNREFUSED;
	spinlock_unlock(&endpoint->lock);
	return r;
}

static int vsock_host_connect(
	socket*sock,const sockaddr_vm*peer,int flags
){
	vsock_transport_endpoint*endpoint,*created=NULL;
	const vsock_transport_ops*ops;
	uint32_t local_port=VMADDR_PORT_ANY;
	socket_address current;
	uint64_t timeout,now,deadline;
	int r;
	bool connect_started=false,was_closed;
	if(unlikely(!sock||!peer||flags&~SOCK_NONBLOCK))RET(EINVAL);
	retry:
	endpoint=vsock_transport_socket_get(sock);
	if(endpoint){
		const vsock_transport_ops*cancel_ops=NULL;
		bool cancel=false,cleanup=false,discard=false;
		spinlock_lock(&endpoint->lock);
		if(endpoint->listener)r=EINVAL;
		else if(endpoint->closed){
			r=vsock_transport_error_pending_locked(endpoint)?
				vsock_transport_take_error_locked(endpoint):0;
			discard=true;
		}
		else if(endpoint->connected)r=EISCONN;
		else if(vsock_transport_error_pending_locked(endpoint)){
			r=vsock_transport_take_error_locked(endpoint);
			cleanup=true;
		}
		else r=has_bit(flags,SOCK_NONBLOCK)?EALREADY:0;
		spinlock_unlock(&endpoint->lock);
		if(!r&&!discard){
			r=vsock_host_connect_wait(endpoint);
			cleanup=r!=0;
		}
		if(cleanup){
			spinlock_lock(&endpoint->lock);
			if(endpoint->connected)r=0;
			else{
				if(!endpoint->closed){
					endpoint->closed=true;
					endpoint->connect_deadline=0;
					cancel_ops=endpoint->ops;
					cancel=true;
					spinlock_lock(&sock->lock);
					sock->state=SOCKET_UNCONNECTED;
					spinlock_unlock(&sock->lock);
					vsock_host_wake(endpoint);
				}
				discard=true;
			}
			spinlock_unlock(&endpoint->lock);
		}
		if(cancel&&cancel_ops&&cancel_ops->cancel)(void)cancel_ops->cancel(endpoint);
		if(discard){
			bool detached=vsock_transport_endpoint_detach_closed(endpoint,sock);
			vsock_transport_endpoint_put(endpoint);
			if(unlikely(!detached))RET(ECONNABORTED);
			if(r)return SETERR(r);
			goto retry;
		}
		vsock_transport_endpoint_put(endpoint);
		return r?SETERR(r):0;
	}
	ops=vsock_transport_current(NULL);
	if(!ops)RET(ENETUNREACH);
	if((r=unix_operations.getname(sock,&current,false))!=0)return r;
	if(current.length<=offsetof(struct sockaddr_un,sun_path)){
		sockaddr_vm bind_value={
			.svm_family=AF_VSOCK,
			.svm_cid=VMADDR_CID_ANY,
			.svm_port=VMADDR_PORT_ANY,
		};
		socket_address bind_address={.length=sizeof(bind_value)};
		memcpy(bind_address.data,&bind_value,sizeof(bind_value));
		if((r=vsock_bind(sock,&bind_address))!=0)return r;
		if((r=unix_operations.getname(sock,&current,false))!=0)return r;
	}
	{
		sockaddr_vm local;
		if((r=vsock_from_unix_address(&current,&local))!=0)return r;
		local_port=local.svm_port;
	}
	if(local_port==VMADDR_PORT_ANY)RET(EADDRNOTAVAIL);
	{
		sockaddr_vm local={
			.svm_family=AF_VSOCK,
			.svm_cid=VMADDR_CID_LOCAL,
			.svm_port=local_port,
		};
		r=vsock_host_endpoint_new(sock,&local,peer,&created);
		if(r)return r;
	}
	/* Once it failed another connect() may give it up or replace it, so hold it here. */
	endpoint=vsock_transport_socket_get(sock);
	if(unlikely(endpoint!=created)){
		vsock_transport_endpoint_put(endpoint);
		RET(ECONNABORTED);
	}
	spinlock_lock(&endpoint->lock);
	ops=endpoint->ops;
	r=endpoint->closed||!ops?ENETUNREACH:0;
	spinlock_unlock(&endpoint->lock);
	if(r)goto fail;
	timeout=vsock_socket_connect_timeout(sock);
	now=timer_read_milliseconds();
	deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	r=ops->connect(endpoint);
	if(r)goto fail;
	connect_started=true;
	spinlock_lock(&vsock_transport_lock);
	spinlock_lock(&endpoint->lock);
	if(!endpoint->connected&&!endpoint->closed&&
		!vsock_transport_error_pending_locked(endpoint))
		endpoint->connect_deadline=deadline;
	spinlock_unlock(&endpoint->lock);
	wait_queue_wake(&vsock_timer_wait);
	spinlock_unlock(&vsock_transport_lock);
	if(has_bit(flags,SOCK_NONBLOCK)){
		spinlock_lock(&endpoint->lock);
		if(endpoint->connected)r=0;
		else if(vsock_transport_error_pending_locked(endpoint))r=endpoint->error;
		else if(endpoint->closed)r=ECONNREFUSED;
		else r=EINPROGRESS;
		spinlock_unlock(&endpoint->lock);
		if(r&&r!=EINPROGRESS)goto fail;
		vsock_transport_endpoint_put(endpoint);
		return r?SETERR(r):0;
	}
	r=vsock_host_connect_wait(endpoint);
	if(r)goto fail;
	vsock_transport_endpoint_put(endpoint);
	return 0;
	fail:
	spinlock_lock(&endpoint->lock);
	was_closed=endpoint->closed;
	endpoint->connect_deadline=0;
	endpoint->closed=true;
	vsock_host_wake(endpoint);
	spinlock_unlock(&endpoint->lock);
	if(connect_started&&!was_closed&&ops&&ops->cancel)(void)ops->cancel(endpoint);
	/* A packet being taken in may hold it still, and the socket is free to go. */
	(void)vsock_transport_endpoint_detach_closed(endpoint,sock);
	vsock_transport_endpoint_put(endpoint);
	return SETERR(r);
}

static int vsock_host_reserve_seqpacket(
	vsock_transport_endpoint*endpoint,const vsock_transport_ops*ops,
	size_t length,size_t frames,uint32_t flags,uint64_t deadline
){
	uint64_t now;
	int r=0;
	if(unlikely(!endpoint||!ops||!ops->reserve||!ops->release||!length||!frames))RET(EOPNOTSUPP);
	spinlock_lock(&endpoint->lock);
	for(;;){
		r=vsock_transport_take_error_locked(endpoint);
		if(!r&&(
			endpoint->closed||endpoint->write_shutdown||
			endpoint->peer_receive_shutdown
		))r=EPIPE;
		else if(!r&&!endpoint->connected)r=ENOTCONN;
		else if(!r&&vsock_transport_credit_locked(endpoint)>=length){
			r=ops->reserve(frames);
			if(!r){
				endpoint->tx_count+=(uint32_t)length;
				break;
			}
			if(r==ENOSPC)r=EAGAIN;
		}else if(!r)r=EAGAIN;
		if(r!=EAGAIN||has_bit(flags,MSG_DONTWAIT))break;
		if(deadline){
			now=timer_read_milliseconds();
			if(now>=deadline)break;
			r=wait_queue_wait_guarded_timeout(
				&endpoint->write_wait,&endpoint->lock,deadline-now
			);
			if(r==ETIMEDOUT)r=EAGAIN;
		}else r=wait_queue_wait_guarded(&endpoint->write_wait,&endpoint->lock);
		if(r)break;
	}
	spinlock_unlock(&endpoint->lock);
	return r;
}

static int vsock_host_sendmsg(
	socket*sock,socket_message*message,size_t*sent
){
	vsock_transport_endpoint*endpoint;
	const vsock_transport_ops*ops=NULL;
	uint8_t*data=NULL;
	uint64_t timeout,deadline=0,now;
	size_t done=0,chunk,max_payload,frame_count=0,reserved_frames=0;
	uint32_t credit,transport_flags;
	uint16_t type=0;
	bool seqpacket=false,send_locked=false,seqpacket_credit=false;
	int r=0;
	if(sent)*sent=0;
	if(unlikely(!message))RET(EINVAL);
	endpoint=vsock_transport_socket_get(sock);
	if(unlikely(!endpoint))RET(EINVAL);
	if(unlikely(message->length>UINT32_MAX)){
		r=EOPNOTSUPP;
		goto done;
	}
	if(unlikely(message->has_name)){
		spinlock_lock(&endpoint->lock);
		r=endpoint->connected&&!endpoint->closed?EISCONN:EOPNOTSUPP;
		spinlock_unlock(&endpoint->lock);
		goto done;
	}
	if(unlikely(message->flags&~(
		MSG_DONTWAIT|MSG_NOSIGNAL|MSG_EOR|MSG_DONTROUTE|MSG_CONFIRM|
		MSG_MORE|MSG_BATCH
	))){
		r=EOPNOTSUPP;
		goto done;
	}
	if((r=mutex_lock(&endpoint->send_lock))!=0)goto done;
	send_locked=true;
	spinlock_lock(&endpoint->lock);
	r=vsock_transport_take_error_locked(endpoint);
	if(!r&&(
		endpoint->closed||endpoint->write_shutdown||
		endpoint->peer_receive_shutdown
	))r=EPIPE;
	else if(!r&&!endpoint->connected)r=ENOTCONN;
	else if(!r){
		ops=endpoint->ops;
		if(!ops)r=ENETUNREACH;
		type=endpoint->type;
		seqpacket=type==2U;
		if(!r&&seqpacket&&message->length>MIN(
			(size_t)endpoint->peer_buf_alloc,(size_t)endpoint->receive_limit
		))r=EMSGSIZE;
	}
	spinlock_unlock(&endpoint->lock);
	if(r||!message->length)goto done;
	max_payload=ops->max_payload?:message->length;
	max_payload=MIN(max_payload,message->length);
	frame_count=1U+(message->length-1U)/max_payload;
	if(unlikely(!(data=malloc(seqpacket?message->length:max_payload)))){
		r=ENOMEM;
		goto done;
	}
	if(seqpacket&&(r=socket_message_read(message,0,data,message->length))!=0)goto done;
	timeout=socket_send_timeout_ms(sock);
	if(timeout){
		now=timer_read_milliseconds();
		deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	}
	if(seqpacket){
		r=vsock_host_reserve_seqpacket(
			endpoint,ops,message->length,frame_count,message->flags,deadline
		);
		if(r)goto done;
		reserved_frames=frame_count;
		seqpacket_credit=true;
	}
	while(done<message->length){
		chunk=MIN(message->length-done,max_payload);
		if(!seqpacket){
			spinlock_lock(&endpoint->lock);
			for(;;){
				r=vsock_transport_take_error_locked(endpoint);
				if(!r&&(
					endpoint->closed||endpoint->write_shutdown||
					endpoint->peer_receive_shutdown
				))r=EPIPE;
				else if(!r&&!endpoint->connected)r=ENOTCONN;
				else if(!r&&(credit=vsock_transport_credit_locked(endpoint))!=0&&
					vsock_transport_writable_locked(endpoint)){
					chunk=MIN(chunk,(size_t)credit);
					endpoint->tx_count+=(uint32_t)chunk;
					r=0;
				}else if(has_bit(message->flags,MSG_DONTWAIT))r=EAGAIN;
				else{
					if(deadline){
						now=timer_read_milliseconds();
						if(now>=deadline){
							r=EAGAIN;
							break;
						}
						r=wait_queue_wait_guarded_timeout(
							&endpoint->write_wait,&endpoint->lock,deadline-now
						);
						if(r==ETIMEDOUT)r=EAGAIN;
					}else r=wait_queue_wait_guarded(&endpoint->write_wait,&endpoint->lock);
					if(!r)continue;
				}
				break;
			}
			spinlock_unlock(&endpoint->lock);
			if(r)break;
			r=socket_message_read(message,done,data,chunk);
		}
		if(r)break;
		transport_flags=0;
		if(seqpacket&&done+chunk==message->length){
			transport_flags|=VSOCK_TRANSPORT_SEQ_EOM;
			if(has_bit(message->flags,MSG_EOR))transport_flags|=VSOCK_TRANSPORT_SEQ_EOR;
		}
		r=ops->send(
			endpoint,data+(seqpacket?done:0),chunk,transport_flags,seqpacket
		);
		if(r){
			bool retry=false;
			if(!seqpacket){
				spinlock_lock(&endpoint->lock);
				endpoint->tx_count-=(uint32_t)chunk;
				wait_queue_wake_all(&endpoint->write_wait);
				retry=(r==EAGAIN||r==ENOSPC)&&
					!has_bit(message->flags,MSG_DONTWAIT)&&!endpoint->closed;
				spinlock_unlock(&endpoint->lock);
			}
			if(r==ENOSPC)r=EAGAIN;
			if(retry){
				r=0;
				continue;
			}
			break;
		}
		if(seqpacket)reserved_frames--;
		done+=chunk;
	}
	done:
	if(seqpacket_credit&&done<message->length){
		spinlock_lock(&endpoint->lock);
		endpoint->tx_count-=(uint32_t)(message->length-done);
		wait_queue_wake_all(&endpoint->write_wait);
		spinlock_unlock(&endpoint->lock);
	}
	if(reserved_frames&&ops&&ops->release)ops->release(reserved_frames);
	if(send_locked)mutex_unlock(&endpoint->send_lock);
	free(data);
	vsock_transport_endpoint_put(endpoint);
	if(sent&&(type==1U||done==message->length))*sent=done;
	if(done&&(type==1U||done==message->length))return 0;
	if(r==EPIPE&&!has_bit(message->flags,MSG_NOSIGNAL))
		signal_raise(SIGPIPE,SI_KERNEL,0);
	return r?SETERR(r):0;
}

static bool vsock_transport_seqpacket_ready_locked(
	const vsock_transport_endpoint*endpoint,size_t*length,uint32_t*flags
){
	size_t total=0;
	list*node;
	if(length)*length=0;
	if(flags)*flags=0;
	if(unlikely(!endpoint))return false;
	for(node=endpoint->receive.head;node;node=node->next){
		container_val(packet,node,vsock_host_packet,node);
		if(packet->length-packet->offset>SIZE_MAX-total)return false;
		total+=packet->length-packet->offset;
		if(packet->flags&VSOCK_TRANSPORT_SEQ_EOM){
			if(length)*length=total;
			if(flags)*flags=packet->flags;
			return true;
		}
	}
	return false;
}

static int vsock_host_recvmsg_seqpacket(
	vsock_transport_endpoint*endpoint,socket_message*message,size_t available,
	uint32_t record_flags,bool peek,size_t*received,size_t*forwarded
){
	vsock_host_packet*packet;
	list_queue consumed_packets=(list_queue)list_queue_initiator;
	size_t copied=0,consumed=0,take;
	list*node;
	bool complete;
	if(forwarded)*forwarded=0;
	for(node=endpoint->receive.head;node;node=node->next){
		container_val(found,node,vsock_host_packet,node);
		packet=found;
		take=MIN(message->length-copied,packet->length-packet->offset);
		if(take&&socket_message_write(
			message,copied,packet->data+packet->offset,take
		)!=0)RET(EFAULT);
		copied+=take;
		if(packet->flags&VSOCK_TRANSPORT_SEQ_EOM)break;
	}
	if(copied<available)message->result_flags|=MSG_TRUNC;
	if(record_flags&VSOCK_TRANSPORT_SEQ_EOR)message->result_flags|=MSG_EOR;
	if(!peek){
		spinlock_lock(&endpoint->lock);
		do{
			node=list_queue_pop(&endpoint->receive);
			if(unlikely(!node))break;
			container_val(found,node,vsock_host_packet,node);
			packet=found;
			consumed+=packet->length-packet->offset;
			complete=has_bit(packet->flags,VSOCK_TRANSPORT_SEQ_EOM);
			if(endpoint->queued_bytes>=packet->length)endpoint->queued_bytes-=packet->length;
			else endpoint->queued_bytes=0;
			list_queue_push(&consumed_packets,node);
		}while(!complete);
		spinlock_unlock(&endpoint->lock);
		while((node=list_queue_pop(&consumed_packets))){
			container_val(found,node,vsock_host_packet,node);
			vsock_host_packet_free(found);
		}
	}
	if(received)*received=has_bit(message->flags,MSG_TRUNC)?available:copied;
	if(forwarded)*forwarded=consumed;
	return 0;
}

static size_t vsock_socket_receive_lowat(socket*sock){
	size_t lowat;
	if(unlikely(!sock))return 1U;
	spinlock_lock(&sock->lock);
	lowat=sock->receive_lowat?:1;
	spinlock_unlock(&sock->lock);
	return lowat;
}

static size_t vsock_host_receive_target(
	socket*sock,size_t length,bool waitall
){
	size_t lowat;
	if(unlikely(!sock)||!length)return 0;
	if(waitall)return length;
	lowat=vsock_socket_receive_lowat(sock);
	return MIN(lowat,length);
}

/* endpoint->receive_lock is held, so existing queue nodes remain stable. */
static int vsock_host_recvmsg_stream_peek(
	vsock_transport_endpoint*endpoint,socket_message*message,size_t*received
){
	vsock_host_packet*packet;
	list*node,*stop;
	size_t done=0,take;
	int r=0;
	spinlock_lock(&endpoint->lock);
	node=endpoint->receive.head;
	stop=endpoint->receive.tail;
	spinlock_unlock(&endpoint->lock);
	for(;node&&done<message->length;node=node->next){
		container_val(found,node,vsock_host_packet,node);
		packet=found;
		take=MIN(message->length-done,packet->length-packet->offset);
		if(take&&(r=socket_message_write(
			message,done,packet->data+packet->offset,take
		))!=0)break;
		done+=take;
		if(node==stop)break;
	}
	if(received)*received=done;
	if(done)return 0;
	return r;
}

/* endpoint->receive_lock is held by the caller. */
static int vsock_host_recvmsg_stream(
	socket*sock,vsock_transport_endpoint*endpoint,socket_message*message,
	uint64_t deadline,size_t*received,size_t*forwarded
){
	vsock_host_packet*packet;
	size_t done=0,take,target;
	list*node;
	uint64_t now;
	int r=0;
	bool peek=has_bit(message->flags,MSG_PEEK);
	if(received)*received=0;
	if(forwarded)*forwarded=0;
	if(!message->length)return 0;
	target=vsock_host_receive_target(
		sock,message->length,has_bit(message->flags,MSG_WAITALL)
	);
	while(done<message->length){
		spinlock_lock(&endpoint->lock);
		while(!(node=endpoint->receive.head)){
			if((r=vsock_transport_take_error_locked(endpoint))!=0)goto empty;
			if(
				endpoint->read_shutdown||endpoint->peer_send_shutdown||
				endpoint->closed
			)goto empty;
			if(done>=target)goto empty;
			if(has_bit(message->flags,MSG_DONTWAIT)){
				r=EAGAIN;
				goto empty;
			}
			if(deadline){
				now=timer_read_milliseconds();
				if(now>=deadline)r=ETIMEDOUT;
				else r=wait_queue_wait_guarded_timeout(
					&endpoint->read_wait,&endpoint->lock,deadline-now
				);
				if(r==ETIMEDOUT)r=EAGAIN;
			}else r=wait_queue_wait_guarded(&endpoint->read_wait,&endpoint->lock);
			if(r)goto empty;
		}
		if(peek){
			spinlock_unlock(&endpoint->lock);
			return vsock_host_recvmsg_stream_peek(endpoint,message,received);
		}
		container_val(found,node,vsock_host_packet,node);
		packet=found;
		take=MIN(message->length-done,packet->length-packet->offset);
		spinlock_unlock(&endpoint->lock);
		if((r=socket_message_write(
			message,done,packet->data+packet->offset,take
		))!=0)break;
		done+=take;
		if(forwarded)*forwarded+=take;
		spinlock_lock(&endpoint->lock);
		packet->offset+=take;
		if(endpoint->queued_bytes>=take)endpoint->queued_bytes-=take;
		else endpoint->queued_bytes=0;
		if(packet->offset==packet->length){
			list_queue_remove(&endpoint->receive,&packet->node);
		}
		spinlock_unlock(&endpoint->lock);
		if(packet->offset==packet->length)vsock_host_packet_free(packet);
	}
	goto done;
	empty:
	spinlock_unlock(&endpoint->lock);
	done:
	if(received)*received=done;
	if(done)return 0;
	return r;
}

static int vsock_host_recvmsg(
	socket*sock,socket_message*message,size_t*received
){
	vsock_transport_endpoint*endpoint;
	list*node;
	size_t available=0,forwarded=0;
	uint64_t timeout,deadline=0,now;
	uint32_t record_flags=0;
	int r=0;
	bool peek,seqpacket;
	if(received)*received=0;
	if(unlikely(!message))RET(EINVAL);
	endpoint=vsock_transport_socket_get(sock);
	if(unlikely(!endpoint))RET(EINVAL);
	if(unlikely(message->flags&~(
		MSG_DONTWAIT|MSG_PEEK|MSG_TRUNC|MSG_WAITALL|MSG_CMSG_CLOEXEC
	))){
		vsock_transport_endpoint_put(endpoint);
		RET(EOPNOTSUPP);
	}
	spinlock_lock(&endpoint->lock);
	r=endpoint->listener||(!endpoint->connected&&!endpoint->closed)?ENOTCONN:0;
	spinlock_unlock(&endpoint->lock);
	if(r||!message->length){
		vsock_transport_endpoint_put(endpoint);
		return r?SETERR(r):0;
	}
	peek=has_bit(message->flags,MSG_PEEK);
	timeout=socket_receive_timeout_ms(sock);
	if(timeout){
		now=timer_read_milliseconds();
		deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	}
	if((r=mutex_lock(&endpoint->receive_lock))!=0){
		vsock_transport_endpoint_put(endpoint);
		return r;
	}
	spinlock_lock(&endpoint->lock);
	seqpacket=endpoint->type==2U;
	spinlock_unlock(&endpoint->lock);
	if(!seqpacket){
		r=vsock_host_recvmsg_stream(
			sock,endpoint,message,deadline,received,&forwarded
		);
		mutex_unlock(&endpoint->receive_lock);
		if(!r&&!peek&&forwarded)(void)vsock_transport_forward(endpoint,forwarded);
		vsock_transport_endpoint_put(endpoint);
		return r?SETERR(r):0;
	}
	spinlock_lock(&endpoint->lock);
	for(;;){
		node=endpoint->receive.head;
		if(node&&vsock_transport_seqpacket_ready_locked(
			endpoint,&available,&record_flags
		))break;
		if((r=vsock_transport_take_error_locked(endpoint))!=0)break;
		if(
			endpoint->read_shutdown||endpoint->peer_send_shutdown||
			endpoint->closed
		)break;
		if(has_bit(message->flags,MSG_DONTWAIT)){
			r=EAGAIN;
			break;
		}
		if(deadline){
			now=timer_read_milliseconds();
			if(now>=deadline)r=ETIMEDOUT;
			else r=wait_queue_wait_guarded_timeout(
				&endpoint->read_wait,&endpoint->lock,deadline-now
			);
			if(r==ETIMEDOUT)r=EAGAIN;
		}else r=wait_queue_wait_guarded(&endpoint->read_wait,&endpoint->lock);
		if(r)break;
	}
	if(r||!node){
		spinlock_unlock(&endpoint->lock);
		mutex_unlock(&endpoint->receive_lock);
		vsock_transport_endpoint_put(endpoint);
		return r?SETERR(r):0;
	}
	spinlock_unlock(&endpoint->lock);
	r=vsock_host_recvmsg_seqpacket(
		endpoint,message,available,record_flags,peek,received,&forwarded
	);
	mutex_unlock(&endpoint->receive_lock);
	if(!r&&!peek&&forwarded)(void)vsock_transport_forward(endpoint,forwarded);
	vsock_transport_endpoint_put(endpoint);
	return r?SETERR(r):0;
}

static int vsock_host_shutdown(socket*sock,int how){
	vsock_transport_endpoint*endpoint=vsock_transport_socket_get(sock);
	const vsock_transport_ops*ops;
	int r;
	if(unlikely(!endpoint))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	if(endpoint->listener||endpoint->closed){
		spinlock_unlock(&endpoint->lock);
		vsock_transport_endpoint_put(endpoint);
		RET(ENOTCONN);
	}
	ops=endpoint->ops;
	spinlock_unlock(&endpoint->lock);
	if(unlikely(!ops||!ops->shutdown)){
		vsock_transport_endpoint_put(endpoint);
		RET(EOPNOTSUPP);
	}
	r=ops->shutdown(endpoint,how);
	if(r){
		vsock_transport_endpoint_put(endpoint);
		return r;
	}
	r=vsock_transport_set_shutdown(endpoint,how);
	vsock_transport_endpoint_put(endpoint);
	return r;
}

static void vsock_host_linger(
	socket*sock,vsock_transport_endpoint*endpoint
){
	const vsock_transport_ops*ops;
	uint64_t timeout,deadline,now;
	uint64_t generation;
	size_t bytes;
	int r;
	bool enabled,connected;
	if(unlikely(!sock||!endpoint))return;
	spinlock_lock(&sock->lock);
	enabled=sock->linger_on;
	timeout=sock->linger_ms;
	spinlock_unlock(&sock->lock);
	spinlock_lock(&endpoint->lock);
	connected=endpoint->connected&&!endpoint->listener&&!endpoint->closed;
	ops=endpoint->ops;
	spinlock_unlock(&endpoint->lock);
	if(!enabled||!timeout||!connected||!ops||!ops->unsent_bytes)return;
	now=timer_read_milliseconds();
	deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	for(;;){
		spinlock_lock(&endpoint->lock);
		connected=endpoint->connected&&!endpoint->closed;
		generation=endpoint->tx_completion_generation;
		spinlock_unlock(&endpoint->lock);
		if(!connected||ops->unsent_bytes(endpoint,&bytes)!=0||!bytes)return;
		now=timer_read_milliseconds();
		if(now>=deadline)return;
		spinlock_lock(&endpoint->lock);
		if(endpoint->closed||endpoint->tx_completion_generation!=generation){
			spinlock_unlock(&endpoint->lock);
			continue;
		}
		r=wait_queue_wait_guarded_timeout(
			&endpoint->write_wait,&endpoint->lock,deadline-now
		);
		spinlock_unlock(&endpoint->lock);
		if(r)return;
	}
}

static int vsock_host_release(socket*sock){
	vsock_transport_endpoint*endpoint=vsock_transport_socket_get(sock);
	const vsock_transport_ops*ops;
	bool connecting,was_closed;
	if(!endpoint)return 0;
	vsock_host_linger(sock,endpoint);
	spinlock_lock(&vsock_transport_lock);
	spinlock_lock(&endpoint->lock);
	was_closed=endpoint->closed;
	connecting=!endpoint->listener&&!endpoint->connected&&!was_closed;
	ops=endpoint->ops;
	endpoint->closed=true;
	endpoint->connect_deadline=0;
	endpoint->sock=NULL;
	vsock_host_wake(endpoint);
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&vsock_transport_lock);
	if(endpoint->listener)vsock_host_listener_drop_pending(endpoint);
	if(connecting&&ops&&ops->cancel)(void)ops->cancel(endpoint);
	if(!endpoint->listener&&!was_closed&&ops&&ops->close)ops->close(endpoint);
	vsock_transport_endpoint_remove(endpoint);
	vsock_transport_endpoint_put(endpoint);
	vsock_transport_endpoint_put(endpoint); /* socket ownership */
	return 0;
}

static uint32_t vsock_host_poll(socket*sock,poll_table*table){
	vsock_transport_endpoint*endpoint=vsock_transport_socket_get(sock);
	size_t receive_lowat=vsock_socket_receive_lowat(sock),available=0;
	uint32_t mask=0;
	if(!endpoint)return POLLNVAL;
	poll_wait_ref(&endpoint->read_wait,table,endpoint,vsock_host_poll_get,vsock_host_poll_put,false);
	poll_wait_ref(&endpoint->write_wait,table,endpoint,vsock_host_poll_get,vsock_host_poll_put,false);
	if(endpoint->listener)
		poll_wait_ref(&endpoint->accept_wait,table,endpoint,vsock_host_poll_get,vsock_host_poll_put,false);
	spinlock_lock(&endpoint->lock);
	if(vsock_transport_error_pending_locked(endpoint))mask|=POLLERR;
	if(endpoint->type==2U){
		if(
			vsock_transport_seqpacket_ready_locked(endpoint,&available,NULL)&&
			available>=receive_lowat
		)mask|=POLLIN|POLLRDNORM;
	}else if(endpoint->queued_bytes>=receive_lowat)mask|=POLLIN|POLLRDNORM;
	if(endpoint->pending.head)mask|=POLLIN|POLLRDNORM;
	if(
		endpoint->connected&&!endpoint->write_shutdown&&
		vsock_transport_credit_locked(endpoint)&&
		vsock_transport_writable_locked(endpoint)
	)
		mask|=POLLOUT|POLLWRNORM;
	if(endpoint->closed&&!endpoint->local_write_shutdown)
		mask|=POLLOUT|POLLWRNORM;
	if(endpoint->read_shutdown||endpoint->peer_send_shutdown)
		mask|=POLLIN|POLLRDNORM|POLLRDHUP;
	if(
		endpoint->closed||(endpoint->read_shutdown&&endpoint->write_shutdown)||
		(endpoint->write_shutdown&&endpoint->peer_send_shutdown)
	)mask|=POLLHUP;
	spinlock_unlock(&endpoint->lock);
	vsock_transport_endpoint_put(endpoint);
	return mask;
}

static int vsock_address_read(
	const socket_address*address,bool allow_unspec,sockaddr_vm*out
){
	if(unlikely(
		!address||!out||address->length<sizeof(*out)||
		address->length>sizeof(address->data)
	))RET(EINVAL);
	memzero(out,sizeof(*out));
	memcpy(out,address->data,sizeof(*out));
	if(out->svm_family==AF_UNSPEC&&allow_unspec)return 0;
	if(out->svm_family!=AF_VSOCK)RET(EAFNOSUPPORT);
	if(out->svm_flags&~VMADDR_FLAG_TO_HOST)RET(EINVAL);
	return 0;
}

static int vsock_address_write(
	socket_address*address,const sockaddr_vm*value
){
	if(unlikely(!address||!value))RET(EINVAL);
	memzero(address,sizeof(*address));
	address->length=sizeof(*value);
	memcpy(address->data,value,sizeof(*value));
	return 0;
}

static uint32_t vsock_ephemeral_port(void){
	uint32_t port;
	do{
		port=atomic32_inc(&vsock_next_port);
	}while(port<=1023U||port==VMADDR_PORT_ANY);
	return port;
}

static int vsock_unix_address(
	const sockaddr_vm*value,socket_address*address
){
	struct sockaddr_un un={.sun_family=AF_UNIX};
	if(unlikely(!value||!address))RET(EINVAL);
	un.sun_path[0]=0;
	memcpy(un.sun_path+VSOCK_LOCAL_NAME_OFFSET,&value->svm_cid,sizeof(value->svm_cid));
	memcpy(un.sun_path+VSOCK_LOCAL_NAME_OFFSET+sizeof(value->svm_cid),&value->svm_port,sizeof(value->svm_port));
	memzero(address,sizeof(*address));
	address->length=(socklen_t)(offsetof(struct sockaddr_un,sun_path)+VSOCK_LOCAL_NAME_SIZE);
	memcpy(address->data,&un,address->length);
	return 0;
}

static int vsock_from_unix_address(
	const socket_address*address,sockaddr_vm*out
){
	struct sockaddr_un un;
	socklen_t offset=offsetof(struct sockaddr_un,sun_path);
	if(unlikely(!address||!out||address->length<offset+VSOCK_LOCAL_NAME_SIZE))RET(EINVAL);
	memzero(&un,sizeof(un));
	memcpy(&un,address->data,MIN(address->length,sizeof(un)));
	if(un.sun_family!=AF_UNIX||un.sun_path[0]!=0)RET(EPROTO);
	memzero(out,sizeof(*out));
	out->svm_family=AF_VSOCK;
	memcpy(&out->svm_cid,un.sun_path+VSOCK_LOCAL_NAME_OFFSET,sizeof(out->svm_cid));
	memcpy(&out->svm_port,un.sun_path+VSOCK_LOCAL_NAME_OFFSET+sizeof(out->svm_cid),sizeof(out->svm_port));
	return 0;
}

static int vsock_bind(socket*sock,const socket_address*address){
	sockaddr_vm value;
	socket_address current,unix_address;
	uint32_t bind_cid,local_cid;
	int r;
	if((r=vsock_address_read(address,false,&value))!=0)RET(EINVAL);
	bind_cid=value.svm_cid;
	if(vsock_transport_socket_present(sock))RET(EINVAL);
	if(
		unix_operations.getname&&
		unix_operations.getname(sock,&current,false)==0&&
		current.length>offsetof(struct sockaddr_un,sun_path)
	)RET(EINVAL);
	local_cid=vsock_transport_local_cid();
	if(
		value.svm_cid!=VMADDR_CID_ANY&&value.svm_cid!=VMADDR_CID_LOCAL&&
		value.svm_cid!=local_cid
	)
		RET(EADDRNOTAVAIL);
	if(value.svm_port==VMADDR_PORT_ANY){
		for(unsigned attempt=0;attempt<VSOCK_MAX_PORT_RETRIES;attempt++){
			value.svm_cid=VMADDR_CID_LOCAL;
			value.svm_port=vsock_ephemeral_port();
			vsock_unix_address(&value,&unix_address);
			r=unix_operations.bind(sock,&unix_address);
			if(r!=EADDRINUSE){
				if(!r)r=vsock_socket_bound_set(sock,bind_cid,value.svm_port);
				return r;
			}
		}
		RET(EADDRNOTAVAIL);
	}
	value.svm_cid=VMADDR_CID_LOCAL;
	vsock_unix_address(&value,&unix_address);
	r=unix_operations.bind(sock,&unix_address);
	if(!r)r=vsock_socket_bound_set(sock,bind_cid,value.svm_port);
	return r;
}

static int vsock_connect(
	socket*sock,const socket_address*address,int flags
){
	vsock_transport_endpoint*endpoint;
	sockaddr_vm value;
	socket_address unix_address;
	int r;
	bool accepting;
	endpoint=vsock_transport_socket_get(sock);
	if(endpoint){
		spinlock_lock(&endpoint->lock);
		if(endpoint->listener)r=EINVAL;
		else if(endpoint->connected)r=EISCONN;
		else if(!endpoint->closed&&has_bit(flags,SOCK_NONBLOCK))r=EALREADY;
		else r=0;
		spinlock_unlock(&endpoint->lock);
		vsock_transport_endpoint_put(endpoint);
		if(r)return SETERR(r);
	}
	spinlock_lock(&sock->lock);
	accepting=sock->accepting;
	spinlock_unlock(&sock->lock);
	if(accepting)RET(EINVAL);
	if(unix_operations.getname&&
		unix_operations.getname(sock,&unix_address,true)==0)RET(EISCONN);
	if((r=vsock_address_read(address,false,&value))!=0)return r;
	if(value.svm_port==VMADDR_PORT_ANY)RET(EINVAL);
	if(value.svm_cid!=VMADDR_CID_LOCAL||has_bit(value.svm_flags,VMADDR_FLAG_TO_HOST))
		return vsock_host_connect(sock,&value,flags);
	{
		socket_address local;
		if(unix_operations.getname(sock,&local,false)==0&&
			local.length<=offsetof(struct sockaddr_un,sun_path)){
			/*
			 * An implicit bind must not pin a CID. Recording
			 * VMADDR_CID_LOCAL here made getsockname() report the
			 * loopback CID for a socket the caller never bound, and hid
			 * the transport's own CID once one was assigned.
			 */
			sockaddr_vm bind={
				.svm_family=AF_VSOCK,
				.svm_cid=VMADDR_CID_ANY,
				.svm_port=VMADDR_PORT_ANY,
			};
			socket_address bind_address;
			vsock_address_write(&bind_address,&bind);
			if((r=vsock_bind(sock,&bind_address))!=0)return r;
		}
	}
	vsock_unix_address(&value,&unix_address);
	return unix_operations.connect(sock,&unix_address,flags);
}

static int vsock_getname(
	socket*sock,socket_address*address,bool peer
){
	socket_address unix_address;
	sockaddr_vm value;
	vsock_transport_endpoint*transport;
	bool bound;
	int r;
	if(unlikely(!address))RET(EINVAL);
	if(peer){
		bool connected;
		spinlock_lock(&sock->lock);
		connected=sock->state==SOCKET_CONNECTED;
		spinlock_unlock(&sock->lock);
		if(!connected)RET(ENOTCONN);
	}
	/*
	 * A bound address wins, but only where it says something. A wildcard
	 * CID is the absence of a choice, and reporting it back hid the CID of
	 * the transport actually carrying the connection.
	 */
	bound=!peer&&vsock_socket_bound_get(sock,&value);
	if(bound&&value.svm_cid!=VMADDR_CID_ANY)
		return vsock_address_write(address,&value);
	transport=vsock_transport_socket_get(sock);
	if(transport){
		sockaddr_vm assigned;
		spinlock_lock(&transport->lock);
		assigned=peer?transport->peer:transport->local;
		spinlock_unlock(&transport->lock);
		vsock_transport_endpoint_put(transport);
		return vsock_address_write(address,&assigned);
	}
	if(bound)return vsock_address_write(address,&value);
	if((r=unix_operations.getname(sock,&unix_address,peer))!=0)return r;
	if(!peer&&unix_address.length<=offsetof(struct sockaddr_un,sun_path)){
		memzero(&value,sizeof(value));
		value.svm_family=AF_VSOCK;
		value.svm_cid=VMADDR_CID_ANY;
		value.svm_port=VMADDR_PORT_ANY;
		return vsock_address_write(address,&value);
	}
	if((r=vsock_from_unix_address(&unix_address,&value))!=0)return r;
	return vsock_address_write(address,&value);
}

static int vsock_create(socket*sock,int protocol){
	int r;
	if(unlikely(!sock||(protocol&&protocol!=PF_VSOCK)))RET(EPROTONOSUPPORT);
	if(sock->type!=SOCK_STREAM&&sock->type!=SOCK_SEQPACKET)
		RET(ESOCKTNOSUPPORT);
	if((r=unix_socket_create(sock,0))!=0)return r;
	if((r=vsock_socket_state_add(sock))!=0)return r;
	return 0;
}

static int vsock_release(socket*sock){
	vsock_host_release(sock);
	vsock_socket_state_remove(sock);
	return unix_operations.release?unix_operations.release(sock):0;
}

static int vsock_socketpair(socket*first,socket*second){
	(void)first;
	(void)second;
	return EOPNOTSUPP;
}

static int vsock_host_accept_pending(
	vsock_transport_endpoint*listener,socket*accepted,
	socket_address*peer,bool nonblock
){
	vsock_transport_endpoint*child;
	list*node;
	sockaddr_vm child_peer;
	uint64_t connect_timeout,buffer_size,buffer_min_size,buffer_max_size;
	if(unlikely(!listener||!accepted))RET(EINVAL);
	spinlock_lock(&listener->lock);
	if(!listener->listener||listener->closed){
		spinlock_unlock(&listener->lock);
		RET(EINVAL);
	}
	node=list_queue_pop(&listener->pending);
	if(!node){
		spinlock_unlock(&listener->lock);
		return nonblock?EAGAIN:EAGAIN;
	}
	container_val(found,node,vsock_transport_endpoint,pending_node);
	child=found;
	child->pending_accept=false;
	spinlock_unlock(&listener->lock);
	spinlock_lock(&vsock_transport_lock);
	spinlock_lock(&child->lock);
	if(child->closed){
		spinlock_unlock(&child->lock);
		spinlock_unlock(&vsock_transport_lock);
		vsock_transport_endpoint_remove(child);
		vsock_transport_endpoint_put(child);
		RET(EAGAIN);
	}
	child->sock=accepted;
	child->connected=true;
	child_peer=child->peer;
	connect_timeout=child->accepted_connect_timeout_ms;
	buffer_size=child->receive_limit;
	buffer_min_size=child->accepted_buffer_min_size;
	buffer_max_size=child->accepted_buffer_max_size;
	spinlock_unlock(&child->lock);
	spinlock_unlock(&vsock_transport_lock);
	if(vsock_socket_state_apply(
		accepted,connect_timeout,buffer_size,buffer_min_size,buffer_max_size
	)!=0)RET(EINVAL);
	if(peer)return vsock_address_write(peer,&child_peer);
	return 0;
}

static int vsock_host_accept(
	socket*sock,vsock_transport_endpoint*listener,socket*accepted,
	int flags,socket_address*peer
){
	uint64_t timeout,deadline=0,now,remaining;
	int r;
	bool nonblock=has_bit(flags,SOCK_NONBLOCK);
	timeout=socket_receive_timeout_ms(sock);
	if(timeout){
		now=timer_read_milliseconds();
		deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	}
	for(;;){
		r=vsock_host_accept_pending(listener,accepted,peer,nonblock);
		if(!r)return 0;
		if(r!=EAGAIN)return r;
		if(unix_operations.accept){
			socket_address unix_peer;
			sockaddr_vm peer_value;
			r=unix_operations.accept(sock,accepted,
				nonblock?SOCK_NONBLOCK:SOCK_NONBLOCK,
				peer?&unix_peer:NULL);
			if(!r){
				/*
				 * The loopback fallback answers with the Unix address the
				 * transport is layered on. Handing that straight back left
				 * an AF_VSOCK caller holding a sockaddr_un.
				 */
				if(!peer)return 0;
				if((r=vsock_from_unix_address(&unix_peer,&peer_value))!=0)
					return r;
				return vsock_address_write(peer,&peer_value);
			}
			if(r!=EAGAIN)return r;
		}
		if(nonblock)return EAGAIN;
		spinlock_lock(&listener->lock);
		if(listener->closed){
			spinlock_unlock(&listener->lock);
			RET(EINVAL);
		}
		if(listener->pending.head){
			spinlock_unlock(&listener->lock);
			continue;
		}
		remaining=VSOCK_ACCEPT_POLL_MS;
		if(deadline){
			now=timer_read_milliseconds();
			if(now>=deadline){
				spinlock_unlock(&listener->lock);
				RET(EAGAIN);
			}
			remaining=MIN(remaining,deadline-now);
		}
		r=wait_queue_wait_guarded_timeout(
			&listener->accept_wait,&listener->lock,remaining
		);
		spinlock_unlock(&listener->lock);
		if(r&&r!=ETIMEDOUT)return r;
	}
}

static int vsock_listen(socket*sock,int backlog){
	vsock_transport_endpoint*endpoint;
	socket_address unix_address;
	sockaddr_vm local;
	int r;
	if(!unix_operations.listen)return EOPNOTSUPP;
	endpoint=vsock_transport_socket_get(sock);
	if(endpoint){
		spinlock_lock(&endpoint->lock);
		r=endpoint->listener?0:EINVAL;
		spinlock_unlock(&endpoint->lock);
		vsock_transport_endpoint_put(endpoint);
		if(r)return SETERR(r);
	}
	if((r=unix_operations.listen(sock,backlog))!=0)return r;
	endpoint=vsock_transport_socket_get(sock);
	if(endpoint){
		spinlock_lock(&endpoint->lock);
		if(!endpoint->listener)r=EINVAL;
		else{
			endpoint->backlog=(unsigned)(backlog<1?1:backlog);
			r=0;
		}
		spinlock_unlock(&endpoint->lock);
		vsock_transport_endpoint_put(endpoint);
		return r;
	}
	if((r=unix_operations.getname(sock,&unix_address,false))!=0)return r;
	if((r=vsock_from_unix_address(&unix_address,&local))!=0)return r;
	if((r=vsock_host_listener_new(sock,&local,&endpoint))!=0)return r;
	spinlock_lock(&endpoint->lock);
	endpoint->backlog=(unsigned)(backlog<1?1:backlog);
	spinlock_unlock(&endpoint->lock);
	return 0;
}

static int vsock_accept(
	socket*sock,socket*accepted,int flags,socket_address*peer
){
	vsock_transport_endpoint*endpoint=vsock_transport_socket_get(sock);
	uint64_t connect_timeout,buffer_size,buffer_min_size,buffer_max_size;
	socket_address unix_peer;
	sockaddr_vm value;
	int r;
	if((r=vsock_socket_state_add(accepted))!=0){
		vsock_transport_endpoint_put(endpoint);
		return r;
	}
	if((r=vsock_socket_state_snapshot(
		sock,&connect_timeout,&buffer_size,&buffer_min_size,&buffer_max_size
	))!=0){
		vsock_transport_endpoint_put(endpoint);
		return r;
	}
	if((r=vsock_socket_state_apply(
		accepted,connect_timeout,buffer_size,buffer_min_size,buffer_max_size
	))!=0){
		vsock_transport_endpoint_put(endpoint);
		return r;
	}
	if(endpoint){
		spinlock_lock(&endpoint->lock);
		if(!endpoint->listener){
			spinlock_unlock(&endpoint->lock);
			vsock_transport_endpoint_put(endpoint);
			RET(EINVAL);
		}
		spinlock_unlock(&endpoint->lock);
		r=vsock_host_accept(sock,endpoint,accepted,flags,peer);
		vsock_transport_endpoint_put(endpoint);
		return r?SETERR(r):0;
	}
	if(!unix_operations.accept)return EOPNOTSUPP;
	r=unix_operations.accept(sock,accepted,flags,peer?&unix_peer:NULL);
	if(r||!peer)return r;
	if((r=vsock_from_unix_address(&unix_peer,&value))!=0)return r;
	return vsock_address_write(peer,&value);
}

static int vsock_sendmsg(
	socket*sock,socket_message*message,size_t*sent
){
	if(vsock_transport_socket_present(sock))
		return vsock_host_sendmsg(sock,message,sent);
	return unix_operations.sendmsg?
		unix_operations.sendmsg(sock,message,sent):EOPNOTSUPP;
}

static int vsock_recvmsg(
	socket*sock,socket_message*message,size_t*received
){
	int r;
	if(message&&message->has_name)message->name.length=0;
	if(vsock_transport_socket_present(sock))
		return vsock_host_recvmsg(sock,message,received);
	if(!unix_operations.recvmsg)return EOPNOTSUPP;
	r=unix_operations.recvmsg(sock,message,received);
	if(!r&&message&&message->has_name)message->name.length=0;
	return r;
}

static int vsock_option_read_u64(const socket_buffer*value,uint64_t*out){
	if(unlikely(!value||!out||value->length<sizeof(*out)))RET(EINVAL);
	if(socket_buffer_read(value,0,out,sizeof(*out))!=0)RET(EFAULT);
	return 0;
}

static int vsock_option_write_u64(
	socket_buffer*value,socklen_t*length,uint64_t number
){
	if(unlikely(!value||!length||*length<sizeof(number)||value->length<sizeof(number)))
		RET(EINVAL);
	if(socket_buffer_write(value,0,&number,sizeof(number))!=0)RET(EFAULT);
	*length=sizeof(number);
	return 0;
}

static int vsock_setsockopt(
	socket*sock,int level,int option,const socket_buffer*value
){
	struct{
		long tv_sec;
		long tv_usec;
	}old_timeout;
	struct{
		int64_t tv_sec;
		int64_t tv_usec;
	}new_timeout;
	int64_t seconds,microseconds;
	uint64_t timeout;
	int r;
	if(level==AF_VSOCK){
		if(
			option==SO_VM_SOCKETS_BUFFER_SIZE||
			option==SO_VM_SOCKETS_BUFFER_MIN_SIZE||
			option==SO_VM_SOCKETS_BUFFER_MAX_SIZE
		){
			if((r=vsock_option_read_u64(value,&timeout))!=0)return r;
			return vsock_socket_buffer_set(sock,option,timeout);
		}
		if(
			option!=SO_VM_SOCKETS_CONNECT_TIMEOUT_OLD&&
			option!=SO_VM_SOCKETS_CONNECT_TIMEOUT_NEW
		)RET(ENOPROTOOPT);
		if(option==SO_VM_SOCKETS_CONNECT_TIMEOUT_OLD){
			if(unlikely(value->length<sizeof(old_timeout)))RET(EINVAL);
			if((r=socket_buffer_read(value,0,&old_timeout,sizeof(old_timeout)))!=0)return r;
			seconds=old_timeout.tv_sec;
			microseconds=old_timeout.tv_usec;
		}else{
			if(unlikely(value->length<sizeof(new_timeout)))RET(EINVAL);
			if((r=socket_buffer_read(value,0,&new_timeout,sizeof(new_timeout)))!=0)return r;
			seconds=new_timeout.tv_sec;
			microseconds=new_timeout.tv_usec;
		}
		if(seconds<0||microseconds<0||microseconds>=1000000)RET(ERANGE);
		if((uint64_t)seconds>(UINT64_MAX-999U)/1000U)RET(ERANGE);
		timeout=(uint64_t)seconds*1000U+((uint64_t)microseconds+999U)/1000U;
		if(!timeout)timeout=VSOCK_DEFAULT_CONNECT_TIMEOUT_MS;
		return vsock_socket_set_connect_timeout(sock,timeout);
	}
	return unix_operations.setsockopt?
		unix_operations.setsockopt(sock,level,option,value):EOPNOTSUPP;
}

static int vsock_getsockopt(
	socket*sock,int level,int option,socket_buffer*value,socklen_t*length
){
	struct{
		long tv_sec;
		long tv_usec;
	}old_timeout;
	struct{
		int64_t tv_sec;
		int64_t tv_usec;
	}new_timeout;
	uint64_t timeout;
	size_t size;
	const void*data;
	if(level==AF_VSOCK){
		if(
			option==SO_VM_SOCKETS_BUFFER_SIZE||
			option==SO_VM_SOCKETS_BUFFER_MIN_SIZE||
			option==SO_VM_SOCKETS_BUFFER_MAX_SIZE
		){
			if(vsock_socket_buffer_get(sock,option,&timeout)!=0)RET(EINVAL);
			return vsock_option_write_u64(value,length,timeout);
		}
		if(
			option!=SO_VM_SOCKETS_CONNECT_TIMEOUT_OLD&&
			option!=SO_VM_SOCKETS_CONNECT_TIMEOUT_NEW
		)RET(ENOPROTOOPT);
		timeout=vsock_socket_connect_timeout(sock);
		if(option==SO_VM_SOCKETS_CONNECT_TIMEOUT_OLD){
			old_timeout.tv_sec=(long)(timeout/1000U);
			old_timeout.tv_usec=(long)((timeout%1000U)*1000U);
			data=&old_timeout;
			size=sizeof(old_timeout);
		}else{
			new_timeout.tv_sec=(int64_t)(timeout/1000U);
			new_timeout.tv_usec=(int64_t)((timeout%1000U)*1000U);
			data=&new_timeout;
			size=sizeof(new_timeout);
		}
		if(unlikely(!value||!length||*length<size||value->length<size))RET(EINVAL);
		if(socket_buffer_write(value,0,data,size)!=0)RET(EFAULT);
		*length=(socklen_t)size;
		return 0;
	}
	return unix_operations.getsockopt?
		unix_operations.getsockopt(sock,level,option,value,length):EOPNOTSUPP;
}

static int vsock_shutdown(socket*sock,int how){
	int r;
	if(vsock_transport_socket_present(sock))r=vsock_host_shutdown(sock,how);
	else if(unix_operations.shutdown)r=unix_operations.shutdown(sock,how);
	else return EOPNOTSUPP;
	if(r)return r;
	spinlock_lock(&sock->lock);
	sock->state=SOCKET_DISCONNECTING;
	spinlock_unlock(&sock->lock);
	return 0;
}

static int vsock_ioctl_write_int(
	uint64_t value,struct mm_struct*mm,int number,intn_t*result
){
	socket_buffer output={
		.mm=mm,
		.address=(uintn_t)value,
		.length=sizeof(number),
	};
	int r;
	if(unlikely(value>UINTN_MAX))RET(EFAULT);
	if((r=socket_buffer_write(&output,0,&number,sizeof(number)))!=0)return r;
	if(result)*result=0;
	return 0;
}

static int vsock_host_ioctl(
	vsock_transport_endpoint*endpoint,uint64_t action,uint64_t value,
	struct mm_struct*mm,intn_t*result
){
	const vsock_transport_ops*ops;
	size_t bytes=0;
	bool listener;
	int r=0;
	if(unlikely(!endpoint))RET(EINVAL);
	if(action!=SIOCINQ&&action!=SIOCOUTQ)RET(ENOTTY);
	spinlock_lock(&endpoint->lock);
	listener=endpoint->listener;
	ops=endpoint->ops;
	if(action==SIOCINQ)bytes=endpoint->queued_bytes;
	spinlock_unlock(&endpoint->lock);
	if(action==SIOCOUTQ&&(!ops||!ops->unsent_bytes))RET(EOPNOTSUPP);
	if(listener)RET(EINVAL);
	if(action==SIOCOUTQ&&(r=ops->unsent_bytes(endpoint,&bytes))!=0)return r;
	return vsock_ioctl_write_int(
		value,mm,(int)MIN(bytes,(size_t)INT_MAX),result
	);
}

static int vsock_ioctl(
	socket*sock,uint64_t action,uint64_t value,struct mm_struct*mm,
	intn_t*result
){
	vsock_transport_endpoint*endpoint=vsock_transport_socket_get(sock);
	int r;
	if(endpoint){
		r=vsock_host_ioctl(endpoint,action,value,mm,result);
		vsock_transport_endpoint_put(endpoint);
		return r;
	}
	if(action==SIOCINQ||action==SIOCOUTQ)RET(EOPNOTSUPP);
	if(unix_operations.ioctl)
		return unix_operations.ioctl(sock,action,value,mm,result);
	return ENOTTY;
}

static uint32_t vsock_poll(socket*sock,poll_table*table){
	vsock_transport_endpoint*endpoint=vsock_transport_socket_get(sock);
	uint32_t mask;
	bool listener=false;
	if(endpoint){
		spinlock_lock(&endpoint->lock);
		listener=endpoint->listener;
		spinlock_unlock(&endpoint->lock);
		mask=vsock_host_poll(sock,table);
		if(listener&&unix_operations.poll)
			mask|=unix_operations.poll(sock,table);
		vsock_transport_endpoint_put(endpoint);
		return mask;
	}
	return unix_operations.poll?unix_operations.poll(sock,table):POLLNVAL;
}

static void vsock_file_ref_changed(void){
	if(unix_operations.file_ref_changed)unix_operations.file_ref_changed();
}

static const socket_operations vsock_operations={
	.release=vsock_release,
	.bind=vsock_bind,
	.connect=vsock_connect,
	.socketpair=vsock_socketpair,
	.listen=vsock_listen,
	.accept=vsock_accept,
	.getname=vsock_getname,
	.sendmsg=vsock_sendmsg,
	.recvmsg=vsock_recvmsg,
	.setsockopt=vsock_setsockopt,
	.getsockopt=vsock_getsockopt,
	.shutdown=vsock_shutdown,
	.ioctl=vsock_ioctl,
	.poll=vsock_poll,
	.file_ref_changed=vsock_file_ref_changed,
};

static int vsock_family_create(socket*sock,int protocol){
	int r=vsock_create(sock,protocol);
	if(!r)sock->ops=&vsock_operations;
	return r;
}

static socket_family vsock_family={
	.family=AF_VSOCK,
	.create=vsock_family_create,
};

static void vsock_timer_init(void){
	int r;
	if(!(vsock_timer_task=task_create_kernel_ex(
		"vsock-timer",vsock_timer_worker,NULL,TASK_PRIORITY_DEFAULT,false
	))){
		log_warn("create VSOCK timer failed: %s",strerror(errno?:ENOMEM));
		return;
	}
	if((r=task_start(vsock_timer_task))!=0){
		log_warn("start VSOCK timer failed: %s",strerror(r));
		task_free(vsock_timer_task);
		vsock_timer_task=NULL;
	}
}
KERNEL_CONSTRUCTOR(vsock_timer_init);

REGISTER_SOCKET_FAMILY(vsock_family);
