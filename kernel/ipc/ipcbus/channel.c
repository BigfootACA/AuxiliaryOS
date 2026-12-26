/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS channels and subscriptions
 *
 * Sending never waits for a subscriber. One whose queue is full, or whose
 * pool is, loses the event and is told how many it lost; the others are
 * not held back by it. The sender's bytes are read once, into the first
 * subscriber's pool, and copied from there to the rest.
 *
 * A subscription names a channel or, watching it, a property or method;
 * it is told when the object comes and goes, and gets what it sends.
 * Others hang on a path prefix instead, on one list for all of them: those
 * that get every channel's events or every property's changes under it,
 * those that watch names come and go, and monitors. Each message these get
 * says the name it is about. Sending looks at the list only while there is
 * someone on it who wants what is sent.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"
#include<kernel/ns/capable.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/task/handoff.h>
#include<kernel/sensors/sensor.h>
#include<kernel/task/task-api.h>

#define SEND_STACK 16

unsigned ipcbus_alive_subs;
static uint64_t read_guard_sequence;

static bool sub_perm_allows(const ipcbus_sub*sub,const ipcbus_perm*perm,const perm_cred*cred){
	if(perm&&perm->publication&&sub->conn->kernel){
		if(perm->owner_bus&&sub->conn->id!=perm->owner_bus)return false;
		cred=NULL;
	}
	return ipcbus_perm_allows_locked(perm,cred,PERM_READ);
}

static bool sub_monitor_allows(const ipcbus_sub*sub,const ipcbus_entry*entry,
	const ipcbus_perm*perm,const perm_cred*cred){
	unsigned want=entry&&entry->kind==IPCBUS_KIND_METHOD?PERM_EXEC:PERM_READ;
	if(perm&&perm->publication&&sub->conn->kernel){
		if(perm->owner_bus&&sub->conn->id!=perm->owner_bus)return false;
		cred=NULL;
	}
	return (!perm||!perm->read_guard||sub->read_guard==perm->read_guard)&&
		ipcbus_perm_allows_locked(perm,cred,want);
}

static bool sub_may_read(const ipcbus_sub*sub,const ipcbus_perm*perm,const perm_cred*cred){
	return (!perm||!perm->read_guard||sub->read_guard==perm->read_guard)&&sub_perm_allows(sub,perm,cred);
}

static bool property_may_read_entry(const ipcbus_entry*entry,const perm_cred*cred){
	return !entry->prop||(!entry->prop->scoped&&
		ipcbus_property_allows(entry->prop,cred,PERM_READ));
}

static bool sub_may_read_entry(const ipcbus_sub*sub,const ipcbus_entry*entry,
	const ipcbus_perm*perm,const perm_cred*cred){
	return sub_may_read(sub,perm,cred)&&property_may_read_entry(entry,cred);
}

static void sub_refresh_cred(const ipcbus_sub*sub,perm_cred*cred);
static void sub_refresh_cred_locked(const ipcbus_sub*sub,perm_cred*cred);

/*
 * Subscriptions to prefixes, under ipcbus_prefix_lock, which comes after
 * entry->lock: apart by what they are for, so a send looks only at those
 * that get what is sent, however many watch names or activate. In each,
 * by a hash of the prefix: what a name is under is found by looking up
 * each prefix of its path, as many as it has components, not by looking
 * at every subscription there is, as every send, write and call does.
 */
#define PREFIX_BUCKETS 256U

typedef struct prefix_index{
	list_queue buckets[PREFIX_BUCKETS];
}prefix_index;

static spinlock ipcbus_prefix_lock=spinlock_initiator;
static prefix_index prefix_sending,prefix_naming,prefix_activating;
// how many of them get what is sent, how many monitor, how many watch names, how many activate
static unsigned prefix_senders,prefix_monitors,prefix_names,prefix_activators;

/*
 * Counts activators coming and going: a request asked of one that went
 * since, its queue and the request with it, or that another would be
 * asked now, is asked again by whoever waits for it.
 */
static uint32_t activators_gen;

// what counts a subscription to a prefix goes into
static unsigned*prefix_count(uint8_t mode){
	return mode==IPCBUS_SUB_NAMES?&prefix_names:mode==IPCBUS_SUB_ACTIVATOR?&prefix_activators:&prefix_senders;
}

// and the index it is in: monitors are in the one of those that get what is sent
static prefix_index*prefix_list(uint8_t mode){
	return mode==IPCBUS_SUB_NAMES?&prefix_naming:mode==IPCBUS_SUB_ACTIVATOR?&prefix_activating:&prefix_sending;
}

/*
 * The key the buckets are hashed under, ipcbus_prefix_lock held: none
 * chosen by a user to fall in one bucket, as the walk of every send then
 * would look at them all. A weak one until the generator is ready, a
 * strong one from then on, everything put where it hashes to then.
 */
static uint64_t prefix_key[2];
static bool prefix_keyed,prefix_strong;

// the bucket of a prefix of len bytes
static list_queue*prefix_bucket(prefix_index*idx,const char*prefix,size_t len){
	if(!prefix_keyed){
		prefix_key[0]=timer_read_tick()^(uint64_t)(uintptr_t)idx;
		prefix_key[1]=timer_read_tick()*UINT64_C(0x9E3779B97F4A7C15);
		prefix_keyed=true;
	}
	return &idx->buckets[ipcbus_siphash(prefix_key,prefix,len)&(PREFIX_BUCKETS-1)];
}

static void prefix_rehash_locked(prefix_index*idx){
	list_queue all=list_queue_initiator;
	list*l;
	for(size_t i=0;i<PREFIX_BUCKETS;i++)while((l=list_queue_pop(&idx->buckets[i])))list_queue_push(&all,l);
	while((l=list_queue_pop(&all))){
		ipcbus_sub*sub=container_of(l,ipcbus_sub,pnode);
		list_queue_push(prefix_bucket(idx,sub->prefix,sub->prefix_len),l);
	}
}

// a key from the generator once it is ready, for good; read with no lock held, as the generator takes its own
static void prefix_key_strengthen(void){
	uint64_t k[2];
	if(__atomic_load_n(&prefix_strong,__ATOMIC_ACQUIRE)||!hwrng_random_ready())return;
	if(hwrng_read_random(k,sizeof(k),true))return;
	spinlock_lock(&ipcbus_prefix_lock);
	if(!prefix_strong){
		prefix_key[0]=k[0];
		prefix_key[1]=k[1];
		prefix_keyed=true;
		prefix_rehash_locked(&prefix_sending);
		prefix_rehash_locked(&prefix_naming);
		prefix_rehash_locked(&prefix_activating);
		__atomic_store_n(&prefix_strong,true,__ATOMIC_RELEASE);
	}
	spinlock_unlock(&ipcbus_prefix_lock);
}

/*
 * A walk of the subscriptions in an index that e is at or under: "/",
 * then the path to each of its components in turn, its own path last,
 * each looked up in its bucket.
 */
typedef struct prefix_walk{
	prefix_index*idx;
	const ipcbus_entry*e;
	// e's path's length, and the length of the prefix looked at now, 0 before the first
	size_t plen,len;
	list*at;
}prefix_walk;

static prefix_walk prefix_walk_of(prefix_index*idx,const ipcbus_entry*e){
	return (prefix_walk){.idx=idx,.e=e,.plen=(size_t)(e->name-e->key)-1};
}

// the next subscription of the walk, NULL at its end; ipcbus_prefix_lock held
static ipcbus_sub*prefix_next(prefix_walk*w){
	for(;;){
		while(w->at){
			ipcbus_sub*sub=container_of(w->at,ipcbus_sub,pnode);
			w->at=list_next(w->at);
			if(sub->prefix_len==w->len&&!memcmp(sub->prefix,w->e->key,w->len))return sub;
		}
		if(!w->len)w->len=1;
		else if(w->len<w->plen){
			size_t next=w->len+1;
			while(next<w->plen&&w->e->key[next]!='/')next++;
			w->len=next;
		}else return NULL;
		w->at=prefix_bucket(w->idx,w->e->key,w->len)->head;
	}
}

ipcbus_sub*ipcbus_sub_get(ipcbus_sub*sub){
	if(sub)__atomic_add_fetch(&sub->refs,1,__ATOMIC_RELAXED);
	return sub;
}

void ipcbus_sub_put(ipcbus_sub*sub){
	if(!sub||__atomic_sub_fetch(&sub->refs,1,__ATOMIC_ACQ_REL))return;
	ipcbus_entry_put(sub->entry);
	ipcbus_name_uncharge(&sub->charged);
	ipcbus_conn_put(sub->conn);
	task_put(sub->maker);
	if(sub->bus)file_unref(sub->bus);
	free(sub->prefix);
	free(sub);
	__atomic_sub_fetch(&ipcbus_alive_subs,1,__ATOMIC_RELAXED);
}

/*
 * Note a change in a record of the subscription's, conn->lock held: the
 * one queued last if nothing was queued for it since, else one at the end,
 * so the change never overtakes what was sent before it.
 */
