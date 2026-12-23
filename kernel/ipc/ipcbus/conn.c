/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS connections: one receive queue and pool each
 *
 * A message goes in in three steps. Space is reserved under the conn lock,
 * filled with no lock held, since the copy from the sender can fault, and
 * then queued under the lock again, unless the receiver went away while it
 * was being written. Taking it out is ipcbus_recv, which also installs the
 * descriptors it carries in the receiver.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"
#include<kernel/task/handoff.h>
#include<kernel/ns/capable.h>

unsigned ipcbus_alive_conns;
#ifdef CONFIG_FULL_SELFTEST
void(*ipcbus_conn_reserve_test_hook)(ipcbus_conn*conn,unsigned phase);
void(*ipcbus_conn_recv_test_hook)(ipcbus_conn*conn,unsigned phase);
#endif
static uint64_t last_id;

#define IPCBUS_SHUTDOWN_RECV_WAIT_MS 1000U

static bool live_has_cred(const perm_cred*live,const perm_cred*stamp);

void ipcbus_cred_bound(const perm_cred*current,const perm_cred*ceiling,perm_cred*out){
	perm_cred source=*current;
	*out=source;
	if(!ceiling)return;
	if(source.uid!=ceiling->uid){out->uid=UINT32_MAX;out->invalid|=PERM_CRED_UID_INVALID;}
	if(!perm_cred_in_group(ceiling,source.gid)){
		out->gid=UINT32_MAX;out->invalid|=PERM_CRED_GID_INVALID;
	}
	if(source.ruid!=ceiling->ruid){out->ruid=UINT32_MAX;out->invalid|=PERM_CRED_RUID_INVALID;}
	if(source.rgid!=ceiling->rgid){out->rgid=UINT32_MAX;out->invalid|=PERM_CRED_RGID_INVALID;}
	out->caps&=ceiling->caps;
	out->permitted&=ceiling->permitted;
	out->service_grants&=ceiling->service_grants;
	out->ngroups=0;
	for(uint32_t i=0;i<source.ngroups&&out->ngroups<TASK_NGROUPS;i++)
		if(perm_cred_in_group(ceiling,source.groups[i]))
			out->groups[out->ngroups++]=source.groups[i];
	if(source.role!=ceiling->role||strcmp(source.role_unit,ceiling->role_unit)){
		out->role=AUX_ROLE_NONE;
		out->role_unit[0]=0;
		out->service_grants=0;
	}
}

void ipcbus_cred_invalid(perm_cred*out){
	*out=(perm_cred){.uid=UINT32_MAX,.gid=UINT32_MAX,
		.ruid=UINT32_MAX,.rgid=UINT32_MAX,
		.invalid=PERM_CRED_UID_INVALID|PERM_CRED_GID_INVALID|
			PERM_CRED_RUID_INVALID|PERM_CRED_RGID_INVALID};
}

bool ipcbus_conn_cred_bound_locked(const ipcbus_conn*conn,const perm_cred*current,
	perm_cred*out){
	if(conn->ceiling_pending){
		ipcbus_cred_invalid(out);
		return false;
	}
	ipcbus_cred_bound(current,&conn->ceiling,out);
	return true;
}

bool ipcbus_conn_cred_bound(ipcbus_conn*conn,const perm_cred*current,
	perm_cred*out){
	bool bound;
	if(!conn||!current||!out)return false;
	spinlock_lock(&conn->lock);
	bound=ipcbus_conn_cred_bound_locked(conn,current,out);
	spinlock_unlock(&conn->lock);
	return bound;
}

bool ipcbus_conn_cred_live(ipcbus_conn*conn,const perm_cred*current){
	perm_cred ceiling;
	if(!conn||!current)return false;
	spinlock_lock(&conn->lock);
	if(conn->ceiling_pending){
		spinlock_unlock(&conn->lock);
		return false;
	}
	ceiling=conn->ceiling;
	spinlock_unlock(&conn->lock);
	return conn->kernel||live_has_cred(current,&ceiling);
}

/*
 * The pinned pool bytes each unprivileged user holds, as a bus pins up
 * to 4 MiB of contiguous memory nothing else counts: a user opening a
 * thousand would hold gigabytes. A small fixed table, as the names' is.
 */
static spinlock pool_charge_lock=spinlock_initiator;
static struct{uint32_t uid;uint64_t bytes;}pool_charges[IPCBUS_ENTRY_USERS];

// charge pinned bytes to the current task's user
static int pool_charge(uint32_t size, uint32_t *uid, bool *charged)
{
	task*t=task_current();
	typeof(pool_charges[0])*slot=NULL,*free_slot=NULL;
	int r=0;
	*uid=t&&t->mm?t->euid:0;
	*charged = false;
	if (!t || !t->mm || task_capable_noaudit(t, NS_CAP_SYS_RESOURCE))
		return 0;
	spinlock_lock(&pool_charge_lock);
	for(size_t i=0;i<IPCBUS_ENTRY_USERS&&!slot;i++){
		if(pool_charges[i].bytes&&pool_charges[i].uid==*uid)slot=&pool_charges[i];
		else if(!pool_charges[i].bytes&&!free_slot)free_slot=&pool_charges[i];
	}
	if(!slot&&(slot=free_slot))slot->uid=*uid;
	if(!slot)r=ENOSPC;
	else if(slot->bytes+size>IPCBUS_POOL_UID_MAX)r=EDQUOT;
	else {
		slot->bytes += size;
		*charged = true;
	}
	spinlock_unlock(&pool_charge_lock);
	if(r)*uid=0;
	return r;
}

static void pool_uncharge(uint32_t uid,uint32_t size){
	if (!size)
		return;
	spinlock_lock(&pool_charge_lock);
	for(size_t i=0;i<IPCBUS_ENTRY_USERS;i++)if(pool_charges[i].bytes&&pool_charges[i].uid==uid){
		if(!WARN_ON(pool_charges[i].bytes<size))pool_charges[i].bytes-=size;
		break;
	}
	spinlock_unlock(&pool_charge_lock);
}

ipcbus_conn*ipcbus_conn_new(uint32_t pool_size,bool kernel,int*error){
	ipcbus_conn*conn;
	task*t=task_current();
	bool charged = false;
	int r;
	if(!(conn=zalloc(sizeof(*conn)))){
		*error=ENOMEM;
		return NULL;
	}
	// counted before it is pinned, against whoever opens it, the kernel's own not
	conn->pool_charged=pool_size?:IPCBUS_POOL_DEFAULT;
	r = kernel ? 0 : pool_charge(conn->pool_charged, &conn->pool_uid, &charged);
	if (r) {
		free(conn);
		*error=r;
		return NULL;
	}
	if(!kernel&&t)conn->pool_gid=t->egid;
	if (!charged)
		conn->pool_charged = 0;
	// the table never grows, so give it room for a busy server up front
	if((r=ipcbus_pool_init(&conn->pool,pool_size))||(r=hashmap_init(&conn->calls,64))){
		ipcbus_pool_fini(&conn->pool);
		pool_uncharge(conn->pool_uid,conn->pool_charged);
		free(conn);
		*error=r;
		return NULL;
	}
	conn->lock=(spinlock)spinlock_initiator;
	mutex_init(&conn->recv_lock,"ipcbus-recv");
	conn->rq=wait_queue_initiator("ipcbus-recv");
	conn->queue=list_queue_initiator;
	conn->watches=list_queue_initiator;
	conn->shutdown_trash=list_queue_initiator;
	conn->shutdown_calls=list_queue_initiator;
	conn->shutdown_watches=list_queue_initiator;
	conn->anchors=list_queue_initiator;
	conn->reservations=list_queue_initiator;
	conn->leases=list_queue_initiator;
	conn->refs=1;
	conn->id=__atomic_add_fetch(&last_id,1,__ATOMIC_RELAXED);
	conn->kernel=kernel;
	if(!kernel)perm_cred_current(&conn->ceiling);
	r=security_blob_alloc(SECURITY_BLOB_IPCBUS_CONN,&conn->lsm_security);
	if(!r)r=security_ipcbus_conn_alloc(conn);
	if(r){
		security_ipcbus_conn_free(conn);
		security_blob_free(conn->lsm_security);
		pool_uncharge(conn->pool_uid,conn->pool_charged);
		ipcbus_pool_fini(&conn->pool);hashmap_free(&conn->calls);free(conn);
		*error=r;return NULL;
	}
	ipcbus_path_register(conn);
	__atomic_add_fetch(&ipcbus_alive_conns,1,__ATOMIC_RELAXED);
	return conn;
}

