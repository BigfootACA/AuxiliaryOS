/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS methods and calls
 *
 * A call is a CALL message in the server's queue plus an ipcbus_pending
 * in the server's table of unanswered calls, found again by id when the
 * answer comes. A synchronous answer is written straight into the waiting
 * caller's buffer: small ones through a staging buffer in the call, larger
 * ones into the caller's pages, pinned for the duration, and anything that
 * does not fit there into the caller's pool. An asynchronous answer is a
 * REPLY message in the caller's queue.
 *
 * The call's state decides who may still touch it. While WAITING the
 * caller may give up (ABANDONED) or the server may claim it to answer
 * (CLAIMED); exactly one of them wins. Once claimed, the caller waits for
 * DONE even if a signal or its timeout comes, because the answer is being
 * written into its memory.
 *
 * A kernel method has no queue: its handler runs in the caller's context.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"
#include<kernel/ns/capable.h>
#include<kernel/task/handoff.h>

static uint64_t call_hash(uint64_t id){
	return hash_bytes(&id,sizeof(id));
}

ipcbus_method*ipcbus_method_get(ipcbus_method*m){
	if(m)__atomic_add_fetch(&m->refs,1,__ATOMIC_RELAXED);
	return m;
}

void ipcbus_method_put(ipcbus_method*m){
	if(!m||__atomic_sub_fetch(&m->refs,1,__ATOMIC_ACQ_REL))return;
	ipcbus_entry_put(m->entry);
	ipcbus_name_uncharge(&m->charged);
	ipcbus_conn_put(m->conn);
	task_put(m->maker);
	if(m->bus)file_unref(m->bus);
	ipcbus_pvalue_put(m->desc);
	ipcbus_sender_put(&m->owner);
	ipcbus_perm_fini(&m->perm);
	free(m);
}

ipcbus_method*ipcbus_method_new(ipcbus_conn*conn,ipcbus_entry*e,uint64_t cookie,ipcbus_kmethod_fn fn,void*priv){
	ipcbus_method*m;
	if(!(m=zalloc(sizeof(*m))))return NULL;
	m->refs=1;
	m->entry=ipcbus_entry_ref(e);
	m->conn=ipcbus_conn_get(conn);
	if(conn&&!conn->kernel)ipcbus_principal_current(&m->principal);
	m->maker=conn&&!conn->kernel?task_get(task_current()):NULL;
	m->cookie=cookie;
	m->call_type=IPCBUS_MSG_CALL;
	m->fn=fn;
	m->priv=priv;
	m->klock=(spinlock)spinlock_initiator;
	m->idle=wait_queue_initiator("ipcbus-kmethod");
	m->nctl.kind=IPCBUS_Q_NAME;
	return m;
}

#define NAME_FLAGS (IPCBUS_REG_ALLOW_REPLACE|IPCBUS_REG_REPLACE|IPCBUS_REG_QUEUE)

static uint32_t method_required_cap(uint32_t flags){
	uint32_t encoded=(flags&IPCBUS_REG_CAP_MASK)>>IPCBUS_REG_CAP_SHIFT;
	return encoded?encoded-1U:NS_CAP_LAST+1U;
}

static bool method_cap_valid(uint32_t flags){
	return !(flags&IPCBUS_REG_CAP_MASK)||
		method_required_cap(flags)<=NS_CAP_LAST;
}

/*
 * Tell a method's bus it got or lost its name, entry->lock held: one record
 * per method, saying what changed since it was read. Only methods made
 * with one of NAME_FLAGS hear of it.
 */
static void name_notice_locked(ipcbus_method*m,uint8_t bit){
	ipcbus_conn*conn=m->conn;
	if(!(m->flags&NAME_FLAGS)||!conn)return;
	spinlock_lock(&conn->lock);
	if(!m->dead&&!conn->closed){
		m->nbits|=bit;
		m->acquired_last=bit==IPCBUS_NAME_ACQUIRED;
		if(!m->nctl.queued){
			if(m->maker){
				sched_lock_acquire();
				if(m->maker->exiting||m->maker->state==TASK_ZOMBIE||
				   m->maker->state==TASK_DEAD)
					m->ncred=(perm_cred){.uid=UINT32_MAX,.gid=UINT32_MAX};
				else
					perm_cred_task(&m->ncred,m->maker);
				sched_lock_release();
			}else m->ncred=m->cred;
			m->ncred.bus=conn->id;
			ipcbus_conn_queue_locked(conn,&m->nctl);
		}
	}
	spinlock_unlock(&conn->lock);
}

// the name goes to m, entry->lock held; e->m is NULL or was taken over
static void take_name_locked(ipcbus_entry*e,ipcbus_method*m){
	e->m=m;
	name_notice_locked(m,IPCBUS_NAME_ACQUIRED);
	ipcbus_entry_changed_locked(e,true);
	ipcbus_entry_appeared_locked(e);
}

void ipcbus_method_evict_locked(ipcbus_entry*e,list_queue*retired){
	ipcbus_method*m=e->m;
	e->m=NULL;
	if(m){
		name_notice_locked(m,IPCBUS_NAME_LOST);
		ipcbus_method_get(m);
		list_queue_push(retired,&m->revoke_node);
	}
	list*node;
	while((node=list_queue_pop(&e->waiting))){
		m=container_of(node,ipcbus_method,wnode);
		m->waiting=false;
		name_notice_locked(m,IPCBUS_NAME_LOST);
		ipcbus_method_get(m);
		list_queue_push(retired,&m->revoke_node);
	}
}