static ipcbus_subctl*sub_report_locked(ipcbus_sub*sub,uint8_t bit){
	ipcbus_conn*conn=sub->conn;
	ipcbus_subctl*c=&sub->ctl[sub->last],*other=&sub->ctl[sub->last^1];
	if(sub->dead||conn->closed)return NULL;
	if(c->q.queued&&c->mark!=sub->sent){
		if(!other->q.queued){
			sub->last^=1;
			c=other;
		}else{
			list_queue_remove(&conn->queue,&c->q.node);
			c->q.queued=false;
		}
	}
	c->bits|=bit;
	if(bit==IPCBUS_SUBCTL_UP)c->up_last=true;
	else if(bit==IPCBUS_SUBCTL_HANGUP)c->up_last=false;
	c->mark=sub->sent;
	if(!c->q.queued){
		sub_refresh_cred_locked(sub,&c->cred);
		ipcbus_conn_queue_locked(conn,&c->q);
	}
	return c;
}

static void sub_report(ipcbus_sub*sub,uint8_t bit){
	spinlock_lock(&sub->conn->lock);
	(void)sub_report_locked(sub,bit);
	spinlock_unlock(&sub->conn->lock);
}

// counted on the record that tells of it, which a record moved to the end takes along
static void sub_lose_locked(ipcbus_sub*sub){
	ipcbus_subctl*c=sub_report_locked(sub,IPCBUS_SUBCTL_LOST);
	if(c)c->lost++;
}

// whether e is the prefix a subscription hangs on or below it
static bool under(const ipcbus_sub*sub,const ipcbus_entry*e){
	return ipcbus_path_under(e,sub->prefix,sub->prefix_len);
}

// who the subscription reads as now, before the bound of its bus; false when that is fixed
static bool sub_reader_cred(const ipcbus_sub*sub,perm_cred*cred){
	if(!sub->conn->kernel&&sub->principal.pid&&
		ipcbus_cred_live(sub->conn,&sub->principal,cred))return true;
	if(sub->maker){
		sched_lock_acquire();
		if(sub->maker->exiting||sub->maker->state==TASK_ZOMBIE||
			sub->maker->state==TASK_DEAD)
			*cred=(perm_cred){.uid=UINT32_MAX,.gid=UINT32_MAX};
		else
			perm_cred_task(cred,sub->maker);
		sched_lock_release();
		return true;
	}
	*cred=sub->cred;
	return false;
}

/* A live reader, never more than the bus was opened with. */
static void sub_refresh_cred(const ipcbus_sub*sub,perm_cred*cred){
	if(!sub||!cred)return;
	if(sub_reader_cred(sub,cred)&&!ipcbus_conn_cred_bound(sub->conn,cred,cred))
		ipcbus_cred_invalid(cred);
	cred->bus=sub->conn->id;
}

// the same with conn->lock held
static void sub_refresh_cred_locked(const ipcbus_sub*sub,perm_cred*cred){
	if(sub_reader_cred(sub,cred))(void)ipcbus_conn_cred_bound_locked(sub->conn,cred,cred);
	cred->bus=sub->conn->id;
}

static bool sub_policy_may_see(const ipcbus_sub*sub,const char*path,
	const perm_cred*cred){
	return sub->conn->kernel||ipcbus_policy_may_see_path(path,cred);
}

bool ipcbus_sub_may_see(const ipcbus_sub*sub,const char*path){
	perm_cred cred;
	if(!sub||!path||!ipcbus_policy_path_allowed(path,sub->conn->kernel))return false;
	if(sub->conn->kernel)return true;
	sub_refresh_cred(sub,&cred);
	return ipcbus_policy_may_see_path(path,&cred);
}

bool ipcbus_sub_may_see_locked(const ipcbus_sub*sub,const char*path){
	perm_cred cred;
	if(!sub||!path||!ipcbus_policy_path_allowed(path,sub->conn->kernel))return false;
	if(sub->conn->kernel)return true;
	sub_refresh_cred_locked(sub,&cred);
	return ipcbus_policy_may_see_path(path,&cred);
}

/*
 * Room for msg in the subscription's queue, conn->lock held, with cred as
 * who it is for: an error takes nothing, and the subscriber lost it.
 */
static int sub_reserve_locked(ipcbus_sub*sub,const ipcbus_msg*msg,const perm_cred*cred,ipcbus_desc**out){
	const ipcbus_snap*snap=NULL;
	int r;
	*out=NULL;
	if(sub->queued>=IPCBUS_SUB_QUEUE_MAX)return ENOBUFS;
	// the kernel's own is never checked as it is read, so it loses nothing for want of one
	if(!sub->conn->kernel&&!(snap=ipcbus_conn_snap_locked(sub->conn,cred)))return ENOMEM;
	if((r=ipcbus_conn_reserve_locked(sub->conn,msg,out))){
		ipcbus_snap_put(snap);
		return r;
	}
	(*out)->snap=snap;
	return 0;
}

/*
 * A name came or went, to one watching names, both locks held: a message
 * with no payload, written from kernel memory under the lock, so watchers
 * see one name's comings and goings in the order they happened.
 */
// true when it was queued, false when it was lost or had nobody to go to
static bool name_notice_locked(ipcbus_sub*sub,ipcbus_entry*e,uint16_t type){
	ipcbus_conn*conn=sub->conn;
	ipcbus_msg msg={.type=type,.about=e,.cookie=sub->cookie};
	perm_cred cred;
	ipcbus_desc*d;
	bool queued=false;
	sub_refresh_cred(sub,&cred);
	spinlock_lock(&conn->lock);
	if(!sub->dead&&!conn->closed&&
		(sub->mode!=IPCBUS_SUB_ACTIVATOR||ipcbus_sub_may_see_locked(sub,e->key))){
		if(sub_reserve_locked(sub,&msg,&cred,&d))sub_lose_locked(sub);
		else{
			(void)ipcbus_conn_fill(conn,d,&msg,NULL);
			d->sub=sub;
			d->cookie=sub->cookie;
			d->state=IPCBUS_DESC_QUEUED;
			sub->queued++;
			ipcbus_conn_queue_locked(conn,&d->q);
			sub->sent++;
			queued=true;
		}
	}
	spinlock_unlock(&conn->lock);
	return queued;
}

// a name bound to a bus may hold a token, and is that bus's to know
static bool bound_elsewhere(const ipcbus_perm*perm,uint64_t bus){
	return perm&&perm->owner_bus&&bus!=perm->owner_bus&&bus!=perm->peer_bus;
}

// whether a watcher of this one name is told of it, e->lock held
static bool watch_shown(const ipcbus_sub*sub,const ipcbus_entry*e,const ipcbus_perm*perm){
	perm_cred cred;
	sub_refresh_cred(sub,&cred);
	if(!ipcbus_entry_visible(e,&sub->read_ctx))return false;
	if(perm&&perm->publication)return sub_may_read_entry(sub,e,perm,&cred);
	return !bound_elsewhere(perm,cred.bus)&&property_may_read_entry(e,&cred);
}

// the same for a watcher of the names under a prefix
static bool naming_shown(const ipcbus_sub*sub,const ipcbus_entry*e,const ipcbus_perm*perm){
	perm_cred cred;
	if(!ipcbus_entry_visible(e,&sub->read_ctx))return false;
	sub_refresh_cred(sub,&cred);
	if(perm&&perm->publication&&!sub_may_read(sub,perm,&cred))return false;
	return !bound_elsewhere(perm,cred.bus)&&property_may_read_entry(e,&cred);
}

/*
 * 1 when moving the bus in field, the owner's or the peer's, from one to another
 * shows the name to sub, -1 when it takes it away, 0 when nothing changes for
 * it. e->lock is held, so nobody else sees the field while it is tried both ways.
 */
static int binding_change(const ipcbus_sub*sub,const ipcbus_entry*e,const ipcbus_perm*perm,
	uint64_t*field,uint64_t from,uint64_t to,
	bool(*shown)(const ipcbus_sub*,const ipcbus_entry*,const ipcbus_perm*)){
	*field=from;
	bool was=shown(sub,e,perm);
	*field=to;
	return (int)shown(sub,e,perm)-(int)was;
}

/*
 * Binding decides which buses a name is shown to: it goes for a watcher which
 * loses sight of it and comes for one which gains it.
 */
static void entry_rebind(ipcbus_entry*e,ipcbus_perm*perm,uint64_t*field,uint64_t bus){
	ipcbus_sub*sub;
	int change;
	spinlock_lock(&e->lock);
	const uint64_t old=*field;
	if(old!=bus&&ipcbus_entry_perm_locked(e)==perm){
		for(list*l=e->subs.head;l;l=list_next(l)){
			sub=container_of(l,ipcbus_sub,enode);
			if((change=binding_change(sub,e,perm,field,old,bus,watch_shown)))
				sub_report(sub,change>0?IPCBUS_SUBCTL_UP:IPCBUS_SUBCTL_HANGUP);
		}
		if(__atomic_load_n(&prefix_names,__ATOMIC_RELAXED)){
			spinlock_lock(&ipcbus_prefix_lock);
			for(prefix_walk w=prefix_walk_of(&prefix_naming,e);(sub=prefix_next(&w));)
				if((change=binding_change(sub,e,perm,field,old,bus,naming_shown)))
					name_notice_locked(sub,e,change>0?IPCBUS_MSG_UP:IPCBUS_MSG_HANGUP);
			spinlock_unlock(&ipcbus_prefix_lock);
		}
	}
	*field=bus;
	spinlock_unlock(&e->lock);
}

