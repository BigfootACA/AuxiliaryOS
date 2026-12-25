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
 * only, or its permissions do not let them, which also say who may read
 * and watch it; when it is reviewed, the write is a call to the owner, through a
 * method in no namespace, which the owner answers having written whatever
 * it accepted; otherwise the write takes effect at once and the owner is
 * sent a CHANGED through a subscription of its own, on no subscriber list,
 * so its queue limit and LOST apply as to anyone's.
 *
 * Values carry no descriptors: the kernel would have to hold them for as
 * long as the value lives, and give each reader its own.
 *
 * A persistent property outlives its owner's handle: the kernel owns it
 * then, an orphan nobody is told of writes to or can review them, until
 * someone makes it again and takes it over with its value.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"
#include<kernel/core/initdata.h>
#include<kernel/core/sections.h>
#include<kernel/ns/capable.h>

#define PROP_FLAGS (IPCBUS_PROP_READONLY|IPCBUS_PROP_REVIEW|IPCBUS_PROP_PERSISTENT|IPCBUS_PROP_SCOPED|IPCBUS_PROP_CAP_MASK)

static uint32_t property_required_cap(uint32_t flags){
	uint32_t encoded=(flags&IPCBUS_PROP_CAP_MASK)>>IPCBUS_PROP_CAP_SHIFT;
	return encoded?encoded-1U:NS_CAP_LAST+1U;
}

static bool property_cap_valid(uint32_t flags)
{
	return !(flags & IPCBUS_PROP_CAP_MASK) ||
		property_required_cap(flags) <= NS_CAP_LAST;
}

unsigned ipcbus_alive_properties;
unsigned ipcbus_alive_values;
#ifdef CONFIG_FULL_SELFTEST
unsigned int ipcbus_value_releases;
#endif
static workqueue*read_wq;
static void property_read_work(work_struct*work);
#ifdef CONFIG_FULL_SELFTEST
void(*ipcbus_property_read_path_test_hook)(ipcbus_entry*,ipcbus_property*);
void(*ipcbus_review_cred_test_hook)(const perm_cred*cred);
#endif

static bool same_read(const ipcbus_kread*a,const ipcbus_kread*b){
	return a->uid==b->uid&&a->gid==b->gid&&a->pid==b->pid&&a->tgid==b->tgid&&
		!memcmp(&a->ptrace,&b->ptrace,sizeof(a->ptrace))&&
		a->bus==b->bus&&a->kernel==b->kernel&&a->ngroups==b->ngroups&&
		!memcmp(a->groups,b->groups,sizeof(a->groups[0])*a->ngroups);
}

static bool reuse_read(const ipcbus_property*found,const ipcbus_kread*wanted){
	return !__atomic_load_n(&found->per_caller,__ATOMIC_ACQUIRE)||
		same_read(found->read_ctx,wanted);
}

/* Under read_state: a result nobody waits for any more is never used again. */
static void read_settle(ipcbus_property*found){
	if(found->reading||found->read_waiters)return;
	free(found->read_ctx);
	found->read_ctx=NULL;
	ipcbus_pvalue_put(found->read_value);
	found->read_value=NULL;
}

static void property_read_init(void){
	read_wq=alloc_workqueue("ipcbus-read",0,4);
	if(!read_wq)log_error("cannot create property reader workers");
}
REGISTER_TASK_INIT(property_read_init);

ipcbus_pvalue*ipcbus_pvalue_get(ipcbus_pvalue*v){
	if(v)__atomic_add_fetch(&v->refs,1,__ATOMIC_RELAXED);
	return v;
}

void ipcbus_pvalue_put(ipcbus_pvalue*v){
#ifdef CONFIG_FULL_SELFTEST
	if(v)__atomic_add_fetch(&ipcbus_value_releases,1,__ATOMIC_RELAXED);
#endif
	if(!v||__atomic_sub_fetch(&v->refs,1,__ATOMIC_ACQ_REL))return;
	ipcbus_sender_put(&v->who);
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
	ipcbus_sender_copy(&v->who,who);
	// read into kernel memory first, so the writer cannot change it once checked
	if((r=ipcbus_src_read(src,0,v->data,len))||(r=ipcbus_value_check(v->data,len,NULL))){
		ipcbus_pvalue_put(v);
		return r;
	}
	*out=v;
	return 0;
}

void ipcbus_pvalue_msg(const ipcbus_pvalue*v,ipcbus_msg*msg){
	*msg=(ipcbus_msg){
		.type=IPCBUS_MSG_CHANGED,
		.seq=v->version,
		.who=v->who,
		.data={.kptr=v->data,.len=v->len},
	};
}

int ipcbus_pvalue_spill(ipcbus_conn*conn,const ipcbus_pvalue*value,ipcbus_desc**out){
	ipcbus_msg msg;
	ipcbus_pvalue_msg(value,&msg);
	return ipcbus_conn_spill(conn,&msg,value->data,out);
}

ipcbus_property*ipcbus_property_get(ipcbus_property*prop){
	if(prop)__atomic_add_fetch(&prop->refs,1,__ATOMIC_RELAXED);
	return prop;
}