bool ipcbus_method_owns(ipcbus_method*m){
	bool owns;
	spinlock_lock(&m->entry->lock);
	owns=m->entry->m==m;
	spinlock_unlock(&m->entry->lock);
	return owns;
}

static int method_create(ipcbus_conn*conn,file*bus,const char*path,const char*name,
		uint64_t cookie,uint32_t flags,uint32_t mode,gid_t gid,uint64_t owner_bus,
	const char*service,
		ipcbus_kpublication*pub,ipcbus_kmethod_fn fn,void*priv,ipcbus_method**out){
	ipcbus_method*m;
	ipcbus_entry*e;
	ipcbus_charge charged;
	perm_cred cred;
	int r;
	*out=NULL;
	// kernel methods neither queue nor give way
	if(flags&~(NAME_FLAGS|IPCBUS_REG_SECRET|IPCBUS_REG_CANCEL|IPCBUS_REG_CAP_MASK)||
		!method_cap_valid(flags)||
		((flags&(NAME_FLAGS|IPCBUS_REG_CANCEL))&&(fn||!conn))||
		((flags&IPCBUS_REG_SECRET)&&!fn&&!conn))return EINVAL;
	if(conn&&!conn->kernel){
		perm_cred_current(&cred);
		if(!ipcbus_conn_cred_bound(conn,&cred,&cred))return EACCES;
	}
	if((r=ipcbus_name_charge(conn&&!conn->kernel,path,&charged)))return r;
	if((r=ipcbus_entry_get(IPCBUS_KIND_METHOD,path,name,true,&e))){
		ipcbus_name_uncharge(&charged);
		return r;
	}
	if(!(m=ipcbus_method_new(conn,e,cookie,fn,priv))){
		ipcbus_entry_put(e);
		ipcbus_name_uncharge(&charged);
		return ENOMEM;
	}
	// the method holds its own reference now, and gives the charge back with it
	ipcbus_entry_put(e);
	m->charged=charged;
	m->flags=flags;
	m->required_cap=method_required_cap(flags);
	m->bus=bus?file_ref(bus):NULL;
	if(conn)ipcbus_sender_current(&m->owner,conn);
	if(conn&&!conn->kernel&&m->owner.invalid){
		ipcbus_method_put(m);return EACCES;
	}
	// a kernel connection's are root's, as zeroed
	if(conn&&!conn->kernel){
		perm_cred current;
		perm_cred_current(&current);
		if(!ipcbus_conn_cred_bound(conn,&current,&m->cred))
			ipcbus_cred_invalid(&m->cred);
	}
	else security_subject_capture(NULL,&m->cred.security);
	ipcbus_perm_init(&m->perm,conn?&m->owner:NULL,mode);
	m->perm.owner_bus=owner_bus;
	m->perm.publication=ipcbus_kpublication_get(pub);
	if(!conn)m->perm.gid=gid;
	if(service)strlcpy(m->perm.service,service,sizeof(m->perm.service));
	spinlock_lock(&e->lock);
	if(e->m){
		ipcbus_method*old=e->m;
		if((flags&IPCBUS_REG_REPLACE)&&(old->flags&IPCBUS_REG_ALLOW_REPLACE)){
			// taken over: one that would rather wait is next in line
			if(old->flags&IPCBUS_REG_QUEUE){
				list_queue_push_head(&e->waiting,&old->wnode);
				old->waiting=true;
			}
			name_notice_locked(old,IPCBUS_NAME_LOST);
		}else if(flags&IPCBUS_REG_QUEUE){
			list_queue_push(&e->waiting,&m->wnode);
			m->waiting=true;
			spinlock_unlock(&e->lock);
			*out=m;
			return 0;
		}else{
			spinlock_unlock(&e->lock);
			ipcbus_method_put(m);
			return EEXIST;
		}
	}
	take_name_locked(e,m);
	spinlock_unlock(&e->lock);
	*out=m;
	return 0;
}

int ipcbus_method_create(ipcbus_conn*conn,file*bus,const char*path,const char*name,uint64_t cookie,uint32_t flags,uint32_t mode,uint64_t owner_bus,ipcbus_kmethod_fn fn,void*priv,ipcbus_method**out){
	return ipcbus_method_create_group(conn,bus,path,name,cookie,flags,mode,0,owner_bus,fn,priv,out);
}

int ipcbus_method_create_group(ipcbus_conn*conn,file*bus,const char*path,const char*name,
	uint64_t cookie,uint32_t flags,uint32_t mode,gid_t gid,uint64_t owner_bus,
	ipcbus_kmethod_fn fn,void*priv,ipcbus_method**out){
	int r;
	*out=NULL;
	(void)mutex_lock_uninterruptible(&ipcbus_publication_lock);
	r=conn&&!conn->kernel?ipcbus_path_claim(conn,path):0;
	if(!r)r=method_create(conn,bus,path,name,cookie,flags,mode,gid,owner_bus,NULL,NULL,fn,priv,out);
	mutex_unlock(&ipcbus_publication_lock);
	return r;
}