void ipcbus_entry_bind(ipcbus_entry*e,ipcbus_perm*perm,uint64_t bus){
	entry_rebind(e,perm,&perm->owner_bus,bus);
}

void ipcbus_entry_bind_peer(ipcbus_entry*e,ipcbus_perm*perm,uint64_t bus){
	entry_rebind(e,perm,&perm->peer_bus,bus);
}

void ipcbus_entry_changed_locked(ipcbus_entry*e,bool up){
	ipcbus_entry_changed_perm_locked(e,up,ipcbus_entry_perm_locked(e));
}

void ipcbus_entry_changed_perm_locked(ipcbus_entry*e,bool up,const ipcbus_perm*perm){
	ipcbus_sub*sub;
	for(list*l=e->subs.head;l;l=list_next(l)){
		sub=container_of(l,ipcbus_sub,enode);
		if(watch_shown(sub,e,perm))sub_report(sub,up?IPCBUS_SUBCTL_UP:IPCBUS_SUBCTL_HANGUP);
	}
	if(!__atomic_load_n(&prefix_names,__ATOMIC_RELAXED))return;
	spinlock_lock(&ipcbus_prefix_lock);
	for(prefix_walk w=prefix_walk_of(&prefix_naming,e);(sub=prefix_next(&w));)
		if(naming_shown(sub,e,perm))name_notice_locked(sub,e,up?IPCBUS_MSG_UP:IPCBUS_MSG_HANGUP);
	spinlock_unlock(&ipcbus_prefix_lock);
}

static int channel_create(file*bus,const char*path,const char*name,uint32_t mode,
	uint64_t owner_bus,uint64_t read_caps,ipcbus_kpublication*pub,ipcbus_channel**out){
	ipcbus_channel*ch;
	ipcbus_entry*e;
	int r;
	*out=NULL;
	if(!(ch=zalloc(sizeof(*ch))))return ENOMEM;
	if(bus)ipcbus_sender_current(&ch->owner,ipcbus_conn_from_file(bus));
	if(bus&&ch->owner.invalid){free(ch);return EACCES;}
	ipcbus_perm_init(&ch->perm,bus?&ch->owner:NULL,mode);
	ch->perm.owner_bus=owner_bus;
	ch->perm.publication=ipcbus_kpublication_get(pub);
	ch->perm.read_caps=read_caps;
	if(read_caps)ch->perm.read_guard=__atomic_add_fetch(&read_guard_sequence,1,__ATOMIC_RELAXED);
	if((r=ipcbus_name_charge(bus!=NULL,path,&ch->charged))||(r=ipcbus_entry_get(IPCBUS_KIND_CHANNEL,path,name,true,&e))){
		ipcbus_name_uncharge(&ch->charged);
		ipcbus_sender_put(&ch->owner);
		ipcbus_perm_fini(&ch->perm);
		free(ch);
		return r;
	}
	spinlock_lock(&e->lock);
	if(e->ch){
		spinlock_unlock(&e->lock);
		ipcbus_entry_put(e);
		ipcbus_name_uncharge(&ch->charged);
		ipcbus_sender_put(&ch->owner);
		ipcbus_perm_fini(&ch->perm);
		free(ch);
		return EEXIST;
	}
	ch->entry=e;
	spinlock_init(&ch->send_lock);
	ch->send_wait=wait_queue_initiator("ipcbus-channel-send");
	ch->senders=0;
	ch->revoked=false;
	ch->bus=bus?file_ref(bus):NULL;
	e->ch=ch;
	ipcbus_entry_changed_locked(e,true);
	spinlock_unlock(&e->lock);
	*out=ch;
	return 0;
}

int ipcbus_channel_create_bus(file*bus,const char*path,const char*name,uint32_t mode,
	uint64_t owner_bus,ipcbus_channel**out){
	ipcbus_conn*conn=bus?ipcbus_conn_from_file(bus):NULL;
	int r;
	*out=NULL;
	(void)mutex_lock_uninterruptible(&ipcbus_publication_lock);
	r=conn&&!conn->kernel?ipcbus_path_claim(conn,path):0;
	if(!r)r=channel_create(bus,path,name,mode,owner_bus,0,NULL,out);
	mutex_unlock(&ipcbus_publication_lock);
	return r;
}

int ipcbus_kpublication_channel(ipcbus_kpublication*pub,const char*path,const char*name,
	uint64_t bus,ipcbus_kchannel**out){
	if(!pub||!out||pub->open||pub->count>=ARRAY_SIZE(pub->entries))return EINVAL;
	int error=ipcbus_check_names(path,name);
	if(error)return error;
	mutex_lock_uninterruptible(&ipcbus_publication_lock);
	error=channel_create(NULL,path,name,0444,bus,0,pub,out);
	if(!error)ipcbus_kpublication_add(pub,(*out)->entry);
	mutex_unlock(&ipcbus_publication_lock);
	return error;
}

int ipcbus_channel_create_cap(const char*path,const char*name,uint32_t mode,unsigned cap,ipcbus_channel**out){
	int r;
	*out=NULL;
	if(cap>NS_CAP_LAST)return EINVAL;
	(void)mutex_lock_uninterruptible(&ipcbus_publication_lock);
	r=channel_create(NULL,path,name,mode,0,UINT64_C(1)<<cap,NULL,out);
	mutex_unlock(&ipcbus_publication_lock);
	return r;
}

static void channel_stop(ipcbus_channel*ch);

int ipcbus_channel_create(file*bus,const char*path,const char*name,uint32_t mode,
	ipcbus_channel**out){
	return ipcbus_channel_create_bus(bus,path,name,mode,0,out);
}

void ipcbus_channel_destroy(ipcbus_channel*ch){
	ipcbus_entry*e;
	if(!ch)return;
	channel_stop(ch);
	e=ch->entry;
	spinlock_lock(&e->lock);
	if(e->ch==ch){
		e->ch=NULL;
		ipcbus_entry_changed_perm_locked(e,false,&ch->perm);
	}
	spinlock_unlock(&e->lock);
	ipcbus_entry_put(e);
	ipcbus_name_uncharge(&ch->charged);
	if(ch->bus)file_unref(ch->bus);
	ipcbus_pvalue_put(ch->desc);
	ipcbus_sender_put(&ch->owner);
	ipcbus_perm_fini(&ch->perm);
	free(ch);
}

static int channel_send_begin(ipcbus_channel*ch){
	int r=0;
	spinlock_lock(&ch->send_lock);
	if(ch->revoked)r=ECANCELED;
	else ch->senders++;
	spinlock_unlock(&ch->send_lock);
	return r;
}

static void channel_send_end(ipcbus_channel*ch){
	spinlock_lock(&ch->send_lock);
	WARN_ON(!ch->senders);
	if(ch->senders&&!--ch->senders)wait_queue_wake_all(&ch->send_wait);
	spinlock_unlock(&ch->send_lock);
}

static void channel_wait_senders(ipcbus_channel*ch){
	spinlock_lock(&ch->send_lock);
	while(ch->senders)
		(void)wait_queue_wait_guarded_uninterruptible(&ch->send_wait,
			&ch->send_lock);
	spinlock_unlock(&ch->send_lock);
}

static void channel_stop(ipcbus_channel*ch){
	spinlock_lock(&ch->send_lock);
	ch->revoked=true;
	spinlock_unlock(&ch->send_lock);
	channel_wait_senders(ch);
}

static void channel_discard_sub_queue(ipcbus_sub*sub,list_queue*trash){
	ipcbus_conn*conn=sub->conn;
	spinlock_lock(&conn->lock);
	for(list*q=conn->queue.head;q;){
		list*next=list_next(q);
		ipcbus_qnode*node=container_of(q,ipcbus_qnode,node);
		if(node->kind==IPCBUS_Q_DESC){
			ipcbus_desc*d=container_of(node,ipcbus_desc,q);
			if(d->sub==sub)ipcbus_conn_discard_locked(conn,d,trash);
		}
		q=next;
	}
	spinlock_unlock(&conn->lock);
	ipcbus_conn_flush(conn,trash);
}

/*
 * Entry and prefix locks protect the subscription lists only.  Do not hold
 * either while taking conn->lock: send_to_targets takes conn->lock after it
 * has dropped the entry/prefix locks, and reversing that order deadlocks a
 * sender against revoke.
 */
static ipcbus_sub*channel_next_entry_sub(ipcbus_entry*e,uint64_t serial){
	ipcbus_sub*found=NULL;
	spinlock_lock(&e->lock);
	for(list*l=e->subs.head;l;l=list_next(l)){
		ipcbus_sub*sub=container_of(l,ipcbus_sub,enode);
		if(sub->serial>serial&&(!found||sub->serial<found->serial))found=sub;
	}
	if(found)ipcbus_sub_get(found);
	spinlock_unlock(&e->lock);
	return found;
}