ipcbus_conn*ipcbus_conn_get(ipcbus_conn*conn){
	if(conn)__atomic_add_fetch(&conn->refs,1,__ATOMIC_RELAXED);
	return conn;
}

void ipcbus_conn_put(ipcbus_conn*conn){
	if(!conn||__atomic_sub_fetch(&conn->refs,1,__ATOMIC_ACQ_REL))return;
	security_ipcbus_conn_free(conn);
	security_blob_free(conn->lsm_security);
	ipcbus_path_unregister(conn);
	// what a kernel connection was given and never released still holds descriptors
	for(uint32_t i=0;i<conn->pool.ndesc;i++){
		ipcbus_desc*d=&conn->pool.desc[i];
		if(d->nfiles){
			ipcbus_files_put(d->files,d->nfiles);
			ipcbus_files_uncharge(d->files_uid,d->nfiles);
			d->nfiles=0;
		}
		if(d->entry){
			ipcbus_entry_put(d->entry);
			d->entry=NULL;
		}
		if(d->sub_ref){
			ipcbus_sub_put(d->sub_ref);
			d->sub_ref=NULL;
		}
		if(d->method_ref){
			ipcbus_method_put(d->method_ref);
			d->method_ref=NULL;
		}
	}
	pool_uncharge(conn->pool_uid,conn->pool_charged);
	ipcbus_pool_fini(&conn->pool);
	hashmap_free(&conn->calls);
	free(conn);
	__atomic_sub_fetch(&ipcbus_alive_conns,1,__ATOMIC_RELAXED);
}

ipcbus_conn*ipcbus_conn_from_file(file*fo){
	if(!fo||fo->ops!=&ipcbus_bus_ops)return NULL;
	return fo->private;
}

void ipcbus_conn_queue_locked(ipcbus_conn*conn,ipcbus_qnode*q){
	list_queue_push(&conn->queue,&q->node);
	q->queued=true;
	wait_queue_wake(&conn->rq);
}

bool ipcbus_entry_sensitive(const ipcbus_entry*entry){
	return entry&&(ipcbus_path_under(entry,"/kernel/sensor",sizeof("/kernel/sensor")-1)||
		!strcmp(entry->key,"/kernel/uevent"));
}

void ipcbus_conn_discard_locked(ipcbus_conn*conn,ipcbus_desc*d,list_queue*trash){
	ipcbus_pending*p=d->pending;
	/* A denied descriptor must not leave stale bytes in a mapped pool. */
	explicit_bzero(conn->pool.base+d->off,d->size);
	if(d->q.queued){
		list_queue_remove(&conn->queue,&d->q.node);
		d->q.queued=false;
	}
	if(d->sub){
		d->sub->queued--;
		d->sub=NULL;
	}
	d->method=NULL;
	if(p){
		if(p->call_desc==d)p->call_desc=NULL;
		if(p->reply_desc==d)p->reply_desc=NULL;
	}
	// still reserved, so the space is not reused before the flush
	d->state=IPCBUS_DESC_FILL;
	list_queue_push(trash,&d->q.node);
}

void ipcbus_conn_discard_ctl_locked(ipcbus_conn*conn,ipcbus_qnode*q,list_queue*trash){
	if(!q->queued)return;
	list_queue_remove(&conn->queue,&q->node);
	q->queued=false;
	// a subscription's record holds nothing, a REPLY record holds its call
	if(q->kind==IPCBUS_Q_REPLY||q->kind==IPCBUS_Q_CANCEL)list_queue_push(trash,&q->node);
}

void ipcbus_conn_flush(ipcbus_conn*conn,list_queue*trash){
	list_queue space=list_queue_initiator;
	list*l;
	while((l=list_queue_pop(trash))){
		ipcbus_qnode*q=container_of(l,ipcbus_qnode,node);
		if(q->kind==IPCBUS_Q_REPLY){
			ipcbus_pending_put(container_of(q,ipcbus_pending,ctl));
			continue;
		}
		if(q->kind==IPCBUS_Q_CANCEL){
			ipcbus_pending_put(container_of(q,ipcbus_pending,cancel_ctl));
			continue;
		}
		ipcbus_desc*d=container_of(q,ipcbus_desc,q);
		ipcbus_files_put(d->files,d->nfiles);
		ipcbus_files_uncharge(d->files_uid,d->nfiles);
		free(d->files);
		d->files=NULL;
		d->nfiles=0;
		if(d->pending){
			ipcbus_pending*p=d->pending;
			d->pending=NULL;
			ipcbus_pending_put(p);
		}
		if(d->entry){
			ipcbus_entry_put(d->entry);
			d->entry=NULL;
		}
		if(d->sub_ref){
			ipcbus_sub_put(d->sub_ref);
			d->sub_ref=NULL;
		}
		if(d->method_ref){
			ipcbus_method_put(d->method_ref);
			d->method_ref=NULL;
		}
		list_queue_push(&space,&d->q.node);
	}
	if(list_queue_empty(&space))return;
	spinlock_lock(&conn->lock);
	while((l=list_queue_pop(&space)))
		ipcbus_pool_free_locked(&conn->pool,container_of(container_of(l,ipcbus_qnode,node),ipcbus_desc,q));
	spinlock_unlock(&conn->lock);
}