int ipcbus_method_create_service(const char*path,const char*name,const char*service,
	ipcbus_kmethod_fn fn,void*priv,ipcbus_method**out){
	mutex_lock_uninterruptible(&ipcbus_publication_lock);
	int r=method_create(NULL,NULL,path,name,0,0,0555,0,0,service,NULL,fn,priv,out);
	mutex_unlock(&ipcbus_publication_lock);
	return r;
}

int ipcbus_kpublication_method(ipcbus_kpublication*pub,const char*path,const char*name,
	uint64_t bus,ipcbus_kmethod_fn fn,void*priv,ipcbus_kmethod**out){
	if(!pub||!fn||!out||pub->open||pub->count>=ARRAY_SIZE(pub->entries))return EINVAL;
	int error=ipcbus_check_names(path,name);
	if(error)return error;
	mutex_lock_uninterruptible(&ipcbus_publication_lock);
	error=method_create(NULL,NULL,path,name,0,IPCBUS_REG_SECRET,0555,0,bus,NULL,pub,fn,priv,out);
	if(!error)ipcbus_kpublication_add(pub,(*out)->entry);
	mutex_unlock(&ipcbus_publication_lock);
	return error;
}

void ipcbus_method_destroy(ipcbus_method*m){
	list_queue trash=list_queue_initiator;
	ipcbus_conn*conn=m->conn;
	ipcbus_entry*e=m->entry;
	list*l;
	/*
	 * The name is given back now, not with the last reference: a call an
	 * asynchronous caller never closes keeps the method, but it no longer
	 * holds the name.
	 */
	ipcbus_name_uncharge(&m->charged);
	spinlock_lock(&e->lock);
	if(m->waiting){
		list_queue_remove(&e->waiting,&m->wnode);
		m->waiting=false;
	}
	if(e->m==m){
		ipcbus_method*next=NULL;
		/*
		 * The next in line has it now, or nobody does: the next the rule
		 * over the name lets have it now, as one made now would be let, a
		 * rule given since it queued passing over it, still in line.
		 */
		for(l=e->waiting.head;l&&!next;l=list_next(l)){
			ipcbus_method*w=container_of(l,ipcbus_method,wnode);
			perm_cred cred;
			if(ipcbus_cred_live(w->conn,&w->principal,&cred)&&ipcbus_policy_may_hold(e,&cred))next=w;
		}
		if(next){
			list_queue_remove(&e->waiting,&next->wnode);
			next->waiting=false;
			take_name_locked(e,next);
		}else{
			e->m=NULL;
			ipcbus_entry_changed_perm_locked(e,false,&m->perm);
		}
	}
	spinlock_unlock(&e->lock);
	if(conn){
		spinlock_lock(&conn->lock);
		ipcbus_conn_discard_ctl_locked(conn,&m->nctl,&trash);
		m->nbits=0;
		spinlock_unlock(&conn->lock);
	}
	ipcbus_conn_flush(conn,&trash);
	ipcbus_method_revoke(m);
	if(m->bus){
		file_unref(m->bus);
		m->bus=NULL;
	}
	ipcbus_method_put(m);
}

void ipcbus_method_revoke(ipcbus_method*m){
	list_queue trash=list_queue_initiator,failed=list_queue_initiator;
	ipcbus_conn*conn=m->conn;
	list*l;
	if(m->fn){
		// the handler's data may go once this returns
		spinlock_lock(&m->klock);
		m->kdead=true;
		while(m->active)(void)wait_queue_wait_guarded_uninterruptible(&m->idle,&m->klock);
		spinlock_unlock(&m->klock);
		return;
	}
	/*
	 * Calls the server has not read yet have nobody to answer them. Ones
	 * it has read stay answerable for as long as its bus is open.
	 */
	spinlock_lock(&conn->lock);
	if(m->dead){spinlock_unlock(&conn->lock);return;}
	m->dead=true;
	for(size_t i=0;i<conn->calls.nbuckets;i++){
		for(l=conn->calls.buckets[i];l;){
			list*next=list_next(l);
			ipcbus_pending*p=container_of(l,ipcbus_pending,snode);
			l=next;
			if(p->method!=m||p->received)continue;
			hashmap_del(&conn->calls,&p->snode,call_hash(p->id));
			p->in_server=false;
			conn->ncalls--;
			// one still being written is dropped by its writer
			if(p->call_desc&&p->call_desc->state==IPCBUS_DESC_QUEUED)
				ipcbus_conn_discard_locked(conn,p->call_desc,&trash);
			list_queue_push(&failed,&p->snode);
		}
	}
	// one way calls not read yet are nobody's either: their cookie would name what is gone
	for(l=conn->queue.head;l;){
		list*next=list_next(l);
		ipcbus_qnode*q=container_of(l,ipcbus_qnode,node);
		ipcbus_desc*d;
		l=next;
		if(q->kind!=IPCBUS_Q_DESC)continue;
		d=container_of(q,ipcbus_desc,q);
		if(d->method==m)ipcbus_conn_discard_locked(conn,d,&trash);
	}
	spinlock_unlock(&conn->lock);
	ipcbus_conn_flush(conn,&trash);
	while((l=list_queue_pop(&failed)))
		ipcbus_pending_fail(container_of(l,ipcbus_pending,snode),ECONNRESET);
}