void ipcbus_property_put(ipcbus_property*prop){
	if(!prop||__atomic_sub_fetch(&prop->refs,1,__ATOMIC_ACQ_REL))return;
	ipcbus_pvalue_put(prop->value);
	ipcbus_pvalue_put(prop->desc);
	ipcbus_pvalue_put(prop->read_value);
	free(prop->read_ctx);
	task_put(prop->reader_task);
	ipcbus_entry_put(prop->entry);
	ipcbus_name_uncharge(&prop->charged);
	ipcbus_conn_put(prop->conn);
	if(prop->bus)file_unref(prop->bus);
	ipcbus_perm_fini(&prop->perm);
	ipcbus_sender_put(&prop->owner);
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
	// counted on its owner's user before it is kept, under wlock so writes count one after another
	if((r=ipcbus_charge_grow(&prop->charged,ipcbus_value_weight(value)))){
		mutex_unlock(&e->wlock);
		ipcbus_pvalue_put(value);
		return r;
	}
	spinlock_lock(&e->lock);
	if(e->prop!=prop){
		spinlock_unlock(&e->lock);
		ipcbus_charge_shrink(&prop->charged,ipcbus_value_weight(value));
		mutex_unlock(&e->wlock);
		ipcbus_pvalue_put(value);
		return ENOENT;
	}
	if(prop->conn&&__atomic_load_n(&prop->conn->closed,__ATOMIC_ACQUIRE)){
		spinlock_unlock(&e->lock);
		ipcbus_charge_shrink(&prop->charged,ipcbus_value_weight(value));
		mutex_unlock(&e->wlock);
		ipcbus_pvalue_put(value);
		return ECONNRESET;
	}
	value->version=++e->seq;
	old=prop->value;
	prop->value=value;
	prop->value_ready=true;
	spinlock_unlock(&e->lock);
	ipcbus_charge_shrink(&prop->charged,ipcbus_value_weight(old));
	if(version)*version=value->version;
	if(!prop->scoped){
		ipcbus_pvalue_msg(value,&msg);
		(void)ipcbus_entry_send(e,&msg,IPCBUS_SEND_SUBS,tell_owner?prop->owner_sub:NULL);
	}
	mutex_unlock(&e->wlock);
	ipcbus_pvalue_put(old);
	return 0;
}

/*
 * A kernel owner's review, run as its method so destroying the property
 * waits for it. Only a write reaches it, with the value it writes.
 */
static int review_kernel(ipcbus_kcall*kc,void*priv){
	ipcbus_property*prop=priv;
	ipcbus_pvalue*value=kc->value;
	int r;
	if(!value)return -EINVAL;
	if((r=prop->fn(prop,ipcbus_view_root(value->data,value->len,NULL),
	   &value->who,prop->priv)))return r;
	if((r=store(prop,ipcbus_pvalue_get(value),false,NULL)))return -r;
	return 0;
}