int ipcbus_conn_reserve_locked(ipcbus_conn*conn,const ipcbus_msg*msg,ipcbus_desc**out){
	uint32_t size=ipcbus_msg_size(msg->data.len,msg->nfiles,msg->about?msg->about->keylen:0);
	ipcbus_desc*d;
	cgroup*sender_cgroup=msg->who.cgroup?cgroup_get(msg->who.cgroup):NULL;
	int r;
#ifdef CONFIG_FULL_SELFTEST
	void(*reserve_test_hook)(ipcbus_conn*,unsigned)=ipcbus_conn_reserve_test_hook;
#endif
	*out=NULL;
	if (conn->next_descriptor_identity == UINT64_MAX) {
		cgroup_put(sender_cgroup);
		return EOVERFLOW;
	}
	if(conn->closed){cgroup_put(sender_cgroup);return EPIPE;}
	if(!size||size>conn->pool.size/2){cgroup_put(sender_cgroup);return EMSGSIZE;}
	if(!(d=ipcbus_pool_alloc_locked(&conn->pool,size))){cgroup_put(sender_cgroup);return ENOBUFS;}
	d->cgroup=sender_cgroup;
	d->identity = ++conn->next_descriptor_identity;
	/*
	 * A call from another user than the server's takes no
	 * more than its share: one caller sending faster than its server reads
	 * would else leave every other caller ENOBUFS.
	 */
	if ((msg->type == IPCBUS_MSG_CALL || msg->type == IPCBUS_MSG_SET) &&
	    !conn->kernel && msg->who.pid > 0 && msg->who.uid != conn->pool_uid) {
		r = ipcbus_pool_share_locked(&conn->pool, d, msg->who.uid);
		if (r) {
			ipcbus_pool_free_locked(&conn->pool, d);
			return r;
		}
	}
	if(conn->fair_calls&&msg->who.tgid>0&&(msg->type==IPCBUS_MSG_CALL||msg->type==IPCBUS_MSG_SET)&&
		(r=ipcbus_pool_process_locked(&conn->pool,d,msg->who.tgid))){
		ipcbus_pool_free_locked(&conn->pool,d);
		return r;
	}
	d->type=(uint8_t)msg->type;
#ifdef CONFIG_FULL_SELFTEST
	if(msg->about){
		assert(spinlock_locked(&conn->lock));
		if(reserve_test_hook)reserve_test_hook(conn,0);
	}
#endif
	d->entry=msg->about?ipcbus_entry_ref((ipcbus_entry*)msg->about):NULL;
#ifdef CONFIG_FULL_SELFTEST
	if(msg->about&&reserve_test_hook){
		assert(spinlock_locked(&conn->lock));
		reserve_test_hook(conn,1);
	}
#endif
	d->caller_pid=msg->who.pid;
	d->caller_start_ns=msg->who.start_ns;
	d->caller_bus=msg->who.bus;
	d->caller_uid=msg->who.uid;
	d->caller_gid=msg->who.gid;
	d->caller_ruid=msg->who.ruid;
	d->caller_rgid=msg->who.rgid;
	d->caller_service_grants=msg->who.service_grants;
	d->caller_caps=msg->who.caps;
	d->caller_permitted=msg->who.permitted;
	d->caller_invalid=msg->who.invalid;
	d->caller_role=msg->who.role;
	strlcpy(d->caller_role_unit,msg->who.role_unit,sizeof(d->caller_role_unit));
	d->secret=(msg->flags&IPCBUS_MSGF_SECRET)!=0;
	d->cookie=msg->cookie;
	*out=d;
	return 0;
}

/*
 * Write a reserved message, with no lock held. copy, when given, is the
 * payload already in kernel memory: one sender's bytes are read from its
 * memory once however many subscribers get them. The descriptors follow
 * with ipcbus_conn_attach, once the payload has been checked.
 */
int ipcbus_conn_fill(ipcbus_conn*conn,ipcbus_desc*d,const ipcbus_msg*msg,const void*copy){
	struct ipcbus_msg_hdr hdr;
	uint8_t*at=conn->pool.base+d->off;
	int r;
	size_t fds_bytes=round_up((size_t)msg->nfiles*sizeof(int32_t),8);
	size_t name_bytes=msg->about?round_up(msg->about->keylen,(size_t)8):0;
	memzero(&hdr,sizeof(hdr));
	hdr.type=msg->type;
	hdr.flags=(msg->flags&~IPCBUS_MSGF_ADMIN)|(ipcbus_sender_full_admin(&msg->who,NS_CAP_SYS_ADMIN)?IPCBUS_MSGF_ADMIN:0);
	hdr.size=d->size;
	hdr.bus=msg->who.bus;
	hdr.cookie=msg->cookie;
	hdr.call_id=msg->call_id;
	hdr.seq=msg->seq;
	hdr.pid=msg->who.pid;
	hdr.tgid=msg->who.tgid;
	hdr.sid=msg->who.sid;
	/* start_ns stays kernel-private; live checks use d/pending metadata. */
	hdr.uid=msg->who.uid;
	hdr.gid=msg->who.gid;
	hdr.ruid=msg->who.ruid;
	hdr.ngroups=msg->who.ngroups;
	memcpy(hdr.groups,msg->who.groups,sizeof(hdr.groups));
	hdr.role=msg->who.role;
	strlcpy(hdr.role_unit,msg->who.role_unit,sizeof(hdr.role_unit));
	hdr.caps=msg->who.initial_user_namespace?msg->who.caps:0;
	hdr.status=msg->status;
	hdr.fds_off=sizeof(hdr);
	hdr.payload_off=(uint32_t)(sizeof(hdr)+fds_bytes+name_bytes);
	/* A lazy getter may refresh the payload to a length past the block
	 * this descriptor reserved for the original message. */
	if(hdr.payload_off>d->size||msg->data.len>d->size-hdr.payload_off)
		{r=EMSGSIZE;goto out;}
	d->payload_off=hdr.payload_off;
	hdr.payload_len=(uint32_t)msg->data.len;
	hdr.nfds=msg->nfiles;
	hdr.handle=ipcbus_pool_handle(&conn->pool,d);
	hdr.identity = d->identity;
	if(msg->nfiles)memset(at+hdr.fds_off,0xFF,fds_bytes);
	if(msg->about){
		// the key is "path\0name\0" already
		hdr.name_off=(uint16_t)(sizeof(hdr)+fds_bytes);
		hdr.name_len=(uint16_t)msg->about->keylen;
		hdr.kind=msg->about->kind;
		memcpy(at+hdr.name_off,msg->about->key,msg->about->keylen);
	}
	memcpy(at,&hdr,sizeof(hdr));
	if(!msg->data.len){
		r=0;
		goto out;
	}
	if(copy){
		memcpy(at+hdr.payload_off,copy,msg->data.len);
		r=0;
	}else r=ipcbus_src_read(&msg->data,0,at+hdr.payload_off,msg->data.len);
out:
	return r;
}

/*
 * Where a filled message's payload is, in the kernel's view of the pool:
 * from what the kernel kept, not the header in the pool, which is the
 * receiver's memory too, as nothing here trusts what is read back from it.
 */
uint8_t*ipcbus_conn_payload(ipcbus_conn*conn,ipcbus_desc*d){
	return conn->pool.base+d->off+d->payload_off;
}

/*
 * Give a filled message its own in-flight references to the checked
 * descriptors. A process takes them into its table as it receives the
 * message; kernel code has no table, and reads them off the message with
 * ipcbus_kconn_file until it releases it.
 */
int ipcbus_conn_attach(ipcbus_conn*conn,ipcbus_desc*d,file*const*files,uint16_t nfiles){
	int r;
	(void)conn;
	if(!nfiles)return 0;
	d->files_uid=ipcbus_files_sender();
	if((r=ipcbus_files_charge(d->files_uid,nfiles)))return r;
	if((r=ipcbus_files_dup(files,nfiles,&d->files))){
		ipcbus_files_uncharge(d->files_uid,nfiles);
		return r;
	}
	d->nfiles=nfiles;
	return 0;
}

/*
 * Queue a filled message, or drop it when the copy failed or the receiver
 * went away meanwhile. Returns 0 once it is queued.
 */