int ipcbus_kmethod_invoke(ipcbus_method*m,ipcbus_kcall*kc,int32_t*status){
	int32_t result;
	spinlock_lock(&m->klock);
	if(m->kdead){
		spinlock_unlock(&m->klock);
		return ENOENT;
	}
	m->active++;
	spinlock_unlock(&m->klock);
	kc->about=m->entry;
	kc->secret=(m->flags&IPCBUS_REG_SECRET)!=0;
	ipcbus_msg msg={.type=m->call_type,.who=kc->who,.data={.len=kc->req_len}};
	if(!kc->secret)ipcbus_monitor(m->entry,&msg,kc->req);
	result=m->fn(kc,m->priv);
	/*
	 * A caller takes a negative status as the errno. A positive one is a count that comes with an answer, so without
	 * one it is an errno of the wrong sign. A property's review, which carries the value, answers with its own.
	 */
	if(result>0&&!kc->value&&!kc->replied){
#ifdef CONFIG_SELFTEST
		log_warning("%s %s returned the positive status %d",m->entry->key,m->entry->name,result);
#endif
		result=-result;
	}
	spinlock_lock(&m->klock);
	if(!--m->active&&m->kdead)wait_queue_wake_all(&m->idle);
	spinlock_unlock(&m->klock);
	*status=result;
	return 0;
}

/*
 * Every call to a bus method takes one of these, so they have a cache of
 * their own. Until it exists, early in boot, they come from the heap.
 */
static kmem_cache*pending_cache;
unsigned ipcbus_alive_calls;

void ipcbus_pending_cache_init(void){
	kmem_cache*cache=kmem_cache_create("ipcbus-call",sizeof(ipcbus_pending),_Alignof(ipcbus_pending));
	if(!cache)log_warning("no cache for calls, using the heap");
	__atomic_store_n(&pending_cache,cache,__ATOMIC_RELEASE);
}

ipcbus_pending*ipcbus_pending_get(ipcbus_pending*p){
	if(p)__atomic_add_fetch(&p->refs,1,__ATOMIC_RELAXED);
	return p;
}

void ipcbus_pending_put(ipcbus_pending*p){
	if(!p||__atomic_sub_fetch(&p->refs,1,__ATOMIC_ACQ_REL))return;
	ipcbus_files_put(p->files,p->nfiles);
	// an answer in the caller's pool that it never got
	if(p->spill){
		spinlock_lock(&p->caller->lock);
		ipcbus_entry*entry=p->spill->entry;
		p->spill->entry=NULL;
		ipcbus_pool_free_locked(&p->caller->pool,p->spill);
		spinlock_unlock(&p->caller->lock);
		if(entry)ipcbus_entry_put(entry);
	}
	ipcbus_method_put(p->method);
	ipcbus_conn_put(p->server);
	ipcbus_conn_put(p->caller);
	if(p->bus)file_unref(p->bus);
	if(p->secret)explicit_bzero(p->inline_buf,sizeof(p->inline_buf));
	if(p->cached)kmem_cache_free(pending_cache,p);
	else free(p);
	__atomic_sub_fetch(&ipcbus_alive_calls,1,__ATOMIC_RELAXED);
}

ipcbus_pending*ipcbus_pending_new(ipcbus_conn*caller,ipcbus_method*m,bool async){
	kmem_cache*cache=__atomic_load_n(&pending_cache,__ATOMIC_ACQUIRE);
	ipcbus_pending*p=cache?kmem_cache_alloc(cache):malloc(sizeof(*p));
	if(!p)return NULL;
	// the staging buffer at the end is only read up to what was written
	memzero(p,offsetof(ipcbus_pending,inline_buf));
	__atomic_add_fetch(&ipcbus_alive_calls,1,__ATOMIC_RELAXED);
	p->cached=cache!=NULL;
	p->refs=1;
	p->lock=(spinlock)spinlock_initiator;
	p->wq=wait_queue_initiator("ipcbus-call");
	p->state=IPCBUS_PEND_WAITING;
	p->async=async;
	p->secret=(m->flags&IPCBUS_REG_SECRET)!=0;
	p->server=ipcbus_conn_get(m->conn);
	p->method=ipcbus_method_get(m);
	p->caller=ipcbus_conn_get(caller);
	if(m->entry&&ipcbus_entry_sensitive(m->entry))
		__atomic_store_n(&caller->sensitive,true,__ATOMIC_RELEASE);
	task*t=task_current();
	if(t){
		p->caller_pid=t->pid;
		p->caller_start_ns=t->start_ns;
	}
	if(caller&&!caller->kernel){
		perm_cred current;
		perm_cred_current(&current);
		if(!ipcbus_conn_cred_bound(caller,&current,&p->cred))
			ipcbus_cred_invalid(&p->cred);
		p->cred.bus=caller->id;
	}else security_subject_capture(NULL,&p->cred.security);
	p->ctl.kind=IPCBUS_Q_REPLY;
	p->dst=IPCBUS_DST_INLINE;
	return p;
}

