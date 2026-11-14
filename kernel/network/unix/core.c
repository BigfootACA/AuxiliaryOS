/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Unix-domain sockets.
 */

#define TAG "unix"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<fcntl.h>
#include<list.h>
#include<sys/stat.h>
#include<sys/socket.h>
#include<sys/un.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/atomic.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/handoff.h>
#include<kernel/task/poll.h>
#include<kernel/task/sync.h>
#include<kernel/task/signal.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/fd.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/net/socket.h>
#include<kernel/security/subject.h>
#include<kernel/ns/capable.h>

#define UNIX_BUFFER_SIZE (64U*1024U)
#define UNIX_STREAM_CHUNK 4096U
#define UNIX_BACKLOG_MAX 128U
#define UNIX_RIGHTS_INFLIGHT_MAX (FD_MAX*16U)
#define UNIX_RIGHTS_USERS_MAX 64U
#define UNIX_RIGHTS_CHARGE 256U

typedef struct unix_endpoint unix_endpoint;
typedef struct unix_packet unix_packet;
typedef struct unix_rights_edge unix_rights_edge;

typedef struct unix_name{
	socket_address address;
	bool abstract;
	char path[UNIX_PATH_MAX+1];
}unix_name;

struct unix_packet{
	list node;
	size_t length;
	size_t offset;
	size_t charge;
	file**files;
	size_t file_count;
	unix_rights_edge*edges;
	size_t edge_count;
	struct ucred credentials;
	socket_address source;
	uid_t rights_owner;
	bool control_consumed;
	bool edges_linked;
	uint8_t data[];
};

struct unix_rights_edge{
	unix_rights_edge*next;
	unix_endpoint*from;
	unix_endpoint*to;
	file*fo;
};

struct unix_endpoint{
	atomic_t refs;
	spinlock lock;
	mutex receive_lock;
	wait_queue read_wait;
	wait_queue write_wait;
	wait_queue accept_wait;
	list_queue receive;
	list_queue pending;
	list pending_node;
	unix_endpoint*registry_next;
	unix_endpoint*peer;
	/* Pending connection owner; protected by unix_global_lock. */
	unix_endpoint*listener;
	file*bound_node;
	socket_address local;
	socket_address peer_name;
	struct ucred owner_credentials;
	struct ucred peer_credentials;
	struct security_identity security,peer_security;
	size_t queued_bytes;
	size_t rights_inflight;
	uint64_t rights_gc_live;
	uint64_t rights_gc_locked;
	uint64_t rights_gc_queue_locked;
	uint64_t rights_gc_done;
	unsigned backlog;
	int type;
	bool abstract;
	bool in_registry;
	bool bound;
	bool listening;
	bool connecting;
	bool closed;
	bool read_shutdown;
	bool write_shutdown;
	bool peer_write_closed;
	bool peer_closed;
	bool passcred;
	bool has_peer_credentials;
};

spinlock unix_global_lock=spinlock_initiator;
unix_endpoint*unix_registry;
unix_rights_edge*unix_rights_edges;
size_t unix_rights_inflight;
struct unix_rights_user {
	uid_t uid;
	size_t count;
};
static struct unix_rights_user unix_rights_users[UNIX_RIGHTS_USERS_MAX];
uint64_t unix_rights_generation;
bool unix_rights_gc_pending;
wait_queue unix_rights_gc_wait=
	wait_queue_initiator("unix-rights-gc");

struct ucred unix_current_credentials(void){
	task*t=task_current();
	// the effective ids, which SO_PEERCRED reports on Linux too
	return (struct ucred){.pid=t?(int32_t)t->tgid:0,.uid=t?t->euid:0,.gid=t?t->egid:0};
}

bool unix_credentials_claimable(const struct ucred*c){
	task*t=task_current();
	if (!t)
		return true;
	return (c->uid == t->uid || c->uid == t->euid || c->uid == t->suid ||
		task_capable(t, NS_CAP_SETUID)) &&
	       (c->gid == t->gid || c->gid == t->egid || c->gid == t->sgid ||
		task_capable(t, NS_CAP_SETGID));
}

void unix_address_unnamed(socket_address*address){
	struct sockaddr_un un={.sun_family=AF_UNIX};
	memzero(address,sizeof(*address));
	address->length=offsetof(struct sockaddr_un,sun_path);
	memcpy(address->data,&un,address->length);
}