int ipcbus_conn_commit(ipcbus_conn*conn,ipcbus_desc*d,int error){
	list_queue trash=list_queue_initiator;
	spinlock_lock(&conn->lock);
	if(!error&&conn->closed)error=EPIPE;
	if(!error&&d->sub&&d->sub->dead)error=EPIPE;
	// m->dead is set under this lock, the method's bus being conn
	if(!error&&d->method&&d->method->dead)error=EPIPE;
	if(error)ipcbus_conn_discard_locked(conn,d,&trash);
	else{
		d->state=IPCBUS_DESC_QUEUED;
		ipcbus_conn_queue_locked(conn,&d->q);
		// a change reported from now on goes behind it
		if(d->sub)d->sub->sent++;
	}
	spinlock_unlock(&conn->lock);
	ipcbus_conn_flush(conn,&trash);
	return error;
}

void ipcbus_conn_drop(ipcbus_conn*conn,ipcbus_desc*d){
	list_queue trash=list_queue_initiator;
	spinlock_lock(&conn->lock);
	ipcbus_conn_discard_locked(conn,d,&trash);
	spinlock_unlock(&conn->lock);
	ipcbus_conn_flush(conn,&trash);
}

int ipcbus_conn_spill(ipcbus_conn*conn,const ipcbus_msg*msg,const void*copy,ipcbus_desc**out){
	ipcbus_desc*d;
	int r;
	*out=NULL;
	spinlock_lock(&conn->lock);
	r=ipcbus_conn_reserve_locked(conn,msg,&d);
	spinlock_unlock(&conn->lock);
	if(r)return r;
	if((r=ipcbus_conn_fill(conn,d,msg,copy))){
		ipcbus_conn_drop(conn,d);
		return r;
	}
	*out=d;
	return 0;
}

uint32_t ipcbus_conn_give(ipcbus_conn*conn,ipcbus_desc*d){
	uint32_t handle;
	spinlock_lock(&conn->lock);
	d->state=IPCBUS_DESC_HELD;
	handle=ipcbus_pool_handle(&conn->pool,d);
	spinlock_unlock(&conn->lock);
	return handle;
}

void ipcbus_kwatch_put(ipcbus_kwatch*w){
	if(!w||__atomic_sub_fetch(&w->refs,1,__ATOMIC_ACQ_REL))return;
	ipcbus_conn_put(w->conn);
	free(w);
}

// each watch told once, with no lock held, unless cancelled before it begins
static void fire_watches(ipcbus_conn*conn,list_queue*watches){
	list*l;
	while((l=list_queue_pop(watches))){
		ipcbus_kwatch*w=container_of(l,ipcbus_kwatch,node);
		bool fire;
		spinlock_lock(&conn->lock);
		if((fire=!w->cancelled))w->running=task_current();
		spinlock_unlock(&conn->lock);
		if(fire){
			w->gone(conn->id,w->priv);
			spinlock_lock(&conn->lock);
			w->running=NULL;
			wait_queue_wake_all(&w->idle);
			spinlock_unlock(&conn->lock);
		}
		ipcbus_kwatch_put(w);
	}
}

bool ipcbus_conn_shutdown_begin(ipcbus_conn*conn){
	list*l;
	spinlock_lock(&conn->lock);
	if(conn->closed){
		spinlock_unlock(&conn->lock);
		return false;
	}
	__atomic_store_n(&conn->closed,true,__ATOMIC_RELEASE);
	// the list's reference goes with each watch to fire_watches
	conn->shutdown_watches=conn->watches;
	conn->watches=list_queue_initiator;
	for(l=conn->shutdown_watches.head;l;l=list_next(l))
		container_of(l,ipcbus_kwatch,node)->listed=false;
	while((l=conn->queue.head)){
		ipcbus_qnode*q=container_of(l,ipcbus_qnode,node);
		if(q->kind==IPCBUS_Q_DESC)ipcbus_conn_discard_locked(conn,container_of(q,ipcbus_desc,q),&conn->shutdown_trash);
		else ipcbus_conn_discard_ctl_locked(conn,q,&conn->shutdown_trash);
	}
	// every call still waiting for this bus to answer it fails
	for(size_t i=0;i<conn->calls.nbuckets;i++){
		for(l=conn->calls.buckets[i];l;){
			list*next=list_next(l);
			ipcbus_pending*p=container_of(l,ipcbus_pending,snode);
			p->in_server=false;
			list_queue_push(&conn->shutdown_calls,&p->snode);
			l=next;
		}
		conn->calls.buckets[i]=NULL;
	}
	conn->calls.count=0;
	conn->ncalls=0;
	spinlock_unlock(&conn->lock);
	return true;
}

void ipcbus_conn_shutdown_finish(ipcbus_conn*conn){
	list*l;
	int r;
	for(;;){
		spinlock_lock(&conn->lock);
		if(!conn->closed||conn->shutdown_complete){
			spinlock_unlock(&conn->lock);
			return;
		}
		if(conn->shutdown_finishing){
			/* Hand the retry to the current finisher if its wait times out. */
			conn->shutdown_deferred=true;
			spinlock_unlock(&conn->lock);
			return;
		}
		conn->shutdown_finishing=true;
		conn->shutdown_deferred=false;
		spinlock_unlock(&conn->lock);
		wait_queue_wake(&conn->rq);
		r=mutex_lock_uninterruptible_timeout(&conn->recv_lock,IPCBUS_SHUTDOWN_RECV_WAIT_MS);
		if(!r)break;
		spinlock_lock(&conn->lock);
		conn->shutdown_finishing=false;
		bool retry=conn->shutdown_deferred;
		conn->shutdown_deferred=false;
		spinlock_unlock(&conn->lock);
		if(!retry)return;
	}
	spinlock_lock(&conn->lock);
	/* Received handles are no longer on queue, but still own object refs. */
	for(uint32_t i=0;i<conn->pool.ndesc;i++){
		ipcbus_desc*d=&conn->pool.desc[i];
		if(d->state!=IPCBUS_DESC_RECV&&d->state!=IPCBUS_DESC_CHECK&&
			d->state!=IPCBUS_DESC_HELD)continue;
		d->state=IPCBUS_DESC_FILL;
		list_queue_push(&conn->shutdown_trash,&d->q.node);
	}
	spinlock_unlock(&conn->lock);
	ipcbus_conn_flush(conn,&conn->shutdown_trash);
	while((l=list_queue_pop(&conn->shutdown_calls)))
		ipcbus_pending_fail(container_of(l,ipcbus_pending,snode),ECONNRESET);
	mutex_unlock(&conn->recv_lock);
	ipcbus_path_disconnect(conn);
	fire_watches(conn,&conn->shutdown_watches);
	spinlock_lock(&conn->lock);
	conn->shutdown_deferred=false;
	conn->shutdown_finishing=false;
	conn->shutdown_complete=true;
	spinlock_unlock(&conn->lock);
}

void ipcbus_conn_shutdown(ipcbus_conn*conn){
	if(!ipcbus_conn_shutdown_begin(conn))return;
	ipcbus_conn_shutdown_finish(conn);
}

static void emit(struct ipcbus_recv_ent*ent,uint32_t type,uint64_t cookie,int64_t arg){
	*ent=(struct ipcbus_recv_ent){.type=type,.off=IPCBUS_OFF_NONE,.cookie=cookie,.arg=arg};
}