// take the call out of the server, unless it is answering it already
static void server_forget(ipcbus_pending*p){
	list_queue trash=list_queue_initiator;
	ipcbus_conn*server=p->server;
	bool put=false;
	// a kernel method's call never sits in a queue
	if(!server)return;
	spinlock_lock(&server->lock);
	if(p->in_server){
		hashmap_del(&server->calls,&p->snode,call_hash(p->id));
		p->in_server=false;
		server->ncalls--;
		put=true;
		if(p->received&&!server->closed&&(p->method->flags&IPCBUS_REG_CANCEL)){
			p->cancel_ctl.kind=IPCBUS_Q_CANCEL;
			ipcbus_pending_get(p);
			ipcbus_conn_queue_locked(server,&p->cancel_ctl);
		}
	}
	if(p->call_desc&&p->call_desc->state==IPCBUS_DESC_QUEUED)
		ipcbus_conn_discard_locked(server,p->call_desc,&trash);
	spinlock_unlock(&server->lock);
	ipcbus_conn_flush(server,&trash);
	if(put)ipcbus_pending_put(p);
}

bool ipcbus_pending_forget_locked(ipcbus_pending*p){
	if(!p||!p->in_server)return false;
	hashmap_del(&p->server->calls,&p->snode,call_hash(p->id));
	p->in_server=false;
	p->server->ncalls--;
	return true;
}

// the rest of walking away, once the state says so: waiting is whether it was withdrawn
static void call_leave(ipcbus_pending*p,bool waiting){
	list_queue trash=list_queue_initiator;
	if(waiting)server_forget(p);
	if(!p->async||!p->caller)return;
	spinlock_lock(&p->caller->lock);
	p->cancelled=true;
	if(p->reply_desc&&p->reply_desc->state==IPCBUS_DESC_QUEUED)
		ipcbus_conn_discard_locked(p->caller,p->reply_desc,&trash);
	ipcbus_conn_discard_ctl_locked(p->caller,&p->ctl,&trash);
	spinlock_unlock(&p->caller->lock);
	ipcbus_conn_flush(p->caller,&trash);
}

/*
 * The caller walks away: a waiting call is withdrawn, and an answer that
 * already arrived, or arrives later, is thrown away.
 */
void ipcbus_call_abandon(ipcbus_pending*p){
	bool waiting;
	spinlock_lock(&p->lock);
	if((waiting=p->state==IPCBUS_PEND_WAITING))p->state=IPCBUS_PEND_ABANDONED;
	spinlock_unlock(&p->lock);
	call_leave(p,waiting);
}

// mark a claimed call DONE and hand the outcome to whoever waits for it
void ipcbus_call_finish(ipcbus_pending*p,int error,int32_t status){
	list_queue trash=list_queue_initiator;
	ipcbus_conn*caller=p->caller;
	if(!p->async){
		spinlock_lock(&p->lock);
		p->error=error;
		p->status=status;
		p->state=IPCBUS_PEND_DONE;
		wait_queue_wake_all(&p->wq);
		spinlock_unlock(&p->lock);
		return;
	}
	spinlock_lock(&caller->lock);
	spinlock_lock(&p->lock);
	p->error=p->reply_desc?0:error?:EIO;
	p->status=status;
	p->state=IPCBUS_PEND_DONE;
	if(p->cancelled){
		if(p->reply_desc)ipcbus_conn_discard_locked(caller,p->reply_desc,&trash);
	}else if(p->reply_desc){
		p->reply_desc->state=IPCBUS_DESC_QUEUED;
		ipcbus_conn_queue_locked(caller,&p->reply_desc->q);
	}else if(!caller->closed){
		ipcbus_pending_get(p);
		ipcbus_conn_queue_locked(caller,&p->ctl);
	}
	wait_queue_wake_all(&p->wq);
	spinlock_unlock(&p->lock);
	spinlock_unlock(&caller->lock);
	ipcbus_conn_flush(caller,&trash);
}

// the server's table gave up its reference: fail the call unless answered
void ipcbus_pending_fail(ipcbus_pending*p,int error){
	bool claimed;
	spinlock_lock(&p->lock);
	if((claimed=p->state==IPCBUS_PEND_WAITING))p->state=IPCBUS_PEND_CLAIMED;
	spinlock_unlock(&p->lock);
	if(claimed)ipcbus_call_finish(p,error,0);
	ipcbus_pending_put(p);
}