int unix_address_parse(
	const socket_address*address,bool allow_unspec,unix_name*name
){
	struct sockaddr_un un;
	sa_family_t family;
	size_t offset=offsetof(struct sockaddr_un,sun_path),bytes,length;
	if(unlikely(!address||!name))RET(EINVAL);
	memzero(name,sizeof(*name));
	if(unlikely(address->length<sizeof(family)))RET(EINVAL);
	memcpy(&family,address->data,sizeof(family));
	if(allow_unspec&&family==AF_UNSPEC){
		name->address.length=sizeof(family);
		memcpy(name->address.data,&family,sizeof(family));
		return 0;
	}
	if(unlikely(family!=AF_UNIX))RET(EAFNOSUPPORT);
	if(unlikely(address->length<=offset))RET(EINVAL);
	bytes=address->length-offset;
	if(unlikely(bytes>UNIX_PATH_MAX))RET(EINVAL);
	memzero(&un,sizeof(un));
	memcpy(&un,address->data,address->length);
	if(un.sun_path[0]==0){
		name->abstract=true;
		name->address.length=address->length;
		memcpy(name->address.data,&un,address->length);
		return 0;
	}
	length=strnlen(un.sun_path,bytes);
	if(unlikely(length==0))RET(EINVAL);
	memcpy(name->path,un.sun_path,length);
	name->path[length]=0;
	if(length<UNIX_PATH_MAX)un.sun_path[length]=0;
	name->address.length=(socklen_t)(
		offset+length+(length<bytes?1:0)
	);
	memcpy(name->address.data,&un,name->address.length);
	return 0;
}

unix_endpoint*unix_get(unix_endpoint*endpoint){
	if(endpoint)atomic_inc(&endpoint->refs);
	return endpoint;
}

void unix_rights_schedule_locked(void){
	unix_rights_gc_pending=true;
	wait_queue_wake_one(&unix_rights_gc_wait);
}

void unix_rights_schedule(void){
	spinlock_lock(&unix_global_lock);
	if(unix_rights_edges)unix_rights_schedule_locked();
	spinlock_unlock(&unix_global_lock);
}

/* unix_global_lock must be held before the destination queue lock. */
void unix_rights_link_locked(
	unix_packet*packet,unix_endpoint*destination
){
	size_t i;
	if(!packet||!packet->edge_count)return;
	for(i=0;i<packet->edge_count;i++){
		packet->edges[i].from=destination;
		packet->edges[i].next=unix_rights_edges;
		unix_rights_edges=&packet->edges[i];
		packet->edges[i].to->rights_inflight++;
	}
	packet->edges_linked=true;
	unix_rights_schedule_locked();
}

void unix_rights_unlink_locked(unix_packet*packet){
	unix_rights_edge**at;
	size_t i;
	if(!packet||!packet->edges_linked)return;
	for(i=0;i<packet->edge_count;i++){
		for(
			at=&unix_rights_edges;*at&&*at!=&packet->edges[i];
			at=&(*at)->next
		);
		if(*at){
			*at=packet->edges[i].next;
			if(WARN_ON(!packet->edges[i].to->rights_inflight))
				packet->edges[i].to->rights_inflight=0;
			else packet->edges[i].to->rights_inflight--;
		}else WARN_ON(true);
		packet->edges[i].next=NULL;
		packet->edges[i].from=NULL;
	}
	packet->edges_linked=false;
	unix_rights_schedule_locked();
}

void unix_rights_unlink(unix_packet*packet){
	if(!packet||!packet->edges_linked)return;
	spinlock_lock(&unix_global_lock);
	unix_rights_unlink_locked(packet);
	spinlock_unlock(&unix_global_lock);
}

int unix_rights_account_owner(file *fo, uid_t owner)
{
	struct unix_rights_user *slot = NULL, *empty = NULL;
	size_t limit;

	if (unlikely(!fo))
		RET(EINVAL);
	limit = (size_t)MAX(fd_limit(), 1);
	if (limit > UNIX_RIGHTS_INFLIGHT_MAX)
		limit = UNIX_RIGHTS_INFLIGHT_MAX;
	spinlock_lock(&unix_global_lock);
	if (unix_rights_inflight >= UNIX_RIGHTS_INFLIGHT_MAX) {
		unix_rights_schedule_locked();
		spinlock_unlock(&unix_global_lock);
		RET(ETOOMANYREFS);
	}
	for (size_t i = 0; i < ARRAY_SIZE(unix_rights_users); i++) {
		if (unix_rights_users[i].count &&
		    unix_rights_users[i].uid == owner) {
			slot = &unix_rights_users[i];
			break;
		}
		if (!unix_rights_users[i].count && !empty)
			empty = &unix_rights_users[i];
	}
	if (!slot) {
		if (!empty) {
			unix_rights_schedule_locked();
			spinlock_unlock(&unix_global_lock);
			RET(ETOOMANYREFS);
		}
		slot = empty;
		slot->uid = owner;
	}
	if (slot->count >= limit) {
		unix_rights_schedule_locked();
		spinlock_unlock(&unix_global_lock);
		RET(ETOOMANYREFS);
	}
	unix_rights_inflight++;
	slot->count++;
	spinlock_unlock(&unix_global_lock);
	return 0;
}