// whether the receiver still has the ids a subscription was made with
static bool same_subscriber(const perm_cred*sub,const perm_cred*caller){
	if(sub->uid!=caller->uid||sub->gid!=caller->gid||
		sub->ruid!=caller->ruid||sub->rgid!=caller->rgid||
		sub->invalid!=caller->invalid||
		(sub->caps&~caller->caps)||sub->role!=caller->role||
		strcmp(sub->role_unit,caller->role_unit)||
		(sub->permitted&~caller->permitted)||
		(sub->service_grants&~caller->service_grants))
		return false;
	for(uint32_t i=0;i<sub->ngroups;i++)if(!perm_cred_in_group(caller,sub->groups[i]))return false;
	return true;
}

static bool live_has_cred(const perm_cred*live,const perm_cred*stamp){
	if(!live||!stamp||live->uid!=stamp->uid||live->gid!=stamp->gid||
		live->ruid!=stamp->ruid||live->rgid!=stamp->rgid||
		live->invalid!=stamp->invalid||
		(live->caps&stamp->caps)!=stamp->caps||live->role!=stamp->role||
		strcmp(live->role_unit,stamp->role_unit)||
		(live->permitted&stamp->permitted)!=stamp->permitted||
		(live->service_grants&stamp->service_grants)!=stamp->service_grants)return false;
	for(uint32_t i=0;i<stamp->ngroups;i++)if(!perm_cred_in_group(live,stamp->groups[i]))return false;
	return true;
}

static bool live_desc_authorized(const perm_cred*live,const ipcbus_desc*d){
	if(!live||!d||live->uid!=d->caller_uid||live->gid!=d->caller_gid||
		live->ruid!=d->caller_ruid||live->rgid!=d->caller_rgid||
		live->invalid!=d->caller_invalid)return false;
	if((live->caps&d->caller_caps)!=d->caller_caps||live->role!=d->caller_role||
		strcmp(live->role_unit,d->caller_role_unit)||
		(live->permitted&d->caller_permitted)!=d->caller_permitted||
		(live->service_grants&d->caller_service_grants)!=d->caller_service_grants)return false;
	for(uint32_t i=0;i<d->caller_ngroups;i++)
		if(!perm_cred_in_group(live,d->caller_groups[i]))return false;
	return true;
}

static bool method_cred_authorized(const ipcbus_method*m,const perm_cred*cred){
	const ipcbus_perm*perm;
	bool allowed;
	if(!m)return false;
	if(m->call_type==IPCBUS_MSG_SET){
		spinlock_lock(&m->entry->lock);
		perm=ipcbus_entry_perm_locked(m->entry);
		allowed=perm&&ipcbus_perm_allows_locked(perm,cred,PERM_WRITE);
		spinlock_unlock(&m->entry->lock);
	}else allowed=ipcbus_perm_allows(m->entry,&m->perm,cred,PERM_EXEC);
	return allowed&&(m->required_cap>NS_CAP_LAST||(cred&&
		(cred->caps&(UINT64_C(1)<<m->required_cap))));
}

static void desc_cred(const ipcbus_desc*d,perm_cred*cred){
	*cred=(perm_cred){.uid=d->caller_uid,.gid=d->caller_gid,
		.ruid=d->caller_ruid,.rgid=d->caller_rgid,
		.caps=d->caller_caps,.permitted=d->caller_permitted,
		.invalid=d->caller_invalid,
		.role=d->caller_role,
		.service_grants=d->caller_service_grants,
		.ngroups=MIN(d->caller_ngroups,(uint32_t)TASK_NGROUPS)};
	memcpy(cred->groups,d->caller_groups,
		cred->ngroups*sizeof(cred->groups[0]));
	strlcpy(cred->role_unit,d->caller_role_unit,sizeof(cred->role_unit));
}

/* The descriptor may not have been withdrawn while credential checks ran. */
static bool desc_check_valid_locked(ipcbus_conn*conn,ipcbus_desc*d){
	ipcbus_pending*p=d->pending;
	if(d->state!=IPCBUS_DESC_CHECK||conn->closed)return false;
	if(!p)return d->sub?!d->sub->dead:d->method&&!d->method->dead;
	if(d->type==IPCBUS_MSG_REPLY)return p->reply_desc==d&&!p->cancelled;
	if(d->type==IPCBUS_MSG_CALL||d->type==IPCBUS_MSG_SET){
		bool waiting;
		spinlock_lock(&p->lock);
		waiting=p->state==IPCBUS_PEND_WAITING;
		spinlock_unlock(&p->lock);
		return waiting&&p->in_server&&p->call_desc==d;
	}
	return true;
}

static bool queued_cred_matches(const task*maker,const perm_cred*stamp,
	const perm_cred*caller){
	bool alive=true;
	if(!caller||!stamp)return true;
	if(maker){
		sched_lock_acquire();
		alive=!maker->exiting&&maker->state!=TASK_ZOMBIE&&
			maker->state!=TASK_DEAD;
		sched_lock_release();
	}
	return alive&&same_subscriber(stamp,caller);
}

static bool pending_target_authorized_locked(const ipcbus_pending*p,
	const perm_cred*live){
	if(!p||!p->caller||p->caller->kernel)return true;
	return live_has_cred(live,&p->cred);
}

bool ipcbus_pending_target_authorized(const ipcbus_pending*p){
	perm_cred live;
	bool allowed;
	if(!p||!p->caller||p->caller->kernel)return true;
	allowed=perm_cred_lookup_pid(p->caller_pid,p->caller_start_ns,&live)&&
		pending_target_authorized_locked(p,&live);
	return allowed;
}

/*
 * A subscription's record says what changed since the messages before it,
 * one entry at a time: the count of lost events first, then the object
 * going and coming in the order it did. True while there is more to say.
 */
static bool emit_sub(ipcbus_subctl*c,struct ipcbus_recv_ent*ent){
	ipcbus_sub*sub=c->sub;
	uint8_t bits=c->bits,both=IPCBUS_SUBCTL_HANGUP|IPCBUS_SUBCTL_UP;
	if(bits&IPCBUS_SUBCTL_LOST){
		emit(ent,IPCBUS_MSG_LOST,sub->cookie,(int64_t)c->lost);
		c->lost=0;
		bits&=~IPCBUS_SUBCTL_LOST;
	}else if((bits&both)==both&&c->up_last){
		emit(ent,IPCBUS_MSG_HANGUP,sub->cookie,0);
		bits&=~IPCBUS_SUBCTL_HANGUP;
	}else if(bits&IPCBUS_SUBCTL_UP){
		emit(ent,IPCBUS_MSG_UP,sub->cookie,0);
		bits&=~IPCBUS_SUBCTL_UP;
	}else if(bits&IPCBUS_SUBCTL_HANGUP){
		emit(ent,IPCBUS_MSG_HANGUP,sub->cookie,0);
		bits&=~IPCBUS_SUBCTL_HANGUP;
	}
	c->bits=bits;
	return bits!=0;
}

// a method's record of its name, one entry at a time, in the order things happened
static bool emit_name(ipcbus_method*m,struct ipcbus_recv_ent*ent){
	uint8_t bits=m->nbits,both=IPCBUS_NAME_ACQUIRED|IPCBUS_NAME_LOST;
	uint8_t bit=(bits&both)==both?(m->acquired_last?IPCBUS_NAME_LOST:IPCBUS_NAME_ACQUIRED):bits;
	emit(ent,bit==IPCBUS_NAME_ACQUIRED?IPCBUS_MSG_NAME_ACQUIRED:IPCBUS_MSG_NAME_LOST,m->cookie,0);
	m->nbits=bits&~bit;
	return m->nbits!=0;
}