int ipcbus_call_start(ipcbus_pending*p,const ipcbus_msg*in){
	list_queue trash=list_queue_initiator;
	ipcbus_conn*server=p->server;
	ipcbus_msg msg=*in;
	file*files[IPCBUS_MAX_FDS];
	ipcbus_desc*d=NULL;
	bool put=false;
	int r;
	msg.type=p->method->call_type;
	if(p->secret)msg.flags|=IPCBUS_MSGF_SECRET;
	msg.cookie=p->method->cookie;
	spinlock_lock(&server->lock);
	if(p->method->dead)r=ENOENT;
	else if(server->closed)r=ECONNRESET;
	else if(server->ncalls>=IPCBUS_CALLS_MAX)r=EAGAIN;
	else r=ipcbus_conn_reserve_locked(server,&msg,&d);
	if(!r){
		if(!++server->next_call)++server->next_call;
		p->id=server->next_call;
		hashmap_add(&server->calls,&p->snode,call_hash(p->id));
		p->in_server=true;
		server->ncalls++;
		ipcbus_pending_get(p);
		d->pending=ipcbus_pending_get(p);
		p->call_desc=d;
	}
	spinlock_unlock(&server->lock);
	if(r){
		ipcbus_call_abandon(p);
		return r;
	}
	msg.call_id=p->id;
	// checked once it is in the server's pool, where the caller cannot touch it
	if(!(r=ipcbus_conn_fill(server,d,&msg,NULL))&&
		!(r=ipcbus_prepare(ipcbus_conn_payload(server,d),msg.data.len,msg.files,msg.nfiles,files))){
		r=ipcbus_conn_attach(server,d,files,msg.nfiles);
		ipcbus_files_put(files,msg.nfiles);
	}
	// copied from where it was checked, still the kernel's until it is queued
	if(!r&&!(p->method->flags&IPCBUS_REG_SECRET))
		ipcbus_monitor(p->method->entry,&msg,ipcbus_conn_payload(server,d));
	spinlock_lock(&server->lock);
	// closed or withdrawn while it was being written
	if(!r&&(server->closed||p->method->dead||!p->in_server))r=ECONNRESET;
	if(r){
		ipcbus_conn_discard_locked(server,d,&trash);
		if(p->in_server){
			hashmap_del(&server->calls,&p->snode,call_hash(p->id));
			p->in_server=false;
			server->ncalls--;
			put=true;
		}
	}else{
		d->state=IPCBUS_DESC_QUEUED;
		ipcbus_conn_queue_locked(server,&d->q);
	}
	spinlock_unlock(&server->lock);
	ipcbus_conn_flush(server,&trash);
	if(put)ipcbus_pending_put(p);
	if(r)ipcbus_call_abandon(p);
	return r;
}

// who makes a one way call, with cred's groups, as its server checks when it reads it
static ipcbus_snap*caller_snap(const ipcbus_sender*who,const perm_cred*cred){
	perm_cred stamp={.uid=who->uid,.gid=who->gid,
		.ruid=who->ruid,.rgid=who->rgid,
		.caps=who->caps,.permitted=who->permitted,
		.invalid=who->invalid,
		.role=who->role,
		.service_grants=who->service_grants,
		.ngroups=cred?MIN(cred->ngroups,(uint32_t)TASK_NGROUPS):0};
	ipcbus_snap*snap;
	if(cred)memcpy(stamp.groups,cred->groups,stamp.ngroups*sizeof(stamp.groups[0]));
	strlcpy(stamp.role_unit,who->role_unit,sizeof(stamp.role_unit));
	if(!(snap=ipcbus_snap_new(&stamp,MM_ALLOC_DEFAULT)))return NULL;
	snap->pid=who->pid;
	snap->start_ns=who->start_ns;
	return snap;
}

/*
 * A one way call: queued in the server as any call is, checked where it
 * lands and with its descriptors, but with no call waiting on it, so
 * nothing answers it and nothing is kept once it is queued.
 */
int ipcbus_call_oneway(ipcbus_method*m,const ipcbus_msg*in,const perm_cred*cred){
	file*files[IPCBUS_MAX_FDS];
	ipcbus_conn*server=m->conn;
	ipcbus_msg msg=*in;
	ipcbus_desc*d=NULL;
	ipcbus_snap*snap;
	int r;
	msg.type=m->call_type;
	if(m->flags&IPCBUS_REG_SECRET)msg.flags|=IPCBUS_MSGF_SECRET;
	msg.flags|=IPCBUS_MSGF_NOREPLY;
	msg.cookie=m->cookie;
	msg.call_id=0;
	// before it takes any room: without one it could not be checked, so it is not queued
	if(!(snap=caller_snap(&msg.who,cred)))return ENOMEM;
	spinlock_lock(&server->lock);
	if(m->dead)r=ENOENT;
	else if(server->closed)r=ECONNRESET;
	else if(!(r=ipcbus_conn_reserve_locked(server,&msg,&d))){
		d->method=m;
		d->method_ref=ipcbus_method_get(m);
		d->snap=snap;
	}
	spinlock_unlock(&server->lock);
	if(r){
		ipcbus_snap_put(snap);
		return r;
	}
	if(!(r=ipcbus_conn_fill(server,d,&msg,NULL))&&
		!(r=ipcbus_prepare(ipcbus_conn_payload(server,d),msg.data.len,msg.files,msg.nfiles,files))){
		r=ipcbus_conn_attach(server,d,files,msg.nfiles);
		ipcbus_files_put(files,msg.nfiles);
	}
	if(!r&&!(m->flags&IPCBUS_REG_SECRET))ipcbus_monitor(m->entry,&msg,ipcbus_conn_payload(server,d));
	// a server that went meanwhile drops it
	r=ipcbus_conn_commit(server,d,r);
	return r==EPIPE?ECONNRESET:r;
}

