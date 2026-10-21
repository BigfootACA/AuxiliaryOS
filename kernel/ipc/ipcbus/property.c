/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS properties
 *
 * A property is a value the kernel keeps for its owner under a name.
 * Anyone reads it, without the owner having to answer; a reader takes a
 * reference to the value and copies it out with no lock held, since a
 * value never changes once made. A write makes a new value with the next
 * version, swaps it in and tells every watcher, all under the entry's
 * wlock, so watchers see the versions in order and a new watcher's first
 * value takes its place among them.
 *
 * The owner always writes. Someone else may not when the property is read
 * only; when it is reviewed, the write is a call to the owner, through a
 * method in no namespace, which the owner answers having written whatever
 * it accepted; otherwise the write takes effect at once and the owner is
 * sent a CHANGED through a subscription of its own, on no subscriber list,
 * so its queue limit and LOST apply as to anyone's.
 *
 * Values carry no descriptors: the kernel would have to hold them for as
 * long as the value lives, and give each reader its own.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"

#define PROP_FLAGS (IPCBUS_PROP_READONLY|IPCBUS_PROP_REVIEW)

unsigned ipcbus_alive_properties;
unsigned ipcbus_alive_values;

ipcbus_pvalue*ipcbus_pvalue_get(ipcbus_pvalue*v){
	if(v)__atomic_add_fetch(&v->refs,1,__ATOMIC_RELAXED);
	return v;
}

void ipcbus_pvalue_put(ipcbus_pvalue*v){
	if(!v||__atomic_sub_fetch(&v->refs,1,__ATOMIC_ACQ_REL))return;
	free(v);
	__atomic_sub_fetch(&ipcbus_alive_values,1,__ATOMIC_RELAXED);
}

int ipcbus_pvalue_new(const ipcbus_src*src,const ipcbus_sender*who,ipcbus_pvalue**out){
	ipcbus_pvalue*v;
	size_t len=src->len;
	int r;
	*out=NULL;
	if(len>IPCBUS_PROPERTY_MAX)return EMSGSIZE;
	if(!(v=malloc(sizeof(*v)+round_up(len,(size_t)8))))return ENOMEM;
	__atomic_add_fetch(&ipcbus_alive_values,1,__ATOMIC_RELAXED);
	v->refs=1;
	v->len=(uint32_t)len;
	v->version=0;
	v->who=*who;
	// read into kernel memory first, so the writer cannot change it once checked
	if((r=ipcbus_src_read(src,0,v->data,len))||(r=ipcbus_value_check(v->data,len,NULL))){
		ipcbus_pvalue_put(v);
		return r;
	}
	*out=v;
	return 0;
}

static void value_msg(const ipcbus_pvalue*v,ipcbus_msg*msg){
	*msg=(ipcbus_msg){
		.type=IPCBUS_MSG_CHANGED,
		.seq=v->version,
		.who=v->who,
		.data={.kptr=v->data,.len=v->len},
	};
}

int ipcbus_pvalue_spill(ipcbus_conn*conn,const ipcbus_pvalue*value,ipcbus_desc**out){
	list_queue trash=list_queue_initiator;
	ipcbus_desc*d;
	ipcbus_msg msg;
	int r;
	*out=NULL;
	value_msg(value,&msg);
	spinlock_lock(&conn->lock);
	r=ipcbus_conn_reserve_locked(conn,&msg,&d);
	spinlock_unlock(&conn->lock);
	if(r)return r;
	r=ipcbus_conn_fill(conn,d,&msg,value->data);
	spinlock_lock(&conn->lock);
	if(r)ipcbus_conn_discard_locked(conn,d,&trash);
	else d->state=IPCBUS_DESC_HELD;
	spinlock_unlock(&conn->lock);
	ipcbus_conn_flush(conn,&trash);
	if(!r)*out=d;
	return r;
}

ipcbus_property*ipcbus_property_get(ipcbus_property*prop){
	if(prop)__atomic_add_fetch(&prop->refs,1,__ATOMIC_RELAXED);
	return prop;
}

void ipcbus_property_put(ipcbus_property*prop){
	if(!prop||__atomic_sub_fetch(&prop->refs,1,__ATOMIC_ACQ_REL))return;
	ipcbus_pvalue_put(prop->value);
	ipcbus_entry_put(prop->entry);
	ipcbus_conn_put(prop->conn);
	if(prop->bus)file_unref(prop->bus);
	free(prop);
	__atomic_sub_fetch(&ipcbus_alive_properties,1,__ATOMIC_RELAXED);
}