static int property_create_inner(ipcbus_conn*conn,file*bus,const char*path,const char*name,uint64_t cookie,uint32_t flags,uint32_t mode,uint64_t owner_bus,ipcbus_kpublication*pub,ipcbus_pvalue*value,ipcbus_kproperty_review_fn fn,ipcbus_kproperty_read_fn read,void*priv,bool per_caller,ipcbus_property**out){
	ipcbus_property*prop,*dropped=NULL;
	perm_cred cred;
	ipcbus_entry*e;
	ipcbus_msg msg;
	uint32_t kept;
	int r;
	*out=NULL;
	// a kernel owner reviews through its handler, and needs one to; it never goes away unasked
	if ((flags & ~PROP_FLAGS) || !property_cap_valid(flags) ||
		(!conn&&!fn&&(flags&IPCBUS_PROP_REVIEW))||(!conn&&(flags&IPCBUS_PROP_PERSISTENT))){
		ipcbus_pvalue_put(value);
		return EINVAL;
	}
	if((flags&IPCBUS_PROP_SCOPED)&&flags!=(IPCBUS_PROP_SCOPED|IPCBUS_PROP_READONLY)){
		ipcbus_pvalue_put(value);
		return EINVAL;
	}
	// what outlives its process is kept by the kernel for good: not anyone's to leave about
	if((flags&IPCBUS_PROP_PERSISTENT)&&!ipcbus_policy_owns(path)){
		ipcbus_pvalue_put(value);
		return EPERM;
	}
	if(!(prop=zalloc(sizeof(*prop)))){
		ipcbus_pvalue_put(value);
		return ENOMEM;
	}
	__atomic_add_fetch(&ipcbus_alive_properties,1,__ATOMIC_RELAXED);
	prop->refs=1;
	mutex_init(&prop->read_lock,"ipcbus-property-reader");
	spinlock_init(&prop->read_state);
	INIT_WORK(&prop->read_work,property_read_work);
	completion_init(&prop->read_done,"ipcbus-property-read");
	prop->read_idle=wait_queue_initiator("ipcbus-property-idle");
	prop->conn=ipcbus_conn_get(conn);
	prop->cookie=cookie;
	prop->flags=flags;
	prop->required_cap=property_required_cap(flags);
	prop->scoped=(flags&IPCBUS_PROP_SCOPED)!=0;
	prop->fn=fn;
	prop->priv=priv;
	prop->read=read;
	prop->per_caller=per_caller;
	prop->read_priv=priv;
	prop->value_ready=!read;
	if(conn)ipcbus_sender_current(&prop->owner,conn);
	if(conn&&!conn->kernel&&prop->owner.invalid){
		ipcbus_pvalue_put(value);
		ipcbus_property_put(prop);
		return EACCES;
	}
	ipcbus_perm_init(&prop->perm,conn?&prop->owner:NULL,mode);
	prop->perm.owner_bus=owner_bus;
	prop->perm.publication=ipcbus_kpublication_get(pub);
	// given back when it goes, left behind or not, as ipcbus_property_put does
	if((r=ipcbus_name_charge(conn&&!conn->kernel,path,&prop->charged))||(r=ipcbus_charge_grow(&prop->charged,ipcbus_value_weight(value)))||
		(r=ipcbus_entry_get(IPCBUS_KIND_PROPERTY,path,name,true,&prop->entry))){
		ipcbus_pvalue_put(value);
		ipcbus_property_put(prop);
		return r;
	}
	e=prop->entry;
	int sub_error=0;
	if((conn&&!(prop->owner_sub=ipcbus_sub_new(conn,e,cookie,&sub_error)))||
		((conn||fn)&&!(prop->review=ipcbus_method_new(conn,e,cookie,fn?review_kernel:NULL,prop)))){
		ipcbus_pvalue_put(value);
		ipcbus_property_destroy(prop);
		return sub_error?:ENOMEM;
	}
	if(prop->review){
		ipcbus_perm_copy(e,&prop->perm,&prop->review->perm);
		prop->review->call_type=IPCBUS_MSG_SET;
		prop->review->required_cap=prop->required_cap;
	}
	perm_cred_current(&cred);
	if(conn&&!conn->kernel&&!ipcbus_conn_cred_bound(conn,&cred,&cred)){
		ipcbus_pvalue_put(value);
		ipcbus_property_put(prop);
		return EACCES;
	}
	(void)mutex_lock_uninterruptible(&e->wlock);
	spinlock_lock(&e->lock);
	if(e->prop&&e->prop->orphaned&&conn&&(prop->scoped||
		(cred.uid!=e->prop->perm.uid&&
		 !perm_capable(&cred,NS_CAP_SYS_ADMIN)&&
		 !ipcbus_policy_has_grant(path,&cred))||
		 (e->prop->required_cap<=NS_CAP_LAST&&
		  !perm_capable(&cred,e->prop->required_cap)))){
		spinlock_unlock(&e->lock);
		mutex_unlock(&e->wlock);
		ipcbus_pvalue_put(value);
		ipcbus_property_destroy(prop);
		return EACCES;
	}
	// the kernel takes nobody's leftovers as its own: what a user left goes, and the kernel's starts afresh
	if(e->prop&&e->prop->orphaned&&!conn){
		dropped=e->prop;
		// gone, as watchers hear, before the kernel's own comes up in its place
		ipcbus_entry_changed_perm_locked(e,false,&dropped->perm);
		e->prop=NULL;
	}
	if(e->prop&&e->prop->orphaned){
		ipcbus_property*old=e->prop;
		ipcbus_perm unused=prop->perm;
		// taken over: its value, version, description and permissions go on, watchers hear nothing
		prop->value=old->value;
		old->value=NULL;
		prop->desc=old->desc;
		old->desc=NULL;
		prop->perm=old->perm;
		prop->required_cap=old->required_cap;
		if(prop->review)prop->review->required_cap=prop->required_cap;
		old->perm=unused;
		prop->perm.uid=prop->owner.uid;
		prop->perm.gid=prop->owner.gid;
		e->prop=prop;
		// weighed while nothing can write it over and free what is weighed
		kept=ipcbus_value_weight(prop->value)+ipcbus_value_weight(prop->desc);
		spinlock_unlock(&e->lock);
		/*
		 * What it keeps now is the old one's, counted on the new owner instead
		 * of the value it came with; past its room it is kept all the same,
		 * as taking a property over is not refused for it. Under wlock still,
		 * so no write counts its value against what is not counted yet.
		 */
		ipcbus_charge_shrink(&prop->charged,ipcbus_value_weight(value));
		(void)ipcbus_charge_grow(&prop->charged,kept);
		mutex_unlock(&e->wlock);
		ipcbus_pvalue_put(value);
		ipcbus_property_put(old);
		prop->bus=bus?file_ref(bus):NULL;
		*out=prop;
		return 0;
	}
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
	ipcbus_entry_changed_locked(e,true);
	spinlock_unlock(&e->lock);
	// after the UP, which is queued already
	if(prop->value_ready&&!prop->scoped){
		ipcbus_pvalue_msg(value,&msg);
		(void)ipcbus_entry_send(e,&msg,IPCBUS_SEND_SUBS,NULL);
	}
	mutex_unlock(&e->wlock);
	ipcbus_property_put(dropped);
	prop->bus=bus?file_ref(bus):NULL;
	*out=prop;
	return 0;
}

static int property_create(ipcbus_conn*conn,file*bus,const char*path,const char*name,uint64_t cookie,uint32_t flags,uint32_t mode,uint64_t owner_bus,ipcbus_pvalue*value,ipcbus_kproperty_review_fn fn,ipcbus_kproperty_read_fn read,void*priv,bool per_caller,ipcbus_property**out){
	int r;
	*out=NULL;
	(void)mutex_lock_uninterruptible(&ipcbus_publication_lock);
	r=conn&&!conn->kernel?ipcbus_path_claim(conn,path):0;
	if(!r)r=property_create_inner(conn,bus,path,name,cookie,flags,mode,owner_bus,NULL,value,fn,read,priv,per_caller,out);
	else ipcbus_pvalue_put(value);
	mutex_unlock(&ipcbus_publication_lock);
	return r;
}

int ipcbus_kpublication_property(ipcbus_kpublication*pub,const char*path,const char*name,
	uint64_t bus,ipcbus_kproperty_read_fn fn,void*priv,ipcbus_kproperty**out){
	if(!pub||!fn||!out||pub->open||pub->count>=ARRAY_SIZE(pub->entries))return EINVAL;
	ipcbus_src empty={0};
	ipcbus_sender kernel={0};
	ipcbus_pvalue*value;
	int error=ipcbus_check_names(path,name);
	if(error)return error;
	error=ipcbus_pvalue_new(&empty,&kernel,&value);
	if(error)return error;
	mutex_lock_uninterruptible(&ipcbus_publication_lock);
	error=property_create_inner(NULL,NULL,path,name,0,IPCBUS_PROP_READONLY,
		0444,bus,pub,value,NULL,fn,priv,false,out);
	if(!error)ipcbus_kpublication_add(pub,(*out)->entry);
	mutex_unlock(&ipcbus_publication_lock);
	return error;
}