int unix_rights_account(file *fo)
{
	return unix_rights_account_owner(fo, unix_current_credentials().uid);
}

void unix_rights_drop_owner(file *fo, uid_t owner)
{
	bool found = false;

	if (!fo)
		return;
	file_fd_unref(fo);
	spinlock_lock(&unix_global_lock);
	WARN_ON(!unix_rights_inflight);
	if (unix_rights_inflight)
		unix_rights_inflight--;
	for (size_t i = 0; i < ARRAY_SIZE(unix_rights_users); i++) {
		if (!unix_rights_users[i].count ||
		    unix_rights_users[i].uid != owner)
			continue;
		found = true;
		if (!--unix_rights_users[i].count)
			unix_rights_users[i].uid = 0;
		break;
	}
	WARN_ON(!found);
	spinlock_unlock(&unix_global_lock);
	file_unref(fo);
}

void unix_rights_drop(file *fo)
{
	unix_rights_drop_owner(fo, unix_current_credentials().uid);
}

void unix_packet_free(unix_packet*packet){
	size_t i;
	if(!packet)return;
	unix_rights_unlink(packet);
	for(i=0;i<packet->file_count;i++)
		unix_rights_drop_owner(packet->files[i],
				       packet->rights_owner);
	free(packet->files);
	free(packet->edges);
	free(packet);
}

static void unix_queue_splice(list_queue*to,list_queue*from){
	if(!to||!from||!from->head)return;
	if(to->tail){
		to->tail->next=from->head;
		from->head->prev=to->tail;
	}else to->head=from->head;
	to->tail=from->tail;
	to->count+=from->count;
	*from=(list_queue)list_queue_initiator;
}

static uint64_t unix_rights_next_generation_locked(void){
	unix_rights_edge*edge;
	uint64_t generation=++unix_rights_generation;
	if(likely(generation))return generation;
	for(edge=unix_rights_edges;edge;edge=edge->next){
		unix_endpoint*listener=edge->from->listener;
		edge->from->rights_gc_live=edge->to->rights_gc_live=0;
		edge->from->rights_gc_locked=edge->to->rights_gc_locked=0;
		edge->from->rights_gc_queue_locked=
			edge->to->rights_gc_queue_locked=0;
		edge->from->rights_gc_done=edge->to->rights_gc_done=0;
		if(listener){
			listener->rights_gc_live=0;
			listener->rights_gc_locked=0;
			listener->rights_gc_queue_locked=0;
			listener->rights_gc_done=0;
		}
	}
	return unix_rights_generation=1;
}

static unix_endpoint*unix_rights_receiver_locked(unix_rights_edge*edge){
	unix_endpoint*receiver=edge?edge->from:NULL;
	return receiver&&receiver->listener?receiver->listener:receiver;
}

/*
 * Collect sockets reachable only through SCM_RIGHTS references. The graph is
 * receiver -> passed socket; an external file reference is a root and keeps
 * every descriptor queued behind that socket alive. Candidate receive locks
 * are acquired with trylock while the graph lock is held, so recvmsg never
 * waits on the graph lock behind a collector waiting for recvmsg.
 */