int ipcbus_call_wait(ipcbus_pending*p,int timeout_ms){
	uint64_t deadline=0,now;
	int r=0,w;
	if(timeout_ms>0)deadline=timer_read_milliseconds()+(uint64_t)timeout_ms;
	spinlock_lock(&p->lock);
	while(p->state!=IPCBUS_PEND_DONE){
		if(p->state==IPCBUS_PEND_WAITING){
			/*
			 * Given up on under the same lock the state was seen under: a
			 * server claiming it a moment later finds it abandoned, and one
			 * that already did is waited for below.
			 */
			if(r){
				p->state=IPCBUS_PEND_ABANDONED;
				spinlock_unlock(&p->lock);
				call_leave(p,true);
				if(r==ETIMEDOUT&&__atomic_exchange_n(&p->method->last_error,r,__ATOMIC_ACQ_REL)!=r)
					log_warning("unavailable path=%s name=%s service=%llu pid=%d stage=call error=%d",
						p->method->entry->key,p->method->entry->name,
						(unsigned long long)p->method->owner.bus,p->method->owner.pid,r);
				return r;
			}
			/* A caller waiting for an answer, such as one to Boot, must not hold up an OS handoff. */
			if(timeout_ms>0){
				if((now=timer_read_milliseconds())>=deadline){
					r=ETIMEDOUT;
					continue;
				}
				w=sched_handoff_wait(&p->wq,&p->lock,NULL,deadline-now);
				if(w==ENOTSUP)w=wait_queue_wait_guarded_timeout(&p->wq,&p->lock,deadline-now);
				if(w==ETIMEDOUT)w=0;
			}else if((w=sched_handoff_wait(&p->wq,&p->lock,NULL,0))==ENOTSUP)
				w=wait_queue_wait_guarded(&p->wq,&p->lock);
			if(w==EINTR)r=EINTR;
			continue;
		}
		// claimed: the answer is being written into our memory, see it land
		(void)wait_queue_wait_guarded_uninterruptible(&p->wq,&p->lock);
	}
	spinlock_unlock(&p->lock);
	__atomic_store_n(&p->method->last_error,
		p->error==ETIMEDOUT||p->error==ECONNRESET?p->error:0,__ATOMIC_RELEASE);
	return p->error;
}

/*
 * What the caller is told when an answer could not be delivered: a fault
 * in the server's own buffer is EIO, an answer that is not a well formed
 * value is EBADMSG, anything else is passed on.
 */
static int caller_error(int r){
	if(r==EFAULT)return EIO;
	if(r==EINVAL||r==EBADF||r==EACCES)return EBADMSG;
	return r;
}

/*
 * Check an answer where it landed, and that an error answer is shaped as
 * one; on success files holds what the check took, which an error answer
 * of the wrong shape gives back.
 */
static int prepare_answer(uint8_t*at,const ipcbus_msg*msg,file**files){
	int r=ipcbus_prepare(at,msg->data.len,msg->files,msg->nfiles,files);
	if(r||!(msg->flags&IPCBUS_MSGF_ERROR))return r;
	if((r=ipcbus_error_check(at,msg->data.len)))ipcbus_files_put(files,msg->nfiles);
	return r;
}

// a monitor's copy of an answer, read from where it landed and was checked
static void monitor_answer(const ipcbus_pending*p,int32_t status,const ipcbus_msg*msg,const void*payload){
	if(p->method->flags&IPCBUS_REG_SECRET)return;
	ipcbus_msg copy={
		.type=IPCBUS_MSG_REPLY,
		.flags=msg->flags&IPCBUS_MSGF_ERROR,
		.call_id=p->id,
		.status=status,
		.who=msg->who,
		.data={.len=msg->data.len},
	};
	ipcbus_monitor(p->method->entry,&copy,payload);
}

/*
 * An answer into the caller's pool. Reading the server's own memory can
 * fault, which is the server's failure, returned; the pool being too small
 * (EMSGSIZE) or full for now (ENOBUFS) is only the caller's, in *error.
 */
static int spill_answer(ipcbus_conn*caller,const ipcbus_msg*msg,ipcbus_desc**d,int*error){
	int r=ipcbus_conn_spill(caller,msg,NULL,d);
	if(r==EFAULT){
		*error=caller_error(r);
		return r;
	}
	*error=r;
	return 0;
}

/*
 * A synchronous answer, from the server's context. A short one is staged
 * in the call, or written into a kernel caller's buffer, a longer one
 * goes to the caller's pool, where it stays the kernel's until the caller
 * is handed it; it is checked where it lands either way.
 */