static void release_locked(ipcbus_conn*conn,const uint32_t*release,size_t nrelease,size_t*bad,list_queue*trash){
	for(size_t i=0;i<nrelease;i++){
		ipcbus_desc*d=ipcbus_pool_find_locked(&conn->pool,release[i]);
		if(!d)(*bad)++;
		// a kernel connection's message still holds its descriptors, which go once unlocked
		else if(d->nfiles){
			d->state=IPCBUS_DESC_FILL;
			list_queue_push(trash,&d->q.node);
		}else{
			d->state=IPCBUS_DESC_FILL;
			list_queue_push(trash,&d->q.node);
		}
	}
}

/*
 * Wait until something is queued: 0 once it is, EAGAIN when timeout_ms is
 * 0 and nothing is, ETIMEDOUT when the wait ran out, or EINTR.
 */
static int wait_locked(ipcbus_conn*conn,int timeout_ms){
	uint64_t deadline=0,now,wait_ms;
	int r;
	if(timeout_ms>0)deadline=timer_read_milliseconds()+(uint64_t)timeout_ms;
	while(list_queue_empty(&conn->queue)){
		if(conn->closed)return EPIPE;
		if(!timeout_ms)return EAGAIN;
		if(timeout_ms<0)r=sched_handoff_wait(&conn->rq,&conn->lock,NULL,0);
		else{
			if((now=timer_read_milliseconds())>=deadline)return ETIMEDOUT;
			wait_ms=deadline-now;
			r=sched_handoff_wait(&conn->rq,&conn->lock,NULL,wait_ms);
		}
		if(r==ENOTSUP)
			r=timeout_ms<0?
				wait_queue_wait_guarded(&conn->rq,&conn->lock):
				wait_queue_wait_guarded_timeout(&conn->rq,&conn->lock,wait_ms);
		if(r==ETIMEDOUT)continue;
		if(r)return r;
	}
	return 0;
}

// conn->lock held
static bool subscription_authorized(const ipcbus_sub*sub,const char*path){
	if(!ipcbus_sub_may_see_locked(sub,path))return false;
	if(sub->conn->kernel)return true;
	perm_cred receiver;
	perm_cred_current(&receiver);
	return ipcbus_policy_may_see_path(path,&receiver);
}

static bool descriptor_authorized(ipcbus_conn*conn,ipcbus_desc*d){
	ipcbus_sub*sub=d->sub;
	if(!sub||(sub->mode!=IPCBUS_SUB_MONITOR&&sub->mode!=IPCBUS_SUB_ACTIVATOR))return true;
	const struct ipcbus_msg_hdr*hdr=(const void*)(conn->pool.base+d->off);
	if(!hdr->name_len||hdr->name_off>=d->size||hdr->name_len>d->size-hdr->name_off)return false;
	const char*path=(const char*)hdr+hdr->name_off;
	return memchr(path,0,hdr->name_len)&&subscription_authorized(sub,path);
}