static bool unix_rights_gc_collect(void){
	list_queue garbage=list_queue_initiator;
	unix_rights_edge*edge;
	uint64_t generation;
	list*node,*next;
	bool changed,busy=false;

	spinlock_lock(&unix_global_lock);
	if(!unix_rights_edges){
		spinlock_unlock(&unix_global_lock);
		return true;
	}
	generation=unix_rights_next_generation_locked();

	for(edge=unix_rights_edges;edge;edge=edge->next){
		unix_endpoint*receiver=unix_rights_receiver_locked(edge);
		if(file_ref_count(edge->fo)>(int)edge->to->rights_inflight)
			edge->to->rights_gc_live=generation;
		if(receiver&&!receiver->rights_inflight)
			receiver->rights_gc_live=generation;
	}
	do{
		changed=false;
		for(edge=unix_rights_edges;edge;edge=edge->next){
			unix_endpoint*receiver=unix_rights_receiver_locked(edge);
			if(
				!receiver||receiver->rights_gc_live!=generation||
				edge->to->rights_gc_live==generation
			)continue;
			edge->to->rights_gc_live=generation;
			changed=true;
		}
	}while(changed);

	for(edge=unix_rights_edges;edge;edge=edge->next){
		unix_endpoint*receiver=unix_rights_receiver_locked(edge);
		unix_endpoint*endpoint=edge->from;
		if(
			!receiver||receiver->rights_gc_live==generation||
			endpoint->rights_gc_locked==generation
		)continue;
		if(mutex_trylock(&endpoint->receive_lock)!=0){
			busy=true;
			break;
		}
		endpoint->rights_gc_locked=generation;
	}
	if(busy)goto unlock_candidates;

	for(edge=unix_rights_edges;edge;edge=edge->next){
		unix_endpoint*receiver=unix_rights_receiver_locked(edge);
		unix_endpoint*endpoint=edge->from;
		if(
			!receiver||receiver->rights_gc_live==generation||
			endpoint->rights_gc_queue_locked==generation
		)continue;
		if(spinlock_trylock(&endpoint->lock)!=0){
			busy=true;
			break;
		}
		endpoint->rights_gc_queue_locked=generation;
	}
	if(busy)goto unlock_queue_candidates;

	for(edge=unix_rights_edges;edge;edge=edge->next){
		unix_endpoint*receiver=unix_rights_receiver_locked(edge);
		unix_endpoint*endpoint=edge->from;
		if(
			!receiver||receiver->rights_gc_live==generation||
			endpoint->rights_gc_done==generation
		)continue;
		endpoint->rights_gc_done=generation;
		unix_queue_splice(&garbage,&endpoint->receive);
		endpoint->queued_bytes=0;
		wait_queue_wake_all(&endpoint->write_wait);
	}

	unlock_queue_candidates:
	for(edge=unix_rights_edges;edge;edge=edge->next){
		unix_endpoint*endpoint=edge->from;
		if(endpoint->rights_gc_queue_locked!=generation)continue;
		endpoint->rights_gc_queue_locked=0;
		spinlock_unlock(&endpoint->lock);
	}
	unlock_candidates:
	for(edge=unix_rights_edges;edge;edge=edge->next){
		unix_endpoint*endpoint=edge->from;
		if(endpoint->rights_gc_locked!=generation)continue;
		endpoint->rights_gc_locked=0;
		mutex_unlock(&endpoint->receive_lock);
	}
	if(busy){
		unix_rights_schedule_locked();
		spinlock_unlock(&unix_global_lock);
		return false;
	}

	for(node=garbage.head;node;node=next){
		next=node->next;
		container_val(packet,node,unix_packet,node);
		unix_rights_unlink_locked(packet);
	}
	spinlock_unlock(&unix_global_lock);
	while((node=list_queue_pop(&garbage))){
		container_val(packet,node,unix_packet,node);
		unix_packet_free(packet);
	}
	return true;
}

static int unix_rights_gc_worker(void*arg){
	(void)arg;
	for(;;){
		spinlock_lock(&unix_global_lock);
		while(!unix_rights_gc_pending){
			if(sched_handoff_wait(
				&unix_rights_gc_wait,&unix_global_lock,NULL,0
			)!=0){
				spinlock_unlock(&unix_global_lock);
				task_yield();
				spinlock_lock(&unix_global_lock);
			}
		}
		unix_rights_gc_pending=false;
		spinlock_unlock(&unix_global_lock);
		if(!unix_rights_gc_collect())task_msleep(1);
	}
	return 0;
}

static void unix_rights_gc_init(void){
	task*worker=task_create_kernel("unix-rights-gc",unix_rights_gc_worker,NULL);
	int r;
	if(unlikely(!worker)){
		log_warn("create SCM_RIGHTS collector failed: %s",strerror(errno?:ENOMEM));
		return;
	}
	if(unlikely((r=task_start(worker))!=0)){
		log_warn("start SCM_RIGHTS collector failed: %s",strerror(r));
		task_free(worker);
	}
}
KERNEL_CONSTRUCTOR(unix_rights_gc_init);