static int answer_sync(ipcbus_pending*p,int32_t status,const ipcbus_msg*msg,int*error){
	file*files[IPCBUS_MAX_FDS];
	ipcbus_conn*caller=p->caller;
	size_t len=msg->data.len;
	ipcbus_desc*d=NULL;
	uint8_t*at;
	int r;
	*error=0;
	p->reply_len=(uint32_t)len;
	if(len<=p->reply_cap){
		at=p->dst==IPCBUS_DST_KERNEL?p->kbuf:(uint8_t*)p->inline_buf;
		r=ipcbus_src_read(&msg->data,0,at,len);
	}else if(!caller||caller->kernel){
		*error=EMSGSIZE;
		return 0;
	}else{
		ipcbus_msg spill=*msg;
		spill.type=IPCBUS_MSG_REPLY;
		if(p->secret)spill.flags|=IPCBUS_MSGF_SECRET;
		spill.status=status;
		spill.call_id=p->id;
		// a synchronous answer's descriptors go back with the call itself
		spill.nfiles=0;
		spill.files=NULL;
		if((r=spill_answer(caller,&spill,&d,error))||!d)return r;
		at=ipcbus_conn_payload(caller,d);
	}
	if(!r)r=prepare_answer(at,msg,files);
	if(d){
		if(r)ipcbus_conn_drop(caller,d);
		else p->spill=d;
	}
	if(r){
		*error=caller_error(r);
		return r;
	}
	p->reply_flags=(msg->flags&IPCBUS_MSGF_ERROR)|(p->secret?IPCBUS_MSGF_SECRET:0);
	monitor_answer(p,status,msg,at);
	if(!msg->nfiles)return 0;
	/* A kernel caller has no table; its call takes the files as handles. */
	memcpy(p->files,files,sizeof(*files)*msg->nfiles);
	p->nfiles=msg->nfiles;
	return 0;
}

// an asynchronous answer, as a REPLY in the caller's queue
static int answer_async(ipcbus_pending*p,int32_t status,const ipcbus_msg*msg,int*error){
	list_queue trash=list_queue_initiator;
	file*files[IPCBUS_MAX_FDS];
	ipcbus_conn*caller=p->caller;
	ipcbus_msg reply=*msg;
	ipcbus_desc*d=NULL;
	bool cancelled;
	int r;
	*error=0;
	reply.type=IPCBUS_MSG_REPLY;
	if(p->secret)reply.flags|=IPCBUS_MSGF_SECRET;
	reply.cookie=p->cookie;
	reply.call_id=p->id;
	reply.status=status;
	// one cancelled after this is dropped when it is finished
	spinlock_lock(&caller->lock);
	cancelled=p->cancelled;
	spinlock_unlock(&caller->lock);
	if(cancelled)return 0;
	if((r=spill_answer(caller,&reply,&d,error))||!d)return r;
	if(!(r=prepare_answer(ipcbus_conn_payload(caller,d),msg,files))){
		if(ipcbus_conn_attach(caller,d,files,msg->nfiles))*error=ENOMEM;
		ipcbus_files_put(files,msg->nfiles);
		monitor_answer(p,status,msg,ipcbus_conn_payload(caller,d));
	}
	spinlock_lock(&caller->lock);
	if(r||*error)ipcbus_conn_discard_locked(caller,d,&trash);
	else{
		d->pending=ipcbus_pending_get(p);
		p->reply_desc=d;
	}
	spinlock_unlock(&caller->lock);
	ipcbus_conn_flush(caller,&trash);
	if(r)*error=caller_error(r);
	return r;
}

int ipcbus_call_authorized(ipcbus_conn*server,uint64_t call_id,struct ipcbus_call_subject*subject){
	ipcbus_pending*p=NULL;
	spinlock_lock(&server->lock);
	for(list*l=hashmap_bucket(&server->calls,call_hash(call_id));l;l=list_next(l)){
		ipcbus_pending*at=container_of(l,ipcbus_pending,snode);
		if(at->id==call_id&&at->received){p=ipcbus_pending_get(at);break;}
	}
	spinlock_unlock(&server->lock);
	if(!p)return ENOENT;
	bool allowed=ipcbus_perm_allows(p->method->entry,&p->method->perm,
		&p->cred,PERM_EXEC)&&(p->method->required_cap>NS_CAP_LAST||
		(p->cred.caps&(UINT64_C(1)<<p->method->required_cap)));
	if(allowed&&subject){
		subject->effective_caps=p->cred.caps;
		subject->role=p->cred.role;
		subject->member=perm_cred_in_group(&p->cred,subject->gid);
		strlcpy(subject->unit,p->cred.unit,sizeof(subject->unit));
	}
	ipcbus_pending_put(p);
	return allowed?0:EACCES;
}

int ipcbus_reply(ipcbus_conn*server,uint64_t call_id,int32_t status,const ipcbus_msg*msg){
	ipcbus_pending*p=NULL;
	bool claimed;
	int r,error;
	spinlock_lock(&server->lock);
	for(list*l=hashmap_bucket(&server->calls,call_hash(call_id));l;l=list_next(l)){
		ipcbus_pending*at=container_of(l,ipcbus_pending,snode);
		if(at->id==call_id&&at->received){
			p=at;
			break;
		}
	}
	if(p){
		// the table's reference is ours now
		hashmap_del(&server->calls,&p->snode,call_hash(call_id));
		p->in_server=false;
		server->ncalls--;
	}
	spinlock_unlock(&server->lock);
	if(!p)return ENOENT;
	spinlock_lock(&p->lock);
	if((claimed=p->state==IPCBUS_PEND_WAITING))p->state=IPCBUS_PEND_CLAIMED;
	spinlock_unlock(&p->lock);
	if(!claimed){
		// the caller gave up in the meantime
		ipcbus_pending_put(p);
		return ENOENT;
	}
	r=p->async?answer_async(p,status,msg,&error):answer_sync(p,status,msg,&error);
	ipcbus_call_finish(p,error,status);
	ipcbus_pending_put(p);
	return r;
}