int ipcbus_property_create(ipcbus_conn*conn,file*bus,const char*path,const char*name,uint64_t cookie,uint32_t flags,uint32_t mode,ipcbus_pvalue*value,ipcbus_kproperty_review_fn fn,void*priv,ipcbus_property**out){
	return property_create(conn,bus,path,name,cookie,flags,mode,0,value,fn,NULL,priv,false,out);
}

int ipcbus_property_create_reader(const char*path,const char*name,uint32_t flags,uint32_t mode,uint64_t owner_bus,ipcbus_pvalue*value,ipcbus_kproperty_review_fn fn,ipcbus_kproperty_read_fn read,void*priv,bool per_caller,ipcbus_property**out){
	return property_create(NULL,NULL,path,name,0,flags,mode,owner_bus,value,fn,read,priv,per_caller,out);
}

void ipcbus_property_destroy(ipcbus_property*prop){
	ipcbus_entry*e;
	ipcbus_pvalue*old=NULL;
	ipcbus_method*review;
	if(!prop)return;
	e=prop->entry;
	(void)mutex_lock_uninterruptible(&e->wlock);
	spinlock_lock(&e->lock);
	review=prop->review;
	prop->review=NULL;
	if(e->prop==prop){
		// after every value it had, which is ahead in the same queues
		ipcbus_entry_changed_perm_locked(e,false,&prop->perm);
		e->prop=NULL;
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
	mutex_lock_uninterruptible(&prop->read_lock);
	spinlock_lock(&prop->read_state);
	prop->read=NULL;
	prop->read_priv=NULL;
	spinlock_unlock(&prop->read_state);
	mutex_unlock(&prop->read_lock);
	flush_work(&prop->read_work);
	/* A reader that observed the getter must leave before its context goes. */
	spinlock_lock(&prop->read_state);
	while(prop->read_waiters)
		(void)wait_queue_wait_guarded_uninterruptible(&prop->read_idle,&prop->read_state);
	spinlock_unlock(&prop->read_state);
	if(review)ipcbus_method_destroy(review);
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

void ipcbus_property_release(ipcbus_property*prop){
	ipcbus_property_get(prop);
	ipcbus_entry*e=prop->entry;
	ipcbus_method*review=NULL;
	ipcbus_sub*owner_sub=NULL;
	ipcbus_conn*conn=NULL;
	bool keep;
	// no write is half way through telling the owner while it goes
	(void)mutex_lock_uninterruptible(&e->wlock);
	spinlock_lock(&e->lock);
	if((keep=e->prop==prop&&prop->conn&&(prop->flags&IPCBUS_PROP_PERSISTENT))){
		prop->orphaned=true;
		// the kernel owns it from now on
		ipcbus_sender_put(&prop->owner);
		prop->owner=(ipcbus_sender){0};
		review=prop->review;
		prop->review=NULL;
		owner_sub=prop->owner_sub;
		prop->owner_sub=NULL;
		conn=prop->conn;
		prop->conn=NULL;
	}
	spinlock_unlock(&e->lock);
	mutex_unlock(&e->wlock);
	if(!keep){
		ipcbus_property_destroy(prop);
		ipcbus_property_put(prop);
		return;
	}
	// reviews on their way fail, and nothing more reaches the owner's bus
	if(review)ipcbus_method_destroy(review);
	if(owner_sub)ipcbus_sub_destroy(owner_sub);
	ipcbus_conn_put(conn);
	if(prop->bus){
		file_unref(prop->bus);
		prop->bus=NULL;
	}
	// the handle's reference keeps the orphan now, until it is taken over
	ipcbus_property_put(prop);
}

bool ipcbus_property_owned_by(ipcbus_property*prop,ipcbus_conn*conn){
	bool owner;
	spinlock_lock(&prop->entry->lock);
	owner=!prop->orphaned&&prop->conn==conn;
	spinlock_unlock(&prop->entry->lock);
	return owner;
}

int ipcbus_property_set_flags_cred(ipcbus_property*prop,uint32_t flags,
	const perm_cred*cred){
	if(flags&~PROP_FLAGS)return EINVAL;
	if((flags&IPCBUS_PROP_SCOPED)||prop->scoped)return EINVAL;
	if((flags&IPCBUS_PROP_REVIEW)&&!prop->review)return EINVAL;
	if(!property_cap_valid(flags))
		return EINVAL;
	if((flags&IPCBUS_PROP_PERSISTENT)&&!prop->conn)return EINVAL;
	// as when it is made: keeping it past its process is not anyone's to ask, its key starting with its path
	if((flags&IPCBUS_PROP_PERSISTENT)&&!(prop->flags&IPCBUS_PROP_PERSISTENT)&&!ipcbus_policy_owns(prop->entry->key))return EPERM;
	spinlock_lock(&prop->entry->lock);
	int r=0;
	if(prop->entry->prop!=prop)r=ENOENT;
	else if(cred&&prop->required_cap<=NS_CAP_LAST&&
		!(cred->caps&(UINT64_C(1)<<prop->required_cap)))r=EACCES;
	else{
		prop->flags=flags;
		prop->required_cap=property_required_cap(flags);
		if(prop->review)prop->review->required_cap=prop->required_cap;
	}
	spinlock_unlock(&prop->entry->lock);
	return r;
}

int ipcbus_property_set_flags(ipcbus_property*prop,uint32_t flags){
	return ipcbus_property_set_flags_cred(prop,flags,NULL);
}

int ipcbus_property_set_reader(ipcbus_property*prop,task*reader,uint64_t bus){
	task*old=NULL;
	int r=0;
	if(!prop->scoped||(reader&&!bus)||(!reader&&bus))return EINVAL;
	spinlock_lock(&prop->entry->lock);
	if(prop->entry->prop!=prop)r=ENOENT;
	else{
		old=prop->reader_task;
		prop->reader_task=reader?task_get(reader):NULL;
		prop->reader_uid=reader?reader->euid:0;
		prop->reader_gid=reader?reader->egid:0;
		prop->reader_bus=bus;
	}
	spinlock_unlock(&prop->entry->lock);
	task_put(old);
	return r;
}

/* Scoped values only leave through the calling process's direct read. */
bool ipcbus_property_allows(const ipcbus_property*prop,const perm_cred*cred,uint32_t want){
	if(prop->required_cap<=NS_CAP_LAST&&(!cred||
		!(cred->caps&(UINT64_C(1)<<prop->required_cap))))return false;
	if(prop->scoped&&cred){
		task*caller=task_current(),*reader=prop->reader_task;
		if(!caller||!reader||caller->tgid!=reader->pid||__atomic_load_n(&reader->exiting,__ATOMIC_ACQUIRE)||reader->state==TASK_ZOMBIE||
			reader->state==TASK_DEAD||cred->bus!=prop->reader_bus||
			(cred->invalid&(PERM_CRED_UID_INVALID|PERM_CRED_GID_INVALID))||
			cred->uid!=prop->reader_uid||cred->gid!=prop->reader_gid)return false;
	}
	return ipcbus_perm_allows_locked(&prop->perm,cred,want);
}

static void property_read_work(work_struct*work){
	ipcbus_property*found=container_of_work(work,ipcbus_property,read_work);
	int r=0;
	uint64_t version=0;
	ipcbus_pvalue*fresh=NULL;
	mutex_lock_uninterruptible(&found->read_lock);
	if(found->read){
		spinlock_lock(&found->entry->lock);
		bool alive=found->entry->prop==found;
		if(alive)version=found->value->version;
		spinlock_unlock(&found->entry->lock);
		if(!alive)r=ENOENT;
		else{
			ipcbus_writer w;
			const void*data;
			size_t len;
			ipcbus_writer_init(&w,NULL,0);
			r=found->read(&w,found->read_ctx,found->read_priv);
			if(!r)r=ipcbus_writer_finish(&w,&data,&len);
			if(!r){
				ipcbus_src src={.kptr=data,.len=len};
				ipcbus_sender who={0};
				r=ipcbus_pvalue_new(&src,&who,&fresh);
			}
			ipcbus_writer_fini(&w);
		}
	}else r=ENOENT;
	mutex_unlock(&found->read_lock);
	if(fresh)fresh->version=version;
	spinlock_lock(&found->read_state);
	found->read_value=fresh;
	found->read_result=r;
	int old=__atomic_exchange_n(&found->read_error,r,__ATOMIC_ACQ_REL);
	found->reading=false;
	read_settle(found);
	complete_all(&found->read_done);
	spinlock_unlock(&found->read_state);
	if(r==ETIMEDOUT&&old!=r)log_warning("unavailable path=%s name=%s service=kernel stage=getter error=%d",
		found->entry->key,found->entry->name,r);
}

int ipcbus_property_refresh(ipcbus_property*found,ipcbus_pvalue**value,const ipcbus_kread*given){
	ipcbus_kread wanted,*ctx=NULL;
	spinlock_lock(&found->entry->lock);
	bool closed=found->conn&&
		__atomic_load_n(&found->conn->closed,__ATOMIC_ACQUIRE);
	spinlock_unlock(&found->entry->lock);
	if(closed)return ECONNRESET;
	if(given)wanted=*given;
	else ipcbus_read_current(&wanted,NULL);
	/*
	 * A getter runs once for everyone waiting, and its result serves them
	 * unless it was made for another caller. Whoever finds one running
	 * joins it rather than waiting for it to end and asking again.
	 */
	for(;;){
		int r=0;
		uint64_t gen;
		bool used=false,retry_caller=false;
		spinlock_lock(&found->read_state);
		if(!found->read){
			spinlock_unlock(&found->read_state);
			free(ctx);
			spinlock_lock(&found->entry->lock);
			bool ready=found->value_ready;
			spinlock_unlock(&found->entry->lock);
			return ready?0:EAGAIN;
		}
		if(!read_wq){spinlock_unlock(&found->read_state);free(ctx);return ENOTSUP;}
		/* A result made for another caller never serves this one, and
		 * whoever finds no read running starts the one it needs. */
		if(!found->reading){
			/* Waiters of the last result must see it first: starting a
			 * new read now would take its generation away from them. */
			if(found->read_waiters){
				spinlock_unlock(&found->read_state);
				task_yield();
				continue;
			}
			if(!ctx){
				spinlock_unlock(&found->read_state);
				if(!(ctx=malloc(sizeof(*ctx))))return ENOMEM;
				*ctx=wanted;
				continue;
			}
			found->reading=true;
			found->read_gen++;
			found->read_ctx=ctx;
			ctx=NULL;
			completion_reinit(&found->read_done);
			queue_work(read_wq,&found->read_work);
		}
		gen=found->read_gen;
		found->read_waiters++;
		spinlock_unlock(&found->read_state);
		// someone else started one while this caller's was being made
		free(ctx);
		ctx=NULL;
		uint64_t timeout=__atomic_load_n(&found->test_read_timeout_ms,__ATOMIC_ACQUIRE);
		r=wait_for_completion_handoff_timeout(&found->read_done,timeout?:1000);
		if(found->test_read_wait)found->test_read_wait(r,found->test_read_data);
		spinlock_lock(&found->read_state);
		if(!--found->read_waiters)wait_queue_wake_all(&found->read_idle);
		if(!r&&gen==found->read_gen){
			if(reuse_read(found,&wanted)){
				r=found->read_result;
				if(!r){
					ipcbus_pvalue_put(*value);
					*value=ipcbus_pvalue_get(found->read_value);
					used=true;
				}
			}else retry_caller=true;
		}
		bool report=r==ETIMEDOUT&&found->reading&&
			__atomic_exchange_n(&found->read_error,r,__ATOMIC_ACQ_REL)!=r;
		read_settle(found);
		spinlock_unlock(&found->read_state);
		if(report)log_warning("unavailable path=%s name=%s service=kernel stage=getter error=%d",
			found->entry->key,found->entry->name,r);
		if(r)return r;
		if(used)return 0;
		if(retry_caller)continue;
	}
	log_debug("ipcbus: refresh gave up path=%s name=%s bus=%u",found->entry->key,
		found->entry->name,(unsigned)wanted.bus);
	return EAGAIN;
}

int ipcbus_property_lookup_read(const char*path,const char*name,const perm_cred*cred,uint32_t want,const ipcbus_kread*read,ipcbus_property**prop,ipcbus_pvalue**value){
	ipcbus_property*found=NULL;
	ipcbus_entry*e;
	int r;
	if(prop)*prop=NULL;
	if(value)*value=NULL;
	if((r=ipcbus_namespace_prepare(path)))return r;
	if((r=ipcbus_entry_get(IPCBUS_KIND_PROPERTY,path,name,false,&e)))return r;
	if(((want&PERM_READ)||value)&&(r=security_ipcbus_property_read(cred,e))){ipcbus_entry_put(e);return r;}
	spinlock_lock(&e->lock);
	if(!e->prop)r=ENOENT;
	else if(want&&!ipcbus_property_allows(e->prop,cred,want))r=EACCES;
	else if(e->prop->conn&&
		__atomic_load_n(&e->prop->conn->closed,__ATOMIC_ACQUIRE))r=ECONNRESET;
	else{
		found=ipcbus_property_get(e->prop);
		if(value)*value=ipcbus_pvalue_get(found->value);
	}
	spinlock_unlock(&e->lock);
	if(found&&value)r=ipcbus_property_refresh(found,value,read);
	/* A caller's access can change while a lazy getter runs. */
	if(!r&&found){
		spinlock_lock(&e->lock);
		/* A successful read owns a reference and its value; unlinking the
		 * property after its getter ran must not revoke that in-flight result.
		 * Callers that request a property handle still need a published entry. */
		if(e->prop!=found&&prop)r=ENOENT;
		else if(cred&&!ipcbus_property_allows(found,cred,want))r=EACCES;
		else if(found->conn&&
			__atomic_load_n(&found->conn->closed,__ATOMIC_ACQUIRE))r=ECONNRESET;
		spinlock_unlock(&e->lock);
	}
	if(r&&value){ipcbus_pvalue_put(*value);*value=NULL;}
	if(!r&&prop)*prop=ipcbus_property_get(found);
	ipcbus_property_put(found);
	ipcbus_entry_put(e);
	return r;
}

int ipcbus_property_lookup(const char*path,const char*name,const perm_cred*cred,uint32_t want,ipcbus_property**prop,ipcbus_pvalue**value){
	return ipcbus_property_lookup_read(path,name,cred,want,NULL,prop,value);
}

// by entry address, the order several wlocks are taken in, values going along
static void sort_by_entry(ipcbus_entry**entries,void**along,size_t n){
	for(size_t i=1;i<n;i++){
		ipcbus_entry*e=entries[i];
		void*a=along?along[i]:NULL;
		size_t j=i;
		for(;j&&(uintptr_t)entries[j-1]>(uintptr_t)e;j--){
			entries[j]=entries[j-1];
			if(along)along[j]=along[j-1];
		}
		entries[j]=e;
		if(along)along[j]=a;
	}
}

static int lock_all(ipcbus_entry**entries,size_t n,size_t*locked){
	int r=0;
	for(*locked=0;*locked<n;(*locked)++)if((r=mutex_lock(&entries[*locked]->wlock)))break;
	return r;
}

static void unlock_all(ipcbus_entry**entries,size_t locked){
	while(locked)mutex_unlock(&entries[--locked]->wlock);
}

// the value e's property has, as the message telling of it; its wlock held, which keeps it
static void value_msg(ipcbus_entry*e,ipcbus_msg*msg){
	ipcbus_pvalue_msg(e->prop->value,msg);
}

int ipcbus_property_write_many(ipcbus_property**props,ipcbus_pvalue**values,
	size_t n,bool owner,const perm_cred*cred){
	ipcbus_entry*entries[IPCBUS_PROP_MANY_MAX];
	void*along[IPCBUS_PROP_MANY_MAX];
	ipcbus_property*which[IPCBUS_PROP_MANY_MAX];
	size_t locked=0;
	int r=0;
	if(!n||n>IPCBUS_PROP_MANY_MAX)r=EINVAL;
	for(size_t i=0;i<n&&!r;i++){
		if(props[i]->scoped){r=EINVAL;break;}
		entries[i]=props[i]->entry;
		r=security_ipcbus_property_write(cred,entries[i]);
		if(r)break;
		along[i]=values[i];
	}
	if(!r){
		sort_by_entry(entries,along,n);
		// each property is its entry's, so it follows from the order
		for(size_t i=0;i<n;i++)for(size_t j=0;j<n;j++)if(props[j]->entry==entries[i])which[i]=props[j];
	}
	// one property once
	for(size_t i=1;i<n&&!r;i++)if(entries[i]==entries[i-1])r=EINVAL;
	if(!r)r=lock_all(entries,n,&locked);
	// none written unless all are still there, and still the ones its owner was given
	for(size_t i=0;i<n&&!r;i++){
		spinlock_lock(&entries[i]->lock);
		if(entries[i]->prop!=which[i]||which[i]->orphaned)r=ENOENT;
		else if(which[i]->conn&&
			__atomic_load_n(&which[i]->conn->closed,__ATOMIC_ACQUIRE))r=ECONNRESET;
		else if(cred&&which[i]->required_cap<=NS_CAP_LAST&&
			!(cred->caps&(UINT64_C(1)<<which[i]->required_cap)))r=EACCES;
		else if(owner&&(which[i]->flags&(IPCBUS_PROP_READONLY|IPCBUS_PROP_REVIEW))==
			(IPCBUS_PROP_READONLY|IPCBUS_PROP_REVIEW))r=EACCES;
		else if(!owner&&!ipcbus_perm_allows_locked(&which[i]->perm,cred,PERM_WRITE))r=EACCES;
		spinlock_unlock(&entries[i]->lock);
	}
	/*
	 * Each new value counted on its owner's user before any goes in, by
	 * what it adds to the one it replaces, which the wlocks held keep: one
	 * past the room fails them all, what was counted given back. A batch
	 * then fits where its writes one at a time would.
	 */
	for(size_t i=0;i<n&&!r;i++){
		uint32_t now=ipcbus_value_weight(which[i]->value),then=ipcbus_value_weight(along[i]);
		if(then>now&&(r=ipcbus_charge_grow(&which[i]->charged,then-now)))while(i--){
			now=ipcbus_value_weight(which[i]->value);
			then=ipcbus_value_weight(along[i]);
			if(then>now)ipcbus_charge_shrink(&which[i]->charged,then-now);
		}
	}
	for(size_t i=0;i<n&&!r;i++){
		ipcbus_entry*e=entries[i];
		ipcbus_pvalue*value=along[i];
		uint32_t then=ipcbus_value_weight(value),now;
		spinlock_lock(&e->lock);
		value->version=++e->seq;
		// the old value goes back in its place, to be put
		along[i]=e->prop->value;
		e->prop->value=value;
		e->prop->value_ready=true;
		spinlock_unlock(&e->lock);
		if((now=ipcbus_value_weight(along[i]))>then)ipcbus_charge_shrink(&which[i]->charged,now-then);
	}
	if(!r)ipcbus_entry_send_batch(entries,n,value_msg);
	unlock_all(entries,locked);
	// the old values, or the new ones none of which went in
	for(size_t i=0;i<n;i++)ipcbus_pvalue_put(r?values[i]:along[i]);
	return r;
}

int ipcbus_property_read_path(const char*path,const perm_cred*cred,const ipcbus_kread*read,ipcbus_writer*w,int*count){
	size_t len=strlen(path),cap=0,n,total,kept=0,locked=0;
	ipcbus_entry**found=NULL;
	ipcbus_pvalue**values;
	int r;
	*count=0;
	// only what is right at the path: its node holds it, nothing else is looked at
	// more than a list has, seen only on a later look with room enough, is too many all the same
	while((n=ipcbus_entry_collect_visible(path,false,found,cap,&total,read,cred)),total>cap||total>IPCBUS_LIST_MAX){
		while(n)ipcbus_entry_put(found[--n]);
		free(found);
		if(total>IPCBUS_LIST_MAX)return E2BIG;
		cap=total+16;
		if(!(found=zalloc(cap*sizeof(*found)*3)))return ENOMEM;
	}
	// the properties right at the path, the rest let go
	for(size_t i=0;i<n;i++){
		ipcbus_entry*e=found[i];
		if(e->kind==IPCBUS_KIND_PROPERTY&&(size_t)(e->name-e->key)-1==len)found[kept++]=e;
		else ipcbus_entry_put(e);
	}
	values=(ipcbus_pvalue**)(found+cap);
	ipcbus_property**props=(ipcbus_property**)(values+cap);
	sort_by_entry(found,NULL,kept);
	// writes of several hold all their wlocks, so this sees all of one or none
	if(!(r=lock_all(found,kept,&locked)))for(size_t i=0;i<kept;i++){
		ipcbus_property*prop;
		if((r=security_ipcbus_property_read(cred,found[i])))break;
		spinlock_lock(&found[i]->lock);
		prop=found[i]->prop;
		bool closed=prop&&prop->conn&&
			__atomic_load_n(&prop->conn->closed,__ATOMIC_ACQUIRE);
		// one the caller may not read is not there for it
		values[i]=prop&&!closed&&!prop->scoped&&
			ipcbus_property_allows(prop,cred,PERM_READ)?
			ipcbus_pvalue_get(prop->value):NULL;
		if(values[i])props[i]=ipcbus_property_get(prop);
		spinlock_unlock(&found[i]->lock);
	}
	unlock_all(found,locked);
	for(size_t i=0;i<kept&&!r;i++)if(props[i]){
		r=ipcbus_property_refresh(props[i],&values[i],read);
		if(r==ECONNRESET){
#ifdef CONFIG_FULL_SELFTEST
			void(*test_hook)(ipcbus_entry*,ipcbus_property*)=
				ipcbus_property_read_path_test_hook;
			if(test_hook)test_hook(found[i],props[i]);
#endif
			spinlock_lock(&found[i]->lock);
			bool absent=found[i]->prop!=props[i]||
				(props[i]->conn&&__atomic_load_n(&props[i]->conn->closed,
				__ATOMIC_ACQUIRE));
			spinlock_unlock(&found[i]->lock);
			if(absent){
				ipcbus_pvalue_put(values[i]);
				values[i]=NULL;
				r=0;
			}
		}
	}
	// one taken away while its value was made is not given out
	for(size_t i=0;i<kept&&!r;i++)if(props[i]){
		spinlock_lock(&found[i]->lock);
		bool closed=props[i]->conn&&
			__atomic_load_n(&props[i]->conn->closed,__ATOMIC_ACQUIRE);
		if(found[i]->prop!=props[i]||closed||
			!ipcbus_property_allows(props[i],cred,PERM_READ)){
			ipcbus_pvalue_put(values[i]);
			values[i]=NULL;
		}
		spinlock_unlock(&found[i]->lock);
	}
	for(size_t i=0;i<kept;i++){
		if(!r&&values[i]){
			ipcbus_view v=ipcbus_view_root(values[i]->data,values[i]->len,NULL);
			ipcbus_write_key(w,found[i]->name);
			// one value as deep as a value may be has no room left under the name: it reads as null
			if(w->depth+ipcbus_view_depth(v)>IPCBUS_VALUE_DEPTH)ipcbus_write_null(w);
			else ipcbus_write_view(w,v);
			(*count)++;
		}
		ipcbus_pvalue_put(values[i]);
		ipcbus_property_put(props[i]);
		ipcbus_entry_put(found[i]);
	}
	free(found);
	return r;
}

// what a refusal is reported as: the owner's errno when it answered with one
static int refused(int32_t status){
	return status<0&&status>-4096?(int)-status:EPERM;
}

// a reviewed write: the owner's answer, after it wrote whatever it accepted
static int review(ipcbus_method*m,ipcbus_pvalue*value,ipcbus_conn*caller,int timeout_ms,int32_t*status){
	ipcbus_pending*p;
	ipcbus_msg msg;
	perm_cred cred;
	const perm_cred*caller_cred=NULL;
	int r;
	if(m->fn){
		if(value->who.bus){
			if(!perm_cred_lookup(value->who.pid,value->who.start_ns,&cred,NULL))
				return EACCES;
			if(!ipcbus_conn_cred_bound(caller,&cred,&cred))return EACCES;
			cred.bus=value->who.bus;
			caller_cred=&cred;
		}
#ifdef CONFIG_FULL_SELFTEST
		if(ipcbus_review_cred_test_hook)
			ipcbus_review_cred_test_hook(caller_cred);
#endif
		ipcbus_kcall kc={.req=(const uint8_t*)value->data,.req_len=value->len,
			.who=value->who,.value=value,.cred=caller_cred};
		return ipcbus_kmethod_invoke(m,&kc,status);
	}
	if(!(p=ipcbus_pending_new(caller,m,false)))return ENOMEM;
	// the answer is a status only
	p->reply_cap=0;
	ipcbus_pvalue_msg(value,&msg);
	if(!(r=ipcbus_call_start(p,&msg)))r=ipcbus_call_wait(p,timeout_ms);
	// an answer that came with a value anyway still answered
	if(!r||r==EMSGSIZE){
		*status=p->status;
		r=0;
	}
	ipcbus_pending_put(p);
	return r;
}

int ipcbus_property_write(ipcbus_property*prop,ipcbus_pvalue*value,bool owner,const perm_cred*cred,ipcbus_conn*caller,int timeout_ms,int32_t*status,uint64_t*version){
	ipcbus_entry*e=prop->entry;
	ipcbus_method*m=NULL;
	int r=0;
	*status=0;
	*version=0;
	r=security_ipcbus_property_write(cred,e);
	if(r){
		ipcbus_pvalue_put(value);
		return r;
	}
	if(owner){
		if(cred&&prop->required_cap<=NS_CAP_LAST&&
			!(cred->caps&(UINT64_C(1)<<prop->required_cap))){
			ipcbus_pvalue_put(value);
			return EACCES;
		}
		if((prop->flags&(IPCBUS_PROP_READONLY|IPCBUS_PROP_REVIEW))==
			(IPCBUS_PROP_READONLY|IPCBUS_PROP_REVIEW)){
			ipcbus_pvalue_put(value);
			return EACCES;
		}
		return store(prop,value,false,version);
	}
	spinlock_lock(&e->lock);
	if(e->prop!=prop)r=ENOENT;
	else if(prop->required_cap<=NS_CAP_LAST&&(!cred||
		!(cred->caps&(UINT64_C(1)<<prop->required_cap))))r=EACCES;
	else if(prop->flags&IPCBUS_PROP_READONLY)r=EACCES;
	else if(!ipcbus_perm_allows_locked(&prop->perm,cred,PERM_WRITE))r=EACCES;
	else if(prop->conn&&
		__atomic_load_n(&prop->conn->closed,__ATOMIC_ACQUIRE))r=ECONNRESET;
	// nobody is left to review it
	else if((prop->flags&IPCBUS_PROP_REVIEW)&&prop->orphaned)r=ECONNRESET;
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