static ipcbus_sub*channel_next_prefix_sub(ipcbus_entry*e,uint64_t serial){
	ipcbus_sub*found=NULL;
	prefix_index*indexes[]={&prefix_sending,&prefix_naming,&prefix_activating};
	spinlock_lock(&ipcbus_prefix_lock);
	for(size_t i=0;i<ARRAY_SIZE(indexes);i++){
		prefix_index*idx=indexes[i];
		for(size_t b=0;b<PREFIX_BUCKETS;b++)
			for(list*l=idx->buckets[b].head;l;l=list_next(l)){
				ipcbus_sub*sub=container_of(l,ipcbus_sub,pnode);
				if(sub->serial>serial&&under(sub,e)&&
				   (!found||sub->serial<found->serial))found=sub;
			}
	}
	if(found)ipcbus_sub_get(found);
	spinlock_unlock(&ipcbus_prefix_lock);
	return found;
}

static void channel_discard_subscriptions(ipcbus_entry*e,list_queue*trash){
	uint64_t serial=0;
	for(;;){
		ipcbus_sub*sub=channel_next_entry_sub(e,serial);
		if(!sub)break;
		serial=sub->serial;
		channel_discard_sub_queue(sub,trash);
		ipcbus_sub_put(sub);
	}
	serial=0;
	for(;;){
		ipcbus_sub*sub=channel_next_prefix_sub(e,serial);
		if(!sub)break;
		serial=sub->serial;
		channel_discard_sub_queue(sub,trash);
		ipcbus_sub_put(sub);
	}
}

void ipcbus_channel_revoke(ipcbus_channel*ch){
	ipcbus_entry*e;
	list_queue trash=list_queue_initiator;
	if(!ch)return;
	e=ch->entry;
	channel_stop(ch);
	channel_discard_subscriptions(e,&trash);
}

ipcbus_sub*ipcbus_sub_new(ipcbus_conn*conn,ipcbus_entry*e,uint64_t cookie,int*error){
	ipcbus_sub*sub;
	static uint64_t last_serial;
	if(error)*error=ENOMEM;
	if(!(sub=zalloc(sizeof(*sub))))return NULL;
	__atomic_add_fetch(&ipcbus_alive_subs,1,__ATOMIC_RELAXED);
	sub->refs=1;
	sub->serial=__atomic_add_fetch(&last_serial,1,__ATOMIC_RELAXED);
	sub->entry=e?ipcbus_entry_ref(e):NULL;
	sub->conn=ipcbus_conn_get(conn);
	sub->maker=conn->kernel?NULL:task_get(task_current());
	sub->cookie=cookie;
	sub->mode=IPCBUS_SUB_NAME;
	ipcbus_read_current(&sub->read_ctx,conn);
	if(conn->kernel){
		sub->cred=(perm_cred){.bus=conn->id,.caps=NS_CAP_FULL,.kernel=true};
		sub->kernel_cred=sub->cred;
		security_subject_capture(NULL,&sub->cred.security);
	}else{
		perm_cred current;
		perm_cred_current(&current);
		if(!ipcbus_conn_cred_bound(conn,&current,&sub->cred)){
			ipcbus_sub_put(sub);
			if(error)*error=EACCES;
			return NULL;
		}
		sub->cred.bus=conn->id;
		ipcbus_read_bound(&sub->read_ctx,conn,&sub->cred);
		ipcbus_principal_current(&sub->principal);
	}
	if(e&&ipcbus_entry_sensitive(e))__atomic_store_n(&conn->sensitive,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<2;i++){
		sub->ctl[i].q.kind=IPCBUS_Q_SUB;
		sub->ctl[i].sub=sub;
	}
	return sub;
}

int ipcbus_sub_create(ipcbus_conn*conn,file*bus,uint8_t kind,const char*path,const char*name,uint64_t cookie,ipcbus_sub**out){
	bool watch=kind==IPCBUS_KIND_PROPERTY;
	ipcbus_pvalue*first=NULL;
	ipcbus_property*property=NULL;
	ipcbus_sub*sub;
	ipcbus_entry*e;
	ipcbus_charge charged;
	uint64_t read_caps=0,read_guard=0;
	int r;
	*out=NULL;
	if((r=ipcbus_namespace_prepare(path)))return r;
	if((r=ipcbus_name_charge(!conn->kernel,path,&charged)))return r;
	if((r=ipcbus_entry_get(kind,path,name,true,&e))){
		ipcbus_name_uncharge(&charged);
		return r;
	}
	spinlock_lock(&e->lock);
	const ipcbus_perm*perm=ipcbus_entry_perm_locked(e);
	if(perm)read_caps=perm->read_caps,read_guard=perm->read_guard;
	spinlock_unlock(&e->lock);
	if((r=security_ipcbus_channel_subscribe(conn,e,0))){
		ipcbus_entry_put(e);ipcbus_name_uncharge(&charged);return r;
	}
	if(!conn->kernel)for(unsigned cap=0;cap<=NS_CAP_LAST;cap++){
		if((read_caps&(UINT64_C(1)<<cap))&&!task_capable(task_current(),cap)){
			ipcbus_entry_put(e);ipcbus_name_uncharge(&charged);return EACCES;
		}
	}
	if(!(sub=ipcbus_sub_new(conn,e,cookie,&r))){
		ipcbus_entry_put(e);
		ipcbus_name_uncharge(&charged);
		return r;
	}
	if(!ipcbus_entry_visible(e,&sub->read_ctx)){
		ipcbus_sub_put(sub);
		ipcbus_entry_put(e);
		ipcbus_name_uncharge(&charged);
		return EACCES;
	}
	// given back with it, whichever way it goes from here
	sub->charged=charged;
	sub->read_guard=read_guard;
	if(conn->kernel){
		sub->cred.caps=read_caps;
		sub->kernel_cred.caps=read_caps;
	}
	sub->bus=bus?file_ref(bus):NULL;
	// a watcher's first value goes ahead of every write that follows it
	if(watch&&(r=mutex_lock(&e->wlock))){
		ipcbus_sub_put(sub);
		ipcbus_entry_put(e);
		return r;
	}
	perm_cred cred;
	sub_refresh_cred(sub,&cred);
	spinlock_lock(&e->lock);
	// watching a method only says whether it is there, which anyone may see
	if((e->prop&&e->prop->scoped)||
		(kind==IPCBUS_KIND_METHOD&&e->m&&e->m->perm.publication&&!sub_may_read(sub,&e->m->perm,&cred))||
		(e->prop&&e->prop->required_cap<=NS_CAP_LAST&&
			!(cred.caps&(UINT64_C(1)<<e->prop->required_cap)))||
		(kind!=IPCBUS_KIND_METHOD&&!sub_may_read_entry(sub,e,ipcbus_entry_perm_locked(e),&cred))){
		spinlock_unlock(&e->lock);
		if(watch)mutex_unlock(&e->wlock);
		ipcbus_sub_put(sub);
		ipcbus_entry_put(e);
		return EACCES;
	}
	list_queue_push(&e->subs,&sub->enode);
	sub->linked=true;
	// an object that is already there is reported as coming up
	if((e->ch||e->m||e->prop)&&!bound_elsewhere(ipcbus_entry_perm_locked(e),cred.bus))
		sub_report(sub,IPCBUS_SUBCTL_UP);
	if(e->prop){first=ipcbus_pvalue_get(e->prop->value);property=ipcbus_property_get(e->prop);}
	spinlock_unlock(&e->lock);
	if(first){
		ipcbus_msg msg;
		if(!ipcbus_property_refresh(property,&first,&sub->read_ctx)){
			ipcbus_pvalue_msg(first,&msg);
			(void)ipcbus_entry_send(e,&msg,0,sub);
		}
		ipcbus_pvalue_put(first);
	}
	ipcbus_property_put(property);
	if(watch)mutex_unlock(&e->wlock);
	ipcbus_entry_put(e);
	*out=sub;
	return 0;
}

static int prefix_check(const char*prefix,uint8_t mode,uint8_t kind,const perm_cred*cred){
	size_t total=0,n=0;
	ipcbus_entry**entries=NULL;
	(void)ipcbus_entry_collect(prefix,true,NULL,0,&total);
	if(total){
		entries=zalloc(sizeof(*entries)*total);
		if(!entries)return ENOMEM;
		n=ipcbus_entry_collect(prefix,true,entries,total,&total);
	}
	for(size_t i=0;i<n;i++){
		ipcbus_entry*entry=entries[i];
		bool allowed=true;
		spinlock_lock(&entry->lock);
		/* Monitor and activator visibility is checked on the prefix itself
		 * before this helper; only object subscriptions need existing ACLs.
		 */
		if(mode==IPCBUS_SUB_PREFIX&&entry->kind==kind){
			allowed=entry->prop?
				property_may_read_entry(entry,cred):
				ipcbus_perm_allows_locked(ipcbus_entry_perm_locked(entry),cred,PERM_READ);
		}
		spinlock_unlock(&entry->lock);
		ipcbus_entry_put(entry);
		if(!allowed){
			for(size_t j=i+1;j<n;j++)ipcbus_entry_put(entries[j]);
			free(entries);
			return EACCES;
		}
	}
	free(entries);
	return 0;
}