int ipcbus_conn_recv_as(ipcbus_conn*conn,const uint32_t*release,size_t nrelease,struct ipcbus_recv_ent*ents,size_t cap,int timeout_ms,uint32_t flags,const perm_cred*caller,size_t*count,ipcbus_recv_batch*batch){
	ipcbus_desc*taken[IPCBUS_RECV_BATCH];
	ipcbus_pending*put[IPCBUS_RECV_BATCH];
	ipcbus_pending*fail[IPCBUS_RECV_BATCH];
	ipcbus_pending*drop[IPCBUS_RECV_BATCH];
	size_t n=0,ntaken=0,nput=0,bad=0;
	size_t nfail=0;
	list_queue trash=list_queue_initiator;
	list*l;
	uint64_t deadline=0,now,remaining;
	int r;
	*count=0;
	if(batch)*batch=(ipcbus_recv_batch){.conn=conn,.flags=flags};
	if(cap&&!conn->kernel&&!batch)return EINVAL;
	mutex_lock_uninterruptible(&conn->recv_lock);
	if(cap>IPCBUS_RECV_BATCH)cap=IPCBUS_RECV_BATCH;
	spinlock_lock(&conn->lock);
	release_locked(conn,release,nrelease,&bad,&trash);
	if(!list_queue_empty(&trash)){
		spinlock_unlock(&conn->lock);
		ipcbus_conn_flush(conn,&trash);
		spinlock_lock(&conn->lock);
	}
	// a handle that was not ours to release fails the receive, the rest went back
	if(bad||!cap){
		spinlock_unlock(&conn->lock);
		mutex_unlock(&conn->recv_lock);
		if(__atomic_load_n(&conn->closed,__ATOMIC_ACQUIRE))ipcbus_conn_shutdown_finish(conn);
		return bad?EINVAL:0;
	}
	if(timeout_ms>0)deadline=timer_read_milliseconds()+(uint64_t)timeout_ms;
	for(;;){
		if(!list_queue_empty(&conn->queue)){r=0;break;}
		/* Do not serialize release-only operations behind an empty wait. */
		spinlock_unlock(&conn->lock);
		mutex_unlock(&conn->recv_lock);
		spinlock_lock(&conn->lock);
		if(list_queue_empty(&conn->queue)){
			if(timeout_ms>0){
				now=timer_read_milliseconds();
				if(now>=deadline)r=ETIMEDOUT;
				else{
					remaining=deadline-now;
					r=wait_locked(conn,remaining>INT32_MAX?INT32_MAX:(int)remaining);
				}
			}else r=wait_locked(conn,timeout_ms);
		}else r=0;
		spinlock_unlock(&conn->lock);
		mutex_lock_uninterruptible(&conn->recv_lock);
		spinlock_lock(&conn->lock);
		if(r||!list_queue_empty(&conn->queue))break;
	}
	if(r){
		spinlock_unlock(&conn->lock);
		// running out of time is an empty batch, not a failure
		mutex_unlock(&conn->recv_lock);
		if(__atomic_load_n(&conn->closed,__ATOMIC_ACQUIRE))ipcbus_conn_shutdown_finish(conn);
		return r==ETIMEDOUT?0:r;
	}
	/* Leave the rest queued once the bounded failure batch is full. */
	while(n<cap&&nfail<ARRAY_SIZE(fail)&&(l=conn->queue.head)){
		ipcbus_qnode*q=container_of(l,ipcbus_qnode,node);
		if(q->kind==IPCBUS_Q_SUB){
			ipcbus_subctl*c=container_of(q,ipcbus_subctl,q);
			if(c->sub&&!queued_cred_matches(c->sub->maker,&c->cred,caller)){
				list_queue_pop(&conn->queue);
				q->queued=false;
				c->bits=0;
				continue;
			}
			ipcbus_sub*sub=c->sub;
			if(sub&&(sub->mode==IPCBUS_SUB_MONITOR||sub->mode==IPCBUS_SUB_ACTIVATOR)){
				if(!subscription_authorized(sub,sub->prefix)){
					c->bits=0;c->lost=0;
				}
			}
			// it stays at the head until it has said everything
			if(c->bits&&emit_sub(c,&ents[n++]))continue;
			list_queue_pop(&conn->queue);
			q->queued=false;
			continue;
		}
		if(q->kind==IPCBUS_Q_NAME){
			ipcbus_method*m=container_of(q,ipcbus_method,nctl);
			perm_cred owner;
			if(caller&&(!m->conn||
				!ipcbus_cred_live(m->conn,&m->principal,&owner)||
				!same_subscriber(&owner,caller))){
				list_queue_pop(&conn->queue);
				q->queued=false;
				m->nbits=0;
				continue;
			}
			if(m->nbits&&emit_name(m,&ents[n++]))continue;
			list_queue_pop(&conn->queue);
			q->queued=false;
			continue;
		}
		list_queue_pop(&conn->queue);
		q->queued=false;
		ipcbus_desc*d;
		if(q->kind==IPCBUS_Q_DESC){
			d=container_of(q,ipcbus_desc,q);
			d->state=IPCBUS_DESC_CHECK;
		#ifdef CONFIG_FULL_SELFTEST
			if(ipcbus_conn_recv_test_hook){
				spinlock_unlock(&conn->lock);
				ipcbus_conn_recv_test_hook(conn,1);
				spinlock_lock(&conn->lock);
				if(!desc_check_valid_locked(conn,d)){
					ipcbus_conn_discard_locked(conn,d,&trash);
					continue;
				}
			}
		#endif
		}
		if(q->kind==IPCBUS_Q_REPLY){
			ipcbus_pending*p=container_of(q,ipcbus_pending,ctl);
			bool allowed;
			spinlock_unlock(&conn->lock);
			allowed=ipcbus_pending_target_authorized(p);
			spinlock_lock(&conn->lock);
			emit(&ents[n++],IPCBUS_MSG_REPLY,p->cookie,
				allowed?-(int64_t)p->error:-EACCES);
			put[nput++]=p;
			continue;
		}
		if(q->kind==IPCBUS_Q_CANCEL){
			ipcbus_pending*p=container_of(q,ipcbus_pending,cancel_ctl);
			emit(&ents[n++],IPCBUS_MSG_CANCEL,p->method->cookie,(int64_t)p->id);
			put[nput++]=p;
			continue;
		}
		d=container_of(q,ipcbus_desc,q);
		if(!descriptor_authorized(conn,d)){
			memzero(conn->pool.base+d->off,d->size);
			ipcbus_conn_discard_locked(conn,d,&trash);
			continue;
		}
		ipcbus_pending*p=d->pending;
		if(p&&d->type==IPCBUS_MSG_REPLY){
			bool allowed;
			spinlock_unlock(&conn->lock);
			allowed=ipcbus_pending_target_authorized(p);
			spinlock_lock(&conn->lock);
			if(!desc_check_valid_locked(conn,d)){
				ipcbus_conn_discard_locked(conn,d,&trash);
				continue;
			}
			if(!allowed){
				ipcbus_conn_discard_locked(conn,d,&trash);
				d->pending=NULL;
				emit(&ents[n++],IPCBUS_MSG_REPLY,p->cookie,-EACCES);
				put[nput++]=p;
				continue;
			}
		}
		if(d->sub&&!queued_cred_matches(d->sub->maker,&d->cred,caller)){
			ipcbus_conn_discard_locked(conn,d,&trash);
			continue;
		}
		if(!p&&d->method&&d->type==IPCBUS_MSG_CALL&&d->caller_pid>0){
			perm_cred live;
			perm_cred stamped;
			bool allowed;
			bool found;
			spinlock_unlock(&conn->lock);
			found=perm_cred_lookup_pid(d->caller_pid,d->caller_start_ns,&live);
			desc_cred(d,&stamped);
			allowed=(!found||live_desc_authorized(&live,d))&&
				method_cred_authorized(d->method,found?&live:&stamped);
			spinlock_lock(&conn->lock);
			if(!desc_check_valid_locked(conn,d)){
				ipcbus_conn_discard_locked(conn,d,&trash);
				continue;
			}
			if(!allowed){ipcbus_conn_discard_locked(conn,d,&trash);continue;}
		}
		if(p&&p->caller&&!p->caller->kernel&&
			(d->type==IPCBUS_MSG_CALL||d->type==IPCBUS_MSG_SET)){
			perm_cred live;
			bool allowed;
			spinlock_unlock(&conn->lock);
			allowed=perm_cred_lookup_pid(p->caller_pid,p->caller_start_ns,&live)&&
				pending_target_authorized_locked(p,&live);
			allowed=allowed&&method_cred_authorized(p->method,&live);
			spinlock_lock(&conn->lock);
			if(!desc_check_valid_locked(conn,d)){
				ipcbus_conn_discard_locked(conn,d,&trash);
				continue;
			}
			if(!allowed){
				ipcbus_pending*fp=ipcbus_pending_get(p);
				bool forgotten=ipcbus_pending_forget_locked(p);
				ipcbus_conn_discard_locked(conn,d,&trash);
				if(forgotten){fail[nfail]=fp;drop[nfail++]=p;}
				else ipcbus_pending_put(fp);
				continue;
			}
		}
		d->state=IPCBUS_DESC_RECV;
	#ifdef CONFIG_FULL_SELFTEST
		if(ipcbus_conn_recv_test_hook){
			spinlock_unlock(&conn->lock);
			ipcbus_conn_recv_test_hook(conn,2);
			spinlock_lock(&conn->lock);
		}
	#endif
		ents[n++]=(struct ipcbus_recv_ent){
			.type=d->type,
			.off=d->off,
			.cookie=d->cookie,
			.handle=ipcbus_pool_handle(&conn->pool,d),
		};
		if(d->sub){
			d->sub->queued--;
			d->sub=NULL;
		}
		d->method=NULL;
		if(p){
			// a call that has been read can no longer be taken back
			if(p->call_desc==d){
				p->call_desc=NULL;
				p->received=true;
			}
			if(p->reply_desc==d)p->reply_desc=NULL;
			d->pending=NULL;
			put[nput++]=p;
		}
		taken[ntaken++]=d;
	}
	spinlock_unlock(&conn->lock);
	if(!list_queue_empty(&trash))ipcbus_conn_flush(conn,&trash);
	for(size_t i=0;i<nfail;i++)ipcbus_pending_fail(fail[i],EACCES);
	for(size_t i=0;i<nfail;i++)ipcbus_pending_put(drop[i]);
	if(batch&&ntaken)batch->locked=true;
	for(size_t i=0;i<ntaken;i++){
		ipcbus_desc*d=taken[i];
		if(batch){
			batch->items[i]=d;
			batch->count++;
		}
		if(!conn->kernel)for(size_t j=0;j<d->nfiles;j++){
			int error=security_file_receive(d->files[j]);
			if(error){
				for(size_t k=i+1;k<ntaken;k++)batch->items[batch->count++]=taken[k];
				ipcbus_conn_recv_finish(batch,false);
				for(size_t k=0;k<nput;k++)ipcbus_pending_put(put[k]);
				return error;
			}
		}
		// kernel code has no table: they stay with the message, for ipcbus_kconn_file, until it is released
		if(!d->nfiles||conn->kernel)continue;
		struct ipcbus_msg_hdr*hdr=(struct ipcbus_msg_hdr*)(conn->pool.base+d->off);
		int32_t*fds=(int32_t*)(d->files+d->nfiles);
		size_t reserved=ipcbus_files_reserve(d->nfiles,fds);
		batch->nfds[i]=(uint16_t)reserved;
		memcpy(conn->pool.base+d->off+sizeof(*hdr),fds,reserved*sizeof(fds[0]));
		if(reserved<d->nfiles)hdr->flags|=IPCBUS_MSGF_FDS_TRUNC;
	}
	if(ntaken&&!batch){
		spinlock_lock(&conn->lock);
		for(size_t i=0;i<ntaken;i++)taken[i]->state=IPCBUS_DESC_HELD;
		spinlock_unlock(&conn->lock);
	}
	if(!batch||!batch->count){
		mutex_unlock(&conn->recv_lock);
		if(__atomic_load_n(&conn->closed,__ATOMIC_ACQUIRE))ipcbus_conn_shutdown_finish(conn);
	}
	if(batch&&ntaken){
		batch->conn_ref=ipcbus_conn_get(conn)!=NULL;
	}
	for(size_t i=0;i<nput;i++)ipcbus_pending_put(put[i]);
	*count=n;
	return 0;
}