/*
 * Put a value in and tell the watchers, and the owner when someone else
 * wrote it. Takes value.
 */
static int store(ipcbus_property*prop,ipcbus_pvalue*value,bool tell_owner,uint64_t*version){
	ipcbus_entry*e=prop->entry;
	ipcbus_pvalue*old;
	ipcbus_msg msg;
	int r;
	if((r=mutex_lock(&e->wlock))){
		ipcbus_pvalue_put(value);
		return r;
	}
	spinlock_lock(&e->lock);
	if(e->prop!=prop){
		spinlock_unlock(&e->lock);
		mutex_unlock(&e->wlock);
		ipcbus_pvalue_put(value);
		return ENOENT;
	}
	value->version=++e->seq;
	old=prop->value;
	prop->value=value;
	spinlock_unlock(&e->lock);
	if(version)*version=value->version;
	value_msg(value,&msg);
	(void)ipcbus_entry_send(e,&msg,IPCBUS_SEND_SUBS,tell_owner?prop->owner_sub:NULL);
	mutex_unlock(&e->wlock);
	ipcbus_pvalue_put(old);
	return 0;
}

/*
 * A kernel owner's review, run as its method: the request is the value
 * being written, a pvalue's data, so the value itself is where it lives.
 */
static int review_kernel(ipcbus_kcall*kc,void*priv){
	ipcbus_property*prop=priv;
	ipcbus_pvalue*value=container_of((uint64_t*)(uintptr_t)kc->req,ipcbus_pvalue,data);
	int r=prop->fn(prop,ipcbus_view_root(kc->req,kc->req_len,NULL),kc->who.pid,prop->priv);
	if(r)return r;
	if((r=store(prop,ipcbus_pvalue_get(value),false,NULL)))return -r;
	return 0;
}

int ipcbus_property_create(ipcbus_conn*conn,file*bus,const char*path,const char*name,uint64_t cookie,uint32_t flags,ipcbus_pvalue*value,ipcbus_kproperty_review_fn fn,void*priv,ipcbus_property**out){
	ipcbus_property*prop;
	ipcbus_entry*e;
	ipcbus_msg msg;
	int r;
	*out=NULL;
	// a kernel owner reviews through its handler, and needs one to
	if(flags&~PROP_FLAGS||(!conn&&!fn&&(flags&IPCBUS_PROP_REVIEW))){
		ipcbus_pvalue_put(value);
		return EINVAL;
	}
	if(!(prop=zalloc(sizeof(*prop)))){
		ipcbus_pvalue_put(value);
		return ENOMEM;
	}
	__atomic_add_fetch(&ipcbus_alive_properties,1,__ATOMIC_RELAXED);
	prop->refs=1;
	prop->conn=ipcbus_conn_get(conn);
	prop->cookie=cookie;
	prop->flags=flags;
	prop->fn=fn;
	prop->priv=priv;
	if((r=ipcbus_entry_get(IPCBUS_KIND_PROPERTY,path,name,true,&prop->entry))){
		ipcbus_pvalue_put(value);
		ipcbus_property_put(prop);
		return r;
	}
	e=prop->entry;
	if((conn&&!(prop->owner_sub=ipcbus_sub_new(conn,e,cookie)))||
		((conn||fn)&&!(prop->review=ipcbus_method_new(conn,e,cookie,fn?review_kernel:NULL,prop)))){
		ipcbus_pvalue_put(value);
		ipcbus_property_destroy(prop);
		return ENOMEM;
	}
	if(prop->review)prop->review->call_type=IPCBUS_MSG_SET;
	(void)mutex_lock_uninterruptible(&e->wlock);
	spinlock_lock(&e->lock);
	if(e->prop){
		spinlock_unlock(&e->lock);
		mutex_unlock(&e->wlock);
		ipcbus_pvalue_put(value);
		ipcbus_property_destroy(prop);
		return EEXIST;
	}
	value->version=++e->seq;
	prop->value=value;
	e->prop=prop;
	ipcbus_entry_report_locked(e,IPCBUS_SUBCTL_UP);
	spinlock_unlock(&e->lock);
	// after the UP, which is queued already
	value_msg(value,&msg);
	(void)ipcbus_entry_send(e,&msg,IPCBUS_SEND_SUBS,NULL);
	mutex_unlock(&e->wlock);
	prop->bus=bus?file_ref(bus):NULL;
	*out=prop;
	return 0;
}