int ipcbus_sub_create_prefix(ipcbus_conn*conn,file*bus,uint8_t mode,uint8_t kind,const char*prefix,uint64_t cookie,ipcbus_sub**out){
	ipcbus_charge charged;
	ipcbus_sub*sub;
	int r;
	*out=NULL;
	if(mode!=IPCBUS_SUB_ACTIVATOR&&(r=ipcbus_namespace_prepare(prefix)))return r;
	if((r=security_ipcbus_monitor(conn,prefix,mode)))return r;
	if(mode==IPCBUS_SUB_NAME)return EINVAL;
	// counted against its user as one name holds, and more, see IPCBUS_PREFIX_WEIGHT
	if((r=ipcbus_name_charge(!conn->kernel,prefix,&charged)))return r;
	if((r=ipcbus_charge_grow(&charged,IPCBUS_PREFIX_WEIGHT))){
		ipcbus_name_uncharge(&charged);
		return r;
	}
	if(!(sub=ipcbus_sub_new(conn,NULL,cookie,&r))){
		ipcbus_name_uncharge(&charged);
		return r;
	}
	// given back with it, as ipcbus_sub_destroy and ipcbus_sub_put do
	sub->charged=charged;
	perm_cred cred;
	sub_refresh_cred(sub,&cred);
	if((r=prefix_check(prefix,mode,kind,&cred))){
		ipcbus_sub_put(sub);
		return r;
	}
	if(!(sub->prefix=strdup(prefix))){
		ipcbus_sub_put(sub);
		return ENOMEM;
	}
	sub->prefix_len=strlen(prefix);
	sub->bus=bus?file_ref(bus):NULL;
	sub->mode=mode;
	sub->kind=kind;
	prefix_key_strengthen();
	spinlock_lock(&ipcbus_prefix_lock);
	// a prefix has one activator, in the bucket this one goes in
	if(mode==IPCBUS_SUB_ACTIVATOR)for(list*l=prefix_bucket(&prefix_activating,prefix,sub->prefix_len)->head;l;l=list_next(l)){
		ipcbus_sub*at=container_of(l,ipcbus_sub,pnode);
		if(!strcmp(at->prefix,prefix)){
			spinlock_unlock(&ipcbus_prefix_lock);
			ipcbus_sub_put(sub);
			return EEXIST;
		}
	}
	list_queue_push(prefix_bucket(prefix_list(mode),prefix,sub->prefix_len),&sub->pnode);
	sub->plinked=true;
	(*prefix_count(mode))++;
	if(mode==IPCBUS_SUB_MONITOR)prefix_monitors++;
	if(mode==IPCBUS_SUB_ACTIVATOR)__atomic_add_fetch(&activators_gen,1,__ATOMIC_RELEASE);
	spinlock_unlock(&ipcbus_prefix_lock);
	*out=sub;
	return 0;
}

void ipcbus_sub_destroy(ipcbus_sub*sub){
	list_queue trash=list_queue_initiator;
	ipcbus_conn*conn;
	if(!sub)return;
	conn=sub->conn;
	// given back now, not with whatever still holds a reference on its way out
	ipcbus_name_uncharge(&sub->charged);
	if(sub->entry){
		spinlock_lock(&sub->entry->lock);
		if(sub->linked){
			list_queue_remove(&sub->entry->subs,&sub->enode);
			sub->linked=false;
		}
		spinlock_unlock(&sub->entry->lock);
	}else{
		spinlock_lock(&ipcbus_prefix_lock);
		if(sub->plinked){
			list_queue_remove(prefix_bucket(prefix_list(sub->mode),sub->prefix,sub->prefix_len),&sub->pnode);
			sub->plinked=false;
			(*prefix_count(sub->mode))--;
			if(sub->mode==IPCBUS_SUB_MONITOR)prefix_monitors--;
			if(sub->mode==IPCBUS_SUB_ACTIVATOR)__atomic_add_fetch(&activators_gen,1,__ATOMIC_RELEASE);
		}
		spinlock_unlock(&ipcbus_prefix_lock);
	}
	// nothing for it may come out of ipcbus_recv once this returns
	spinlock_lock(&conn->lock);
	sub->dead=true;
	for(list*l=conn->queue.head;l;){
		list*next=list_next(l);
		ipcbus_qnode*q=container_of(l,ipcbus_qnode,node);
		if(q->kind==IPCBUS_Q_DESC){
			ipcbus_desc*d=container_of(q,ipcbus_desc,q);
			if(d->sub==sub)ipcbus_conn_discard_locked(conn,d,&trash);
		}
		l=next;
	}
	for(unsigned i=0;i<2;i++){
		ipcbus_conn_discard_ctl_locked(conn,&sub->ctl[i].q,&trash);
		sub->ctl[i].bits=0;
	}
	spinlock_unlock(&conn->lock);
	ipcbus_conn_flush(conn,&trash);
	ipcbus_sub_put(sub);
}

typedef struct send_target{
	ipcbus_sub*sub;
	ipcbus_desc*desc;
	int error;
	// more of the same write come to it after this one
	bool more;
}send_target;

/*
 * The message as one target gets it: with its cookie, and for one hanging
 * on a prefix, the name it is about and whether more of one write follow
 * for it; a monitor's copy carries no descriptors.
 */
static void target_msg(const ipcbus_msg*msg,const send_target*t,const ipcbus_entry*e,ipcbus_msg*one){
	const ipcbus_sub*sub=t->sub;
	*one=*msg;
	one->cookie=sub->cookie;
	if(sub->mode==IPCBUS_SUB_NAME)return;
	one->about=e;
	if(t->more)one->flags|=IPCBUS_MSGF_MORE;
	if(sub->mode!=IPCBUS_SUB_MONITOR)return;
	one->flags|=IPCBUS_MSGF_MONITOR;
	one->files=NULL;
	one->nfiles=0;
}

/*
 * Whether a subscription to a prefix gets what is sent to e, whose object
 * has perm, e->lock held. A monitor sees everything, which only those with
 * the right to may.
 */
static bool sends_to(const ipcbus_sub*sub,const ipcbus_entry*e,const ipcbus_perm*perm,const perm_cred*cred,const ipcbus_msg*msg){
	if(perm&&perm->read_caps)return false;
	if(!property_may_read_entry(e,cred))return false;
	if(msg->access_check&&msg->access_check(&sub->read_ctx))return false;
	if(sub->mode==IPCBUS_SUB_MONITOR)
		return under(sub,e)&&ipcbus_entry_visible(e,&sub->read_ctx)&&
			ipcbus_policy_path_allowed(e->key,sub->conn->kernel)&&
			sub_monitor_allows(sub,e,perm,cred)&&
			sub_policy_may_see(sub,e->key,&sub->cred)&&
			sub_policy_may_see(sub,e->key,cred);
	if(sub->mode!=IPCBUS_SUB_PREFIX||sub->kind!=e->kind||!under(sub,e))return false;
	return (!msg->to||sub->conn->id==msg->to)&&sub_may_read_entry(sub,e,perm,cred);
}

static void lose_one_locked(ipcbus_sub*sub){
	spinlock_lock(&sub->conn->lock);
	if(!sub->dead)sub_lose_locked(sub);
	spinlock_unlock(&sub->conn->lock);
}

/*
 * What would have gone to every target of a send, lost: with no memory for
 * the list of them, each is told as it is found, nothing allocated, so a
 * watcher never misses a change without hearing it did.
 */
static void lose_all(ipcbus_entry*e,const ipcbus_msg*msg,uint32_t how,ipcbus_sub*extra,bool prefixes){
	const ipcbus_perm*perm;
	spinlock_lock(&e->lock);
	perm=ipcbus_entry_perm_locked(e);
	if(how&IPCBUS_SEND_SUBS)for(list*l=e->subs.head;l;l=list_next(l)){
		ipcbus_sub*sub=container_of(l,ipcbus_sub,enode);
		perm_cred cred;
		sub_refresh_cred(sub,&cred);
		if((!msg->access_check||!msg->access_check(&sub->read_ctx))&&
		    (!msg->to||sub->conn->id==msg->to)&&
			sub_may_read_entry(sub,e,perm,&cred))lose_one_locked(sub);
	}
	if(prefixes){
		ipcbus_sub*sub;
		spinlock_lock(&ipcbus_prefix_lock);
		for(prefix_walk w=prefix_walk_of(&prefix_sending,e);(sub=prefix_next(&w));){
			perm_cred cred;
			sub_refresh_cred(sub,&cred);
			if(sends_to(sub,e,perm,&cred,msg))lose_one_locked(sub);
		}
		spinlock_unlock(&ipcbus_prefix_lock);
	}
	if(extra)lose_one_locked(extra);
	spinlock_unlock(&e->lock);
}

/*
 * Who gets msg sent to e as of now, each held, into *to, stack while it
 * fits, else allocated: how many, with msg stamped as how says; -1 out
 * of memory, everyone who would have got it told they lost one.
 */