int ipcbus_conn_recv(ipcbus_conn*conn,const uint32_t*release,size_t nrelease,struct ipcbus_recv_ent*ents,size_t cap,int timeout_ms,uint32_t flags,size_t*count,ipcbus_recv_batch*batch){
	perm_cred caller;
	if(conn&&!conn->kernel){
		perm_cred_current(&caller);
		return ipcbus_conn_recv_as(conn,release,nrelease,ents,cap,timeout_ms,
			flags,&caller,count,batch);
	}
	return ipcbus_conn_recv_as(conn,release,nrelease,ents,cap,timeout_ms,
		flags,NULL,count,batch);
}

void ipcbus_conn_recv_finish(ipcbus_recv_batch*batch,bool delivered){
	list_queue trash=list_queue_initiator;
	ipcbus_conn*conn=batch->conn;
	for(size_t i=0;i<batch->count;i++){
		ipcbus_desc*d=batch->items[i];
		if(d->nfiles){
			int32_t*fds=(int32_t*)(d->files+d->nfiles);
			if(delivered){
				ipcbus_files_place(d->files,d->nfiles,fds,batch->nfds[i],batch->flags);
				ipcbus_files_uncharge(d->files_uid,d->nfiles);
				free(d->files);
				d->files=NULL;
				d->nfiles=0;
			}else ipcbus_files_unreserve(fds,batch->nfds[i]);
		}
		spinlock_lock(&conn->lock);
		if(delivered)d->state=IPCBUS_DESC_HELD;
		else ipcbus_conn_discard_locked(conn,d,&trash);
		spinlock_unlock(&conn->lock);
	}
	if(conn)ipcbus_conn_flush(conn,&trash);
	if(conn&&batch->locked){
		batch->locked=false;
		mutex_unlock(&conn->recv_lock);
	}
	if(conn&&__atomic_load_n(&conn->closed,__ATOMIC_ACQUIRE))
		ipcbus_conn_shutdown_finish(conn);
	if(conn&&batch->conn_ref){
		batch->conn_ref=false;
		ipcbus_conn_put(conn);
	}
	batch->count=0;
}

int ipcbus_conn_info(ipcbus_conn*conn,struct ipcbus_info*info){
	memzero(info,sizeof(*info));
	spinlock_lock(&conn->lock);
	info->pool_size=conn->pool.size;
	info->pool_used=conn->pool.used;
	info->slots=conn->pool.ndesc;
	info->slots_used=conn->pool.dused;
	info->queued=(uint32_t)conn->queue.count;
	info->calls=conn->ncalls;
	info->bus=conn->id;
	info->lease_bus=__atomic_load_n(&conn->lease_bus,__ATOMIC_ACQUIRE);
	spinlock_unlock(&conn->lock);
	return 0;
}

static void bus_last_fd(file*fo){
	if(fo->private)ipcbus_conn_shutdown(fo->private);
}

static int bus_close(file*fo){
	ipcbus_conn*conn=fo->private;
	if(!conn)return 0;
	fo->private=NULL;
	ipcbus_conn_shutdown(conn);
	ipcbus_conn_put(conn);
	return 0;
}

static uint32_t bus_poll(file*fo,poll_table*table){
	ipcbus_conn*conn=fo?fo->private:NULL;
	uint32_t mask=0;
	if(!conn)return POLLNVAL;
	poll_wait_key(fo,&conn->rq,table,POLLIN|POLLRDNORM);
	spinlock_lock(&conn->lock);
	if(!list_queue_empty(&conn->queue))mask|=POLLIN|POLLRDNORM;
	spinlock_unlock(&conn->lock);
	return mask;
}

/*
 * The pool, read only and shared. The kernel never trusts what is in it,
 * but the receiver must not be able to forge a message for itself either,
 * so mprotect may not make it writable later.
 */
static int bus_map(file*fo,mm_struct*mm,uintn_t address,off_t offset,size_t length,uint32_t prot,uint32_t flags){
	ipcbus_conn*conn=fo->private;
	perm_cred cred;
	perm_cred ceiling;
	size_t size;
	bool creator,leased;
	int r=EACCES;
	if(!conn)return EBADF;
	if(!mm)return EINVAL;
	if(conn->closed)return EPIPE;
	/* VM_CRED_REVOKE serializes this map with credential-change revocation. */
	spinlock_lock(&mm->cred_lock);
	perm_cred_current(&cred);
	/* Asked before conn->lock, which a path bind takes inside the namespace lock. */
	leased=ipcbus_path_allows_pool(conn);
	spinlock_lock(&conn->lock);
	if(conn->ceiling_pending){
		/* Only the service the path is leased to may set the ceiling. */
		if(!leased){
			spinlock_unlock(&conn->lock);
			goto out;
		}
		conn->ceiling=cred;
		conn->ceiling_pending=false;
	}
	ceiling=conn->ceiling;
	spinlock_unlock(&conn->lock);
	if(!conn->kernel&&__atomic_load_n(&conn->sensitive,__ATOMIC_ACQUIRE)&&
		(cred.uid!=conn->pool_uid||cred.gid!=conn->pool_gid))goto out;
	/* A mapping needs the live caller to cover what opened the bus. */
	if(!conn->kernel&&!live_has_cred(&cred,&ceiling))goto out;
	creator=conn->kernel||(
		cred.uid==ceiling.uid&&(cred.caps&ceiling.caps)==ceiling.caps&&
		perm_cred_in_group(&cred,ceiling.gid));
	for(uint32_t i=0;creator&&i<ceiling.ngroups;i++)
		creator=perm_cred_in_group(&cred,ceiling.groups[i]);
	if(!creator&&!leased)goto out;
	size=round_up(length,PAGE_SIZE);
	r=EINVAL;
	if(offset||!length||size>conn->pool.size||!(flags&VM_SHARED))goto out;
	r=EACCES;
	if(prot&(VM_WRITE|VM_EXEC))goto out;
	vm_area*released=NULL;
	r=mm_map_pinned_flags_noflush(mm,address,conn->pool.region,0,size,prot,
		VM_NOWRITE|VM_CRED_REVOKE|VM_NOINHERIT|(flags&VM_FIXED),&released);
	spinlock_unlock(&mm->cred_lock);
	mm_release_deferred_areas(released);
	return r;
out:
	spinlock_unlock(&mm->cred_lock);
	return r;
}

const file_operations ipcbus_bus_ops={
	.close=bus_close,
	.last_fd=bus_last_fd,
	.poll=bus_poll,
	.map_user=bus_map,
};