void ipcbus_property_destroy(ipcbus_property*prop){
	ipcbus_entry*e;
	ipcbus_pvalue*old=NULL;
	if(!prop)return;
	e=prop->entry;
	(void)mutex_lock_uninterruptible(&e->wlock);
	spinlock_lock(&e->lock);
	if(e->prop==prop){
		e->prop=NULL;
		// after every value it had, which is ahead in the same queues
		ipcbus_entry_report_locked(e,IPCBUS_SUBCTL_HANGUP);
		old=prop->value;
		prop->value=NULL;
	}
	spinlock_unlock(&e->lock);
	mutex_unlock(&e->wlock);
	ipcbus_pvalue_put(old);
	/*
	 * Nobody can find the property any more. Reviewed writes the owner has
	 * not read fail; ones it has read wait for its answer, or its bus.
	 */
	if(prop->review){
		ipcbus_method_destroy(prop->review);
		prop->review=NULL;
	}
	if(prop->owner_sub){
		ipcbus_sub_destroy(prop->owner_sub);
		prop->owner_sub=NULL;
	}
	if(prop->bus){
		file_unref(prop->bus);
		prop->bus=NULL;
	}
	ipcbus_property_put(prop);
}

int ipcbus_property_set_flags(ipcbus_property*prop,uint32_t flags){
	if(flags&~PROP_FLAGS)return EINVAL;
	if((flags&IPCBUS_PROP_REVIEW)&&!prop->review)return EINVAL;
	spinlock_lock(&prop->entry->lock);
	prop->flags=flags;
	spinlock_unlock(&prop->entry->lock);
	return 0;
}

int ipcbus_property_lookup(const char*path,const char*name,ipcbus_property**prop,ipcbus_pvalue**value){
	ipcbus_property*found=NULL;
	ipcbus_entry*e;
	int r;
	if(prop)*prop=NULL;
	if(value)*value=NULL;
	if((r=ipcbus_entry_get(IPCBUS_KIND_PROPERTY,path,name,false,&e)))return r;
	spinlock_lock(&e->lock);
	if((found=e->prop)){
		if(prop)*prop=ipcbus_property_get(found);
		if(value)*value=ipcbus_pvalue_get(found->value);
	}
	spinlock_unlock(&e->lock);
	ipcbus_entry_put(e);
	return found?0:ENOENT;
}

// what a refusal is reported as: the owner's errno when it answered with one
static int refused(int32_t status){
	return status<0&&status>-4096?(int)-status:EPERM;
}

// a reviewed write: the owner's answer, after it wrote whatever it accepted
static int review(ipcbus_method*m,ipcbus_pvalue*value,ipcbus_conn*caller,int timeout_ms,int32_t*status){
	ipcbus_pending*p;
	ipcbus_msg msg;
	int r;
	if(m->fn){
		ipcbus_kcall kc={.req=(const uint8_t*)value->data,.req_len=value->len,.who=value->who};
		return ipcbus_kmethod_invoke(m,&kc,status);
	}
	if(!(p=ipcbus_pending_new(caller,m,false)))return ENOMEM;
	// the answer is a status only
	p->reply_cap=0;
	value_msg(value,&msg);
	if(!(r=ipcbus_call_start(p,&msg)))r=ipcbus_call_wait(p,timeout_ms);
	// an answer that came with a value anyway still answered
	if(!r||r==EMSGSIZE){
		*status=p->status;
		r=0;
	}
	ipcbus_pending_put(p);
	return r;
}

int ipcbus_property_write(ipcbus_property*prop,ipcbus_pvalue*value,bool owner,ipcbus_conn*caller,int timeout_ms,int32_t*status,uint64_t*version){
	ipcbus_entry*e=prop->entry;
	ipcbus_method*m=NULL;
	int r=0;
	*status=0;
	*version=0;
	if(owner)return store(prop,value,false,version);
	spinlock_lock(&e->lock);
	if(e->prop!=prop)r=ENOENT;
	else if(prop->flags&IPCBUS_PROP_READONLY)r=EACCES;
	else if(prop->flags&IPCBUS_PROP_REVIEW)m=ipcbus_method_get(prop->review);
	spinlock_unlock(&e->lock);
	if(r){
		ipcbus_pvalue_put(value);
		return r;
	}
	if(!m)return store(prop,value,true,version);
	r=review(m,value,caller,timeout_ms,status);
	ipcbus_method_put(m);
	ipcbus_pvalue_put(value);
	if(r)return r;
	if(*status<0)return refused(*status);
	// whatever the owner made of it
	spinlock_lock(&e->lock);
	if(e->prop==prop&&prop->value)*version=prop->value->version;
	spinlock_unlock(&e->lock);
	return 0;
}