static ssize_t send_targets(ipcbus_entry*e,ipcbus_msg*msg,uint32_t how,ipcbus_sub*extra,send_target*stack,send_target**to,ipcbus_channel*channel){
	const ipcbus_perm*perm;
	size_t n=0,cap=SEND_STACK;
	bool prefixes=(how&IPCBUS_SEND_SUBS)&&__atomic_load_n(&prefix_senders,__ATOMIC_RELAXED);
	*to=stack;
	for(;;){
		size_t want;
		spinlock_lock(&e->lock);
		if(channel&&e->ch!=channel){
			spinlock_unlock(&e->lock);
			if(*to!=stack)free(*to);
			return -ENOENT;
		}
		if(channel&&channel->bus&&__atomic_load_n(
			&ipcbus_conn_from_file(channel->bus)->closed,__ATOMIC_ACQUIRE)){
			spinlock_unlock(&e->lock);
			if(*to!=stack)free(*to);
			return -ECONNRESET;
		}
		want=((how&IPCBUS_SEND_SUBS)?e->subs.count:0)+(extra?1:0);
		if(prefixes){
			spinlock_lock(&ipcbus_prefix_lock);
			for(prefix_walk w=prefix_walk_of(&prefix_sending,e);prefix_next(&w);)want++;
		}
		if(want<=cap)break;
		cap=want;
		if(prefixes)spinlock_unlock(&ipcbus_prefix_lock);
		spinlock_unlock(&e->lock);
		if(*to!=stack)free(*to);
		if(!(*to=zalloc(sizeof(**to)*cap))){
			// nobody gets it, and everyone who would have hears they lost one
			lose_all(e,msg,how,extra,prefixes);
			return -ENOMEM;
		}
	}
	if((how&IPCBUS_SEND_STAMP)&&!msg->supplied_seq)msg->seq=++e->seq;
	// read permission as it is now, against the ids each subscriber was made with
	perm=ipcbus_entry_perm_locked(e);
	if(how&IPCBUS_SEND_SUBS)for(list*l=e->subs.head;l;l=list_next(l)){
		ipcbus_sub*sub=container_of(l,ipcbus_sub,enode);
		perm_cred cred;
		sub_refresh_cred(sub,&cred);
		if((!msg->access_check||!msg->access_check(&sub->read_ctx))&&
		    (!msg->to||sub->conn->id==msg->to)&&
				sub_may_read_entry(sub,e,perm,&cred))
			(*to)[n++]=(send_target){.sub=ipcbus_sub_get(sub)};
	}
	if(prefixes){
		ipcbus_sub*sub;
		for(prefix_walk w=prefix_walk_of(&prefix_sending,e);(sub=prefix_next(&w));){
			perm_cred cred;
			sub_refresh_cred(sub,&cred);
			if(sends_to(sub,e,perm,&cred,msg))
				(*to)[n++]=(send_target){.sub=ipcbus_sub_get(sub)};
		}
		spinlock_unlock(&ipcbus_prefix_lock);
	}
	if(extra)(*to)[n++]=(send_target){.sub=ipcbus_sub_get(extra)};
	spinlock_unlock(&e->lock);
	return (ssize_t)n;
}

// msg sent to e's targets, n of them, which it lets go of, and to unless it is stack
static int send_to_targets(ipcbus_entry*e,const ipcbus_msg*in,send_target*to,size_t n,send_target*stack){
	file*files[IPCBUS_MAX_FDS];
	ipcbus_msg msg=*in;
#ifdef CONFIG_FULL_SELFTEST
	ipcbus_conn*test_conn=n?to[0].sub->conn:NULL;
#endif
	const void*copy=msg.data.kptr;
	ipcbus_property*prop=NULL;
	spinlock_lock(&e->lock);
	if(e->prop&&e->prop->read)prop=ipcbus_property_get(e->prop);
	spinlock_unlock(&e->lock);
	// a kernel sender's message was checked before it got here, but its descriptors are made here all the same
	bool prepared=copy!=NULL&&!msg.nfiles;
	int r=0;
	// make room in each queue
	for(size_t i=0;i<n;i++){
		ipcbus_sub*sub=to[i].sub;
		ipcbus_conn*conn=sub->conn;
		ipcbus_msg one;
		perm_cred cred;
		sub_refresh_cred(sub,&cred);
		spinlock_lock(&e->lock);
		const ipcbus_perm*current=ipcbus_entry_perm_locked(e);
		bool allowed=sub->mode==IPCBUS_SUB_MONITOR?
			sub_monitor_allows(sub,e,current,&cred)&&property_may_read_entry(e,&cred):
			sub_may_read_entry(sub,e,current,&cred);
		spinlock_unlock(&e->lock);
		if(!allowed)continue;
		target_msg(&msg,&to[i],e,&one);
		spinlock_lock(&conn->lock);
		if(!sub->dead&&!conn->closed){
			if(sub_reserve_locked(sub,&one,&cred,&to[i].desc))sub_lose_locked(sub);
			else{
				to[i].desc->sub=sub;
				to[i].desc->sub_ref=ipcbus_sub_get(sub);
				to[i].desc->cookie=sub->cookie;
				sub->queued++;
			}
		}
		spinlock_unlock(&conn->lock);
#ifdef CONFIG_FULL_SELFTEST
		if(ipcbus_conn_reserve_test_hook)
			ipcbus_conn_reserve_test_hook(conn,2);
#endif
	}
	/*
	 * Write every copy before queueing any, so the first one, which the
	 * rest are copied from, cannot be released under them. The first is
	 * read from the sender and checked there, where the sender can no
	 * longer change it; a message that fails goes to nobody.
	 */
	for(size_t i=0;i<n&&!r;i++){
		ipcbus_conn*conn=to[i].sub->conn;
		ipcbus_desc*d=to[i].desc;
		ipcbus_msg one;
		ipcbus_pvalue*value=NULL;
		int one_error;
		if(!d)continue;
		target_msg(&msg,&to[i],e,&one);
		if(prop&&msg.type==IPCBUS_MSG_CHANGED){
			spinlock_lock(&prop->entry->lock);
			value=ipcbus_pvalue_get(prop->value);
			spinlock_unlock(&prop->entry->lock);
			/* One subscriber's getter failure loses only that subscriber;
			 * keep r clear so the others still get their CHANGED. */
			ipcbus_kread reader;
			if(!ipcbus_read_live(to[i].sub,&reader)){
				ipcbus_pvalue_put(value);to[i].error=EACCES;continue;
			}
			if((one_error=ipcbus_property_refresh(prop,&value,&reader))){
				ipcbus_pvalue_put(value);
				to[i].error=one_error;
				continue;
			}
			spinlock_lock(&prop->entry->lock);
			perm_cred cred;
			sub_refresh_cred(to[i].sub,&cred);
			const ipcbus_perm*current=ipcbus_entry_perm_locked(prop->entry);
			bool allowed=prop->entry->prop==prop&&
				(to[i].sub->mode==IPCBUS_SUB_MONITOR?
				sub_monitor_allows(to[i].sub,prop->entry,current,&cred)&&
				property_may_read_entry(prop->entry,&cred):
				sub_may_read_entry(to[i].sub,prop->entry,current,&cred));
			spinlock_unlock(&prop->entry->lock);
			if(!allowed){ipcbus_pvalue_put(value);to[i].error=EACCES;continue;}
			// checked as it is now, so queued as that and not as it was when the room was made
			if(!conn->kernel){
				spinlock_lock(&conn->lock);
				const ipcbus_snap*snap=ipcbus_conn_snap_locked(conn,&cred);
				if(snap){
					ipcbus_snap_put(d->snap);
					d->snap=snap;
				}
				spinlock_unlock(&conn->lock);
				if(!snap){ipcbus_pvalue_put(value);to[i].error=ENOMEM;continue;}
			}
			one.data.kptr=value->data;
			one.data.len=value->len;
		}
		if((to[i].error=ipcbus_conn_fill(conn,d,&one,value?value->data:copy)))r=to[i].error;
		else if(!prepared){
			uint8_t*payload=ipcbus_conn_payload(conn,d);
			if((r=ipcbus_prepare(payload,msg.data.len,msg.files,msg.nfiles,files)))break;
			prepared=true;
			copy=payload;
		}
		if(!r&&(to[i].error=ipcbus_conn_attach(conn,d,files,one.nfiles)))to[i].error=ENOMEM;
		ipcbus_pvalue_put(value);
#ifdef CONFIG_FULL_SELFTEST
		if(ipcbus_conn_reserve_test_hook)
			ipcbus_conn_reserve_test_hook(conn,3);
#endif
	}
	for(size_t i=0;i<n;i++){
		ipcbus_sub*sub=to[i].sub;
		ipcbus_conn*conn=sub->conn;
		if(to[i].desc){
			int error=r?:to[i].error;
			if(ipcbus_conn_commit(conn,to[i].desc,error)&&error&&!r){
				// out of memory or descriptors for this one only
				spinlock_lock(&conn->lock);
				if(!sub->dead)sub_lose_locked(sub);
				spinlock_unlock(&conn->lock);
			}
		}
#ifdef CONFIG_FULL_SELFTEST
		if(ipcbus_conn_reserve_test_hook)
			ipcbus_conn_reserve_test_hook(conn,4);
#endif
		ipcbus_sub_put(sub);
#ifdef CONFIG_FULL_SELFTEST
		if(ipcbus_conn_reserve_test_hook)
			ipcbus_conn_reserve_test_hook(conn,5);
#endif
	}
	if(prepared)ipcbus_files_put(files,msg.nfiles);
	ipcbus_property_put(prop);
	if(to!=stack)free(to);
#ifdef CONFIG_FULL_SELFTEST
	if(test_conn&&ipcbus_conn_reserve_test_hook)
		ipcbus_conn_reserve_test_hook(test_conn,6);
#endif
	return r;
}

bool ipcbus_entry_maybe_listening(ipcbus_entry*entry){
	return __atomic_load_n(&entry->subs.head,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&prefix_senders,__ATOMIC_ACQUIRE);
}

bool ipcbus_entry_listening(ipcbus_entry*entry){
	bool prefixes=__atomic_load_n(&prefix_senders,__ATOMIC_ACQUIRE)!=0,listening=false;
	spinlock_lock(&entry->lock);
	const ipcbus_perm*perm=ipcbus_entry_perm_locked(entry);
	for(list*l=entry->subs.head;l;l=list_next(l)){
		ipcbus_sub*sub=container_of(l,ipcbus_sub,enode);
		perm_cred cred;
		sub_refresh_cred(sub,&cred);
		if(sub_may_read_entry(sub,entry,perm,&cred)){listening=true;break;}
	}
	if(!listening&&prefixes){
		ipcbus_msg event={.type=IPCBUS_MSG_EVENT};
		spinlock_lock(&ipcbus_prefix_lock);
		ipcbus_sub*sub;
		for(prefix_walk w=prefix_walk_of(&prefix_sending,entry);(sub=prefix_next(&w));){
			perm_cred cred;
			sub_refresh_cred(sub,&cred);
			if(sends_to(sub,entry,perm,&cred,&event)){listening=true;break;}
		}
		spinlock_unlock(&ipcbus_prefix_lock);
	}
	spinlock_unlock(&entry->lock);
	return listening;
}

int ipcbus_entry_send(ipcbus_entry*e,const ipcbus_msg*in,uint32_t how,ipcbus_sub*extra){
	send_target stack[SEND_STACK],*to;
	ipcbus_msg msg=*in;
	ipcbus_channel*channel;
	ssize_t n;
	spinlock_lock(&e->lock);
	channel=e->ch;
	if(channel&&channel_send_begin(channel)){
		spinlock_unlock(&e->lock);
		return ECANCELED;
	}
	spinlock_unlock(&e->lock);
	if(msg.data.len>IPCBUS_PAYLOAD_MAX){
		if(channel)channel_send_end(channel);
		return EMSGSIZE;
	}
	if((n=send_targets(e,&msg,how,extra,stack,&to,channel))<0){
		if(channel)channel_send_end(channel);
		return (int)-n;
	}
	int r=send_to_targets(e,&msg,to,(size_t)n,stack);
	if(channel)channel_send_end(channel);
	return r;
}

/*
 * The messages of one write to entries' subscribers, n of them: each
 * target told more follow while a later one of them comes to it too, so
 * the last it gets, whichever of them that is, is the one with no
 * IPCBUS_MSGF_MORE.
 */
typedef struct batch_one{
	send_target stack[SEND_STACK],*to;
	ssize_t count;
	ipcbus_msg msg;
}batch_one;

/*
 * Each target of b's n messages, all of them together, marked as having
 * more to follow while a later one comes to it too: the last of them each
 * sub is sent found in one pass, by a table of subs, rather than every
 * pair of targets looked at with all the entries' wlocks held. One by
 * name gets one message and no more; with no memory for the table, none
 * is marked, as when it was sent alone.
 */
static void mark_more(batch_one*b,size_t n,size_t all){
	struct{ipcbus_sub*sub;size_t last;}*seen;
	size_t cap=8;
	while(cap<all*2)cap*=2;
	if(!all||!(seen=zalloc(cap*sizeof(*seen))))return;
	for(size_t pass=0;pass<2;pass++)for(size_t i=0;i<n;i++)for(ssize_t t=0;t<b[i].count;t++){
		ipcbus_sub*sub=b[i].to[t].sub;
		size_t h=((uintptr_t)sub>>4)*UINT64_C(0x9E3779B97F4A7C15)>>20;
		if(sub->mode==IPCBUS_SUB_NAME)continue;
		for(h&=cap-1;seen[h].sub&&seen[h].sub!=sub;h=(h+1)&(cap-1));
		// first the last each comes in, then whether this is before it
		if(!pass){
			seen[h].sub=sub;
			seen[h].last=i;
		}else b[i].to[t].more=seen[h].last>i;
	}
	free(seen);
}

void ipcbus_entry_send_batch(ipcbus_entry*const*entries,size_t n,void(*msg_of)(ipcbus_entry*e,ipcbus_msg*msg)){
	batch_one*b;
	// with no memory to see who gets what, each goes alone, saying nothing of more
	if(!(b=malloc(n*sizeof(*b)))){
		for(size_t i=0;i<n;i++){
			ipcbus_msg msg;
			msg_of(entries[i],&msg);
			(void)ipcbus_entry_send(entries[i],&msg,IPCBUS_SEND_SUBS,NULL);
		}
		return;
	}
	size_t all=0;
	for(size_t i=0;i<n;i++){
		msg_of(entries[i],&b[i].msg);
		b[i].count=send_targets(entries[i],&b[i].msg,IPCBUS_SEND_SUBS,NULL,b[i].stack,&b[i].to,NULL);
		if(b[i].count>0)all+=(size_t)b[i].count;
	}
	mark_more(b,n,all);
	for(size_t i=0;i<n;i++)if(b[i].count>=0)(void)send_to_targets(entries[i],&b[i].msg,b[i].to,(size_t)b[i].count,b[i].stack);
	free(b);
}

int ipcbus_channel_send(ipcbus_channel*ch,const ipcbus_msg*msg){
	int error=security_ipcbus_channel_send(ch->entry,!ch->bus);
	if(error)return error;
	send_target stack[SEND_STACK],*to;
	ipcbus_msg copy=*msg;
	ipcbus_entry*e;
	if(copy.data.len>IPCBUS_PAYLOAD_MAX)return EMSGSIZE;
	e=ch->entry;
	spinlock_lock(&e->lock);
	if(e->ch!=ch){
		spinlock_unlock(&e->lock);
		return ENOENT;
	}
	int r=channel_send_begin(ch);
	spinlock_unlock(&e->lock);
	if(r)return r;
	ssize_t n=send_targets(e,&copy,IPCBUS_SEND_SUBS|IPCBUS_SEND_STAMP,
		NULL,stack,&to,ch);
	if(n<0){
		channel_send_end(ch);
		return (int)-n;
	}
	int result=send_to_targets(e,&copy,to,(size_t)n,stack);
	channel_send_end(ch);
	return result;
}

/*
 * The activator over e, ipcbus_prefix_lock held: the longest prefix with
 * one decides, among those whose makers the rule over e's path lets in,
 * as for monitors, so a part of a prefix given to someone else is not
 * started, nor failed, by the one it was taken from.
 */
static ipcbus_sub*activator_of_locked(const ipcbus_entry*e){
	ipcbus_sub*best=NULL,*sub;
	// shortest prefix first, each one at most: the last one let in is the longest
	for(prefix_walk w=prefix_walk_of(&prefix_activating,e);(sub=prefix_next(&w));){
		perm_cred cred;
		sub_refresh_cred(sub,&cred);
		if(ipcbus_entry_visible(e,&sub->read_ctx)&&
		    sub_policy_may_see(sub,e->key,&sub->cred)&&
		    sub_policy_may_see(sub,e->key,&cred))best=sub;
	}
	return best;
}

/*
 * Ask the activator over e to start it, e->lock held: 0, ENOENT when there
 * is none, EAGAIN when its queue has no room for the request, which it
 * would then never hear of while callers waited on it for good.
 */
static int ask_activator_locked(ipcbus_entry*e){
	ipcbus_sub*best;
	int r;
	spinlock_lock(&ipcbus_prefix_lock);
	if(!(best=activator_of_locked(e)))r=ENOENT;
	else if(!(r=name_notice_locked(best,e,IPCBUS_MSG_ACTIVATE)?0:EAGAIN))e->asked_serial=best->serial;
	spinlock_unlock(&ipcbus_prefix_lock);
	return r;
}

// whether the activator over e is still the one asked, e->lock held
static bool asked_still_activator_locked(ipcbus_entry*e){
	ipcbus_sub*best;
	bool same;
	spinlock_lock(&ipcbus_prefix_lock);
	same=(best=activator_of_locked(e))&&best->serial==e->asked_serial;
	spinlock_unlock(&ipcbus_prefix_lock);
	return same;
}

int ipcbus_activate(const char*path,const char*name,int timeout_ms,ipcbus_method**out){
	uint64_t deadline,now,wait_ms;
	ipcbus_charge charged;
	ipcbus_entry*e;
	bool waited=false;
	uint32_t gen;
	int r=0,wait_result;
	*out=NULL;
	if(!__atomic_load_n(&prefix_activators,__ATOMIC_RELAXED))return ENOENT;
	if(timeout_ms<=0||timeout_ms>IPCBUS_ACTIVATE_TIMEOUT_MS)timeout_ms=IPCBUS_ACTIVATE_TIMEOUT_MS;
	deadline=timer_read_milliseconds()+(uint64_t)timeout_ms;
	// the name is held while it is waited for, whether or not anyone has it, and counted against the caller as one held
	if((r=ipcbus_name_charge(true,path,&charged)))return r;
	if((r=ipcbus_entry_get(IPCBUS_KIND_METHOD,path,name,true,&e))){
		ipcbus_name_uncharge(&charged);
		return r;
	}
	spinlock_lock(&e->lock);
	gen=e->activate_gen;
	e->activate_waiters++;
	while(!e->m){
		// a failure reported while this caller waited is its answer
		if(e->activate_gen!=gen){
			r=e->activate_error;
			break;
		}
		// out of time before asking for what it would not wait for
		if((now=timer_read_milliseconds())>=deadline){
			if (!waited && !e->activating) {
				bool available;

				spinlock_lock(&ipcbus_prefix_lock);
				available = activator_of_locked(e) != NULL;
				spinlock_unlock(&ipcbus_prefix_lock);
				if (!available) {
					r = ENOENT;
					break;
				}
			}
			r=ETIMEDOUT;
			break;
		}
		/*
		 * Asked of an activator that went, or not of the one there is now:
		 * asked again. Activators coming and going anywhere else, which is
		 * all the count says, leave the one asked to answer as asked, rather
		 * than ask it again and again, a start more each time.
		 */
		if(e->activating){
			uint32_t gen=__atomic_load_n(&activators_gen,__ATOMIC_ACQUIRE);
			if(e->asked_activators!=gen){
				if(asked_still_activator_locked(e))e->asked_activators=gen;
				else e->activating=false;
			}
		}
		/*
		 * One request for all the callers waiting for one method. With no
		 * activator over it to begin with, it fails at once; with the one
		 * asked gone, it waits on, as one taking the prefix over may come
		 * in a moment, and is asked when it does.
		 */
		if(!e->activating){
			uint32_t asked=__atomic_load_n(&activators_gen,__ATOMIC_ACQUIRE);
			if((r=ask_activator_locked(e))){
				if(r!=ENOENT||!waited)break;
				r=0;
			}else{
				e->activating=true;
				e->asked_activators=asked;
			}
		}
		waited=true;
		// woken by the method or a failure; looking again now and then for activators that came or went
		wait_ms=MIN(deadline-now,(uint64_t)IPCBUS_ACTIVATE_RECHECK_MS);
		wait_result=sched_handoff_wait(&e->appear,&e->lock,NULL,wait_ms);
		if(wait_result==ENOTSUP)
			wait_result=wait_queue_wait_guarded_timeout(&e->appear,&e->lock,wait_ms);
		if(wait_result==EINTR){
			r=EINTR;
			break;
		}
	}
	// the last caller to give up lets whoever calls next ask again; others wait on
	if(!--e->activate_waiters)e->activating=false;
	if(!r)*out=ipcbus_method_get(e->m);
	spinlock_unlock(&e->lock);
	ipcbus_entry_put(e);
	ipcbus_name_uncharge(&charged);
	return r;
}

void ipcbus_entry_appeared_locked(ipcbus_entry*e){
	e->activating=false;
	if(e->activate_waiters)wait_queue_wake_all(&e->appear);
}

int ipcbus_activation_failed(ipcbus_sub*sub,const char*path,const char*name,int error){
	ipcbus_entry*e;
	bool asked;
	int r;
	// an errno, as callers are told it, never one of the kernel's own restart codes from 512 on
	if(sub->mode!=IPCBUS_SUB_ACTIVATOR||error<=0||error>=512)return EINVAL;
	if((r=ipcbus_entry_get(IPCBUS_KIND_METHOD,path,name,false,&e)))return r;
	// only the activator that would be asked, not another whose prefix covers the name too
	spinlock_lock(&ipcbus_prefix_lock);
	asked=activator_of_locked(e)==sub;
	spinlock_unlock(&ipcbus_prefix_lock);
	if(!asked)r=EINVAL;
	else{
		spinlock_lock(&e->lock);
		if(e->activate_waiters){
			e->activating=false;
			e->activate_error=error;
			e->activate_gen++;
			wait_queue_wake_all(&e->appear);
		}else r=ENOENT;
		spinlock_unlock(&e->lock);
	}
	ipcbus_entry_put(e);
	return r;
}

static bool monitor_visible(const ipcbus_entry*e,const ipcbus_sub*sub){
	if(!ipcbus_entry_visible(e,&sub->read_ctx))return false;
	if(!strcmp(e->key,"/bus")&&
		(!strcmp(e->name,"List")||!strcmp(e->name,"ListPage")||
		 !strcmp(e->name,"Properties")))
		return !sensor_access_check(&sub->read_ctx);
	return true;
}

void ipcbus_monitor(ipcbus_entry*e,const ipcbus_msg*msg,const void*payload){
	ipcbus_sub*stack[SEND_STACK],**mon=stack,*sub;
	const ipcbus_perm*perm;
	size_t n=0,cap=SEND_STACK;
	if(!__atomic_load_n(&prefix_monitors,__ATOMIC_RELAXED))return;
	for(;;){
		size_t want=0;
		spinlock_lock(&e->lock);
		spinlock_lock(&ipcbus_prefix_lock);
		for(prefix_walk w=prefix_walk_of(&prefix_sending,e);(sub=prefix_next(&w));)if(sub->mode==IPCBUS_SUB_MONITOR)want++;
		if(want<=cap)break;
		spinlock_unlock(&ipcbus_prefix_lock);
		spinlock_unlock(&e->lock);
		cap=want;
		if(mon!=stack)free(mon);
		if(!(mon=zalloc(sizeof(*mon)*cap))){
			// no memory for the list of them: each that would have seen it hears it lost one
			spinlock_lock(&e->lock);
			perm=ipcbus_entry_perm_locked(e);
			spinlock_lock(&ipcbus_prefix_lock);
			for(prefix_walk w=prefix_walk_of(&prefix_sending,e);(sub=prefix_next(&w));){
				if(sub->mode!=IPCBUS_SUB_MONITOR)continue;
				perm_cred cred;
				sub_refresh_cred(sub,&cred);
				if(monitor_visible(e,sub)&&
				    (!msg->access_check||!msg->access_check(&sub->read_ctx))&&
				    sub_monitor_allows(sub,e,perm,&cred)&&
				    sub_policy_may_see(sub,e->key,&sub->cred)&&
				    sub_policy_may_see(sub,e->key,&cred))lose_one_locked(sub);
			}
			spinlock_unlock(&ipcbus_prefix_lock);
			spinlock_unlock(&e->lock);
			return;
		}
	}
	for(prefix_walk w=prefix_walk_of(&prefix_sending,e);(sub=prefix_next(&w));){
		if(sub->mode==IPCBUS_SUB_MONITOR)mon[n++]=ipcbus_sub_get(sub);
	}
	spinlock_unlock(&ipcbus_prefix_lock);
	spinlock_unlock(&e->lock);
	for(size_t i=0;i<n;i++){
		ipcbus_sub*sub=mon[i];
		ipcbus_conn*conn=sub->conn;
		ipcbus_desc*d=NULL;
		perm_cred cred;
		send_target t={.sub=sub};
		ipcbus_msg one;
		sub_refresh_cred(sub,&cred);
		if(!monitor_visible(e,sub)||
		   (msg->access_check&&msg->access_check(&sub->read_ctx))||
		   !sub_policy_may_see(sub,e->key,&sub->cred)||
		   !sub_policy_may_see(sub,e->key,&cred)){
			ipcbus_sub_put(sub);
			continue;
		}
		target_msg(msg,&t,e,&one);
		one.data=(ipcbus_src){.kptr=payload,.len=msg->data.len};
		spinlock_lock(&e->lock);
		perm=ipcbus_entry_perm_locked(e);
		bool allowed=monitor_visible(e,sub)&&
			(!msg->access_check||!msg->access_check(&sub->read_ctx))&&
			sub_monitor_allows(sub,e,perm,&cred)&&
			sub_policy_may_see(sub,e->key,&sub->cred)&&
			sub_policy_may_see(sub,e->key,&cred);
		spinlock_lock(&conn->lock);
		if(!sub->dead&&!conn->closed&&allowed){
			sub_refresh_cred_locked(sub,&cred);
			if(sub_reserve_locked(sub,&one,&cred,&d))sub_lose_locked(sub);
			else{
				d->sub=sub;
				d->sub_ref=ipcbus_sub_get(sub);
				d->cookie=sub->cookie;
				sub->queued++;
			}
		}
		spinlock_unlock(&conn->lock);
		spinlock_unlock(&e->lock);
		if(d)(void)ipcbus_conn_commit(conn,d,ipcbus_conn_fill(conn,d,&one,payload));
		ipcbus_sub_put(sub);
	}
	if(mon!=stack)free(mon);
}
