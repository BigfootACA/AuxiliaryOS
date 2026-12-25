/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS names
 *
 * One table of (kind, path, name). The namespace is open: anyone may
 * take a name nobody holds. Channels, methods and properties are separate
 * kinds, so a path can have one of each by the same name.
 *
 * Every path in use has a node in the table too, of kind IPCBUS_KIND_PATH,
 * which the names right under it and the nodes of the paths right below
 * it hang off, so what is under a path is found by walking that much and
 * no more, however much else there is. A node goes with the last thing
 * hanging off it.
 *
 * The table is hashed with SipHash under a key of the kernel's, so which
 * names fall together cannot be worked out beforehand: from the timer
 * until the random number generator is ready, then from that, the table
 * hashed again once.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"
#include<kernel/mm/fault.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/ns/capable.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/time/timer.h>
#include<kernel/sensors/sensor.h>
#include<kernel/task/task.h>

_Static_assert(IPCBUS_MAX_GROUPS==TASK_NGROUPS,
	"IPCBUS supplementary-group transport must match task credentials");
#include<kernel/ns/capable.h>

spinlock ipcbus_ns_lock=spinlock_initiator;
static hashmap names=hashmap_initiator;
static avl_root ordered_names;

static int compare_key(const ipcbus_entry*entry,const char*path,const char*name,uint8_t kind){
	int r=strcmp(entry->key,path);
	if(!r)r=strcmp(entry->name,name);
	return r?r:(int)entry->kind-(int)kind;
}

static void order_add(ipcbus_entry*entry){
	avl_node**slot=&ordered_names.node,*parent=NULL;
	while(*slot){
		ipcbus_entry*at=container_of(*slot,ipcbus_entry,order);
		parent=*slot;
		slot=compare_key(entry,at->key,at->name,at->kind)<0?&parent->left:&parent->right;
	}
	avl_insert(&ordered_names,&entry->order,parent,slot);
}

static ipcbus_entry*order_after(const char*path,const char*name,uint8_t kind){
	avl_node*node=ordered_names.node;
	ipcbus_entry*after=NULL;
	while(node){
		ipcbus_entry*entry=container_of(node,ipcbus_entry,order);
		if(compare_key(entry,path,name,kind)>0){after=entry;node=node->left;}
		else node=node->right;
	}
	return after;
}

static ipcbus_entry*order_next(ipcbus_entry*entry){
	avl_node*node=&entry->order;
	if(node->right){
		for(node=node->right;node->left;node=node->left);
		return container_of(node,ipcbus_entry,order);
	}
	while(node->parent&&node==node->parent->right)node=node->parent;
	return node->parent?container_of(node->parent,ipcbus_entry,order):NULL;
}
// how many of the table's are paths' nodes, under ipcbus_ns_lock
static size_t path_nodes;

/*
 * How many names each unprivileged user holds, under ipcbus_ns_lock:
 * a fixed table, so a name is counted with nothing allocated under the
 * lock. Anyone may make names by subscribing to ones nobody holds, and
 * would otherwise fill the table for everyone. Each holder counts against
 * its own user, not the name against whoever made it first: a name kept
 * by others' subscriptions would else stay counted against a user who no
 * longer holds it, for as long as they cared to keep it.
 */
static struct{uint32_t uid;uint32_t count;}makers[IPCBUS_ENTRY_USERS];

// uid's slot, or a free one for it with make; NULL when there is none
static typeof(makers[0])*maker_slot_locked(uint32_t uid,bool make){
	typeof(makers[0])*free_slot=NULL;
	for(size_t i=0;i<IPCBUS_ENTRY_USERS;i++){
		if(makers[i].count&&makers[i].uid==uid)return &makers[i];
		if(!makers[i].count&&!free_slot)free_slot=&makers[i];
	}
	if(!make||!free_slot)return NULL;
	free_slot->uid=uid;
	return free_slot;
}

/*
 * The entries a name at path keeps: itself and the node of each leading
 * part of its path, "/" too. Counting only the name, a path deep and of
 * its own for each would keep a hundred nodes for every one counted.
 */
static uint32_t name_weight(const char*path){
	size_t plen=strlen(path);
	uint32_t nodes=1;
	for(size_t i=1;i<plen;i++)if(path[i]=='/')nodes++;
	if(plen>1)nodes++;
	return nodes+1;
}

int ipcbus_name_charge(bool user,const char*path,ipcbus_charge*charge){
	task*t=task_current();
	typeof(makers[0])*slot;
	uint32_t uid,weight=name_weight(path);
	int r=0;
	*charge=(ipcbus_charge){0};
	// the kernel's own, made in whichever task it runs in, are no user's
	if (!user || !t || !t->mm || task_capable_noaudit(t, NS_CAP_SYS_RESOURCE))
		return 0;
	uid = t->euid;
	spinlock_lock(&ipcbus_ns_lock);
	if(!(slot=maker_slot_locked(uid,true)))r=ENOSPC;
	else if(slot->count+weight>IPCBUS_ENTRIES_UID_MAX)r=EDQUOT;
	else slot->count+=weight;
	spinlock_unlock(&ipcbus_ns_lock);
	if(!r)*charge=(ipcbus_charge){uid,weight,0};
	return r;
}

void ipcbus_name_uncharge(ipcbus_charge*charge){
	typeof(makers[0])*slot;
	if (!charge->weight)
		return;
	spinlock_lock(&ipcbus_ns_lock);
	if((slot=maker_slot_locked(charge->uid,false))&&!WARN_ON(slot->count<charge->weight))slot->count-=charge->weight;
	spinlock_unlock(&ipcbus_ns_lock);
	*charge=(ipcbus_charge){0};
}

int ipcbus_charge_grow(ipcbus_charge*charge,uint32_t weight){
	typeof(makers[0])*slot;
	int r=0;
	if (!charge->weight || !weight)
		return 0;
	spinlock_lock(&ipcbus_ns_lock);
	// the name it holds keeps the user's slot
	if(!(slot=maker_slot_locked(charge->uid,false))||slot->count+weight>IPCBUS_ENTRIES_UID_MAX||charge->weight+weight<weight)r=EDQUOT;
	else{
		slot->count+=weight;
		charge->weight+=weight;
		charge->grown+=weight;
	}
	spinlock_unlock(&ipcbus_ns_lock);
	return r;
}

void ipcbus_charge_shrink(ipcbus_charge*charge,uint32_t weight){
	typeof(makers[0])*slot;
	if (!charge->weight || !weight)
		return;
	spinlock_lock(&ipcbus_ns_lock);
	/*
	 * One taken over uncounted, as a persistent property's value may be,
	 * gives back what was counted beyond the name, never the name's own.
	 */
	if(weight>charge->grown)weight=charge->grown;
	if((slot=maker_slot_locked(charge->uid,false))&&!WARN_ON(slot->count<weight)){
		slot->count-=weight;
		charge->weight-=weight;
		charge->grown-=weight;
	}
	spinlock_unlock(&ipcbus_ns_lock);
}

static uint64_t sip_key[2];
static bool sip_keyed,sip_strong;

static uint64_t rotl(uint64_t x,int b){
	return (x<<b)|(x>>(64-b));
}

#define SIPROUND do{ \
	v0+=v1;v1=rotl(v1,13);v1^=v0;v0=rotl(v0,32); \
	v2+=v3;v3=rotl(v3,16);v3^=v2; \
	v0+=v3;v3=rotl(v3,21);v3^=v0; \
	v2+=v1;v1=rotl(v1,17);v1^=v2;v2=rotl(v2,32); \
}while(0)

// SipHash-2-4 of in under key, little endian as the CPUs this runs on
uint64_t ipcbus_siphash(const uint64_t key[2],const void*data,size_t len){
	const uint8_t*in=data;
	uint64_t v0=UINT64_C(0x736f6d6570736575)^key[0],v1=UINT64_C(0x646f72616e646f6d)^key[1];
	uint64_t v2=UINT64_C(0x6c7967656e657261)^key[0],v3=UINT64_C(0x7465646279746573)^key[1];
	uint64_t m,b=(uint64_t)len<<56;
	size_t i=0;
	for(;i+8<=len;i+=8){
		memcpy(&m,in+i,sizeof(m));
		v3^=m;
		SIPROUND;
		SIPROUND;
		v0^=m;
	}
	for(size_t k=0;i+k<len;k++)b|=(uint64_t)in[i+k]<<(8*k);
	v3^=b;
	SIPROUND;
	SIPROUND;
	v0^=b;
	v2^=0xff;
	SIPROUND;
	SIPROUND;
	SIPROUND;
	SIPROUND;
	return v0^v1^v2^v3;
}

void ipcbus_read_current(ipcbus_kread*read,const ipcbus_conn*bus){
	task*t=task_current();
	*read=(ipcbus_kread){.bus=bus?bus->id:0};
	if((bus&&bus->kernel)||!t||!t->mm){
		read->kernel=true;
		return;
	}
	read->uid=t->euid;
	read->gid=t->egid;
	read->pid=t->pid;
	read->tgid=t->tgid;
	read->ngroups=MIN(t->ngroups,(uint32_t)ARRAY_SIZE(read->groups));
	task_ptrace_creds_current(&read->ptrace);
	for(uint32_t i=0;i<t->ngroups&&i<ARRAY_SIZE(read->groups);i++)read->groups[i]=t->groups[i];
}

void ipcbus_read_bound(ipcbus_kread*read,const ipcbus_conn*bus,const perm_cred*cred){
	ipcbus_read_current(read,bus);
	if(!cred||read->kernel)return;
	read->uid=cred->uid;
	read->gid=cred->gid;
	read->ngroups=MIN(cred->ngroups,(uint32_t)ARRAY_SIZE(read->groups));
	memcpy(read->groups,cred->groups,read->ngroups*sizeof(read->groups[0]));
	read->ptrace.euid=cred->uid;
	read->ptrace.egid=cred->gid;
	read->ptrace.uid=cred->ruid;
	read->ptrace.gid=cred->rgid;
	read->ptrace.permitted=cred->permitted;
	read->ptrace.effective=cred->caps;
	read->ptrace.invalid=cred->invalid;
	read->ptrace.role=cred->role;
	strlcpy(read->ptrace.unit,cred->role_unit,sizeof(read->ptrace.unit));
}

int ipcbus_copy_path(mm_struct*mm,uintn_t upath,char*path){
	int r;
	if(!upath)return EFAULT;
	if((r=mm_copy_str_from_user(mm,path,upath,IPCBUS_PATH_MAX)))return r;
	return ipcbus_check_path(path);
}

int ipcbus_sub_flags(uint32_t flags,uint8_t*mode,uint8_t*kind){
	uint32_t prefix=flags&(IPCBUS_REG_PREFIX|IPCBUS_REG_NAMES|IPCBUS_REG_MONITOR|IPCBUS_REG_ACTIVATOR);
	uint32_t object=flags&(IPCBUS_REG_PROPERTY|IPCBUS_REG_METHOD);
	if(flags&~(prefix|object))return EINVAL;
	// one of each at most, and only events and changes come by kind under a prefix
	if((prefix&(prefix-1))||(object&(object-1)))return EINVAL;
	if(object==IPCBUS_REG_METHOD&&prefix)return EINVAL;
	if(object&&prefix&&prefix!=IPCBUS_REG_PREFIX)return EINVAL;
	*kind=object==IPCBUS_REG_PROPERTY?IPCBUS_KIND_PROPERTY:object==IPCBUS_REG_METHOD?IPCBUS_KIND_METHOD:IPCBUS_KIND_CHANNEL;
	*mode=prefix==IPCBUS_REG_PREFIX?IPCBUS_SUB_PREFIX:
		prefix==IPCBUS_REG_NAMES?IPCBUS_SUB_NAMES:
		prefix==IPCBUS_REG_MONITOR?IPCBUS_SUB_MONITOR:
		prefix==IPCBUS_REG_ACTIVATOR?IPCBUS_SUB_ACTIVATOR:IPCBUS_SUB_NAME;
	return 0;
}

int ipcbus_copy_names(mm_struct*mm,uintn_t upath,uintn_t uname,char*path,char*name){
	int r;
	if(!upath||!uname)return EFAULT;
	if((r=mm_copy_str_from_user(mm,path,upath,IPCBUS_PATH_MAX)))return r;
	if((r=mm_copy_str_from_user(mm,name,uname,IPCBUS_NAME_MAX)))return r;
	return ipcbus_check_names(path,name);
}

// under ipcbus_ns_lock, as the key may change
static uint64_t key_hash(uint8_t kind,const char*key,size_t keylen){
	if(!sip_keyed){
		// the best there is this early: only until the generator is ready
		sip_key[0]=timer_read_tick()^(uint64_t)(uintptr_t)&names;
		sip_key[1]=rotl(timer_read_tick(),29)^UINT64_C(0x9E3779B97F4A7C15);
		sip_keyed=true;
	}
	return ipcbus_siphash(sip_key,key,keylen)^((uint64_t)kind*UINT64_C(0x9E3779B97F4A7C15));
}

// every entry put where the key has it now, ipcbus_ns_lock held: nothing allocated
static void rehash_locked(void){
	list*all=NULL;
	for(size_t i=0;i<names.nbuckets;i++){
		for(list*l=names.buckets[i],*next;l;l=next){
			next=l->next;
			l->next=all;
			all=l;
		}
		names.buckets[i]=NULL;
	}
	names.count=0;
	for(list*l=all,*next;l;l=next){
		ipcbus_entry*e=container_of(l,ipcbus_entry,hnode);
		next=l->next;
		l->prev=l->next=NULL;
		e->hash=key_hash(e->kind,e->key,e->keylen);
		hashmap_add(&names,l,e->hash);
	}
}

// a key from the generator once it is ready, for good
static void key_strengthen(void){
	uint64_t k[2];
	if(__atomic_load_n(&sip_strong,__ATOMIC_ACQUIRE)||!hwrng_random_ready())return;
	if(hwrng_read_random(k,sizeof(k),true))return;
	spinlock_lock(&ipcbus_ns_lock);
	if(!sip_strong){
		sip_key[0]=k[0];
		sip_key[1]=k[1];
		sip_keyed=true;
		rehash_locked();
		__atomic_store_n(&sip_strong,true,__ATOMIC_RELEASE);
	}
	spinlock_unlock(&ipcbus_ns_lock);
}

static ipcbus_entry*find_locked(uint8_t kind,const char*key,size_t keylen,uint64_t hash){
	for(list*l=hashmap_bucket(&names,hash);l;l=list_next(l)){
		ipcbus_entry*e=container_of(l,ipcbus_entry,hnode);
		if(e->hash==hash&&e->kind==kind&&e->keylen==keylen&&!memcmp(e->key,key,keylen))return e;
	}
	return NULL;
}

// move every entry into a bucket array allocated with the lock dropped
static list**grow_locked(list**fresh,size_t count){
	list**old=names.buckets;
	size_t oldcount=names.nbuckets;
	if(!fresh||count<=oldcount)return fresh;
	names.buckets=fresh;
	names.nbuckets=count;
	names.count=0;
	for(size_t i=0;i<oldcount;i++){
		for(list*l=old[i];l;){
			list*next=list_next(l);
			ipcbus_entry*e=container_of(l,ipcbus_entry,hnode);
			/*
			 * Out of its old chain first: put into an empty bucket as it is,
			 * it would bring the rest of that chain along, and the chains
			 * would run into each other, round and round.
			 */
			l->prev=l->next=NULL;
			hashmap_add(&names,&e->hnode,e->hash);
			l=next;
		}
	}
	return old;
}

static size_t make_key(char*key,const char*path,const char*name){
	size_t plen=strlen(path),nlen=strlen(name);
	memcpy(key,path,plen+1);
	memcpy(key+plen+1,name,nlen+1);
	return plen+nlen+2;
}

static ipcbus_entry*entry_new(uint8_t kind,const char*key,size_t keylen,size_t plen,int *result){
	ipcbus_entry*e=zalloc(sizeof(*e)+keylen);
	if(!e){*result=ENOMEM;return NULL;}
	memcpy(e->key,key,keylen);
	e->keylen=keylen;
	e->name=e->key+plen+1;
	e->kind=kind;
	e->lock=(spinlock)spinlock_initiator;
	mutex_init(&e->wlock,"ipcbus-property");
	e->waiting=list_queue_initiator;
	e->appear=wait_queue_initiator("ipcbus-activate");
	e->subs=list_queue_initiator;
	e->below=list_queue_initiator;
	int error=security_blob_alloc(SECURITY_BLOB_IPCBUS_ENTRY,&e->lsm_security);
	if(!error)error=security_ipcbus_entry_alloc(e);
	if(error){security_ipcbus_entry_free(e);security_blob_free(e->lsm_security);free(e);*result=error;return NULL;}
	return e;
}

static void entry_free(ipcbus_entry *entry){
	if(!entry)return;
	security_ipcbus_entry_free(entry);
	security_blob_free(entry->lsm_security);
	free(entry);
}

// the most components a path has, and its nodes with "/"
#define PATH_DEPTH_MAX (IPCBUS_PATH_MAX/2+1)

/*
 * The lengths of path's leading parts that are paths themselves, "/"
 * first and path itself last: the nodes it hangs off, outermost first.
 */
static size_t path_cuts(const char*path,size_t plen,size_t*cut){
	size_t n=0;
	cut[n++]=1;
	for(size_t i=1;i<plen;i++)if(path[i]=='/')cut[n++]=i;
	if(plen>1)cut[n++]=plen;
	return n;
}

static ipcbus_entry*find_dir_locked(const char*path,size_t len){
	char key[IPCBUS_PATH_MAX+2];
	memcpy(key,path,len);
	key[len]=key[len+1]=0;
	return find_locked(IPCBUS_KIND_PATH,key,len+2,key_hash(IPCBUS_KIND_PATH,key,len+2));
}

// x hangs off dir, ipcbus_ns_lock held
static void hang_locked(ipcbus_entry*x,ipcbus_entry*dir){
	x->dir=dir;
	security_ipcbus_entry_parent(x,dir);
	if(!dir)return;
	list_queue_push(&dir->below,&x->inode);
	__atomic_add_fetch(&dir->refs,1,__ATOMIC_RELAXED);
}

int ipcbus_entry_get(uint8_t kind,const char*path,const char*name,bool create,ipcbus_entry**out){
	char key[IPCBUS_PATH_MAX+IPCBUS_NAME_MAX];
	// a node made beforehand for each leading part that had none when looked
	ipcbus_entry*pool[PATH_DEPTH_MAX+1]={0},*e,*fresh=NULL,*up;
	size_t cut[PATH_DEPTH_MAX+1],ncut,plen=strlen(path);
	bool needed[PATH_DEPTH_MAX+1];
	list**buckets=NULL;
	size_t keylen=make_key(key,path,name),want=0;
	uint64_t hash;
	int r=0;
	*out=NULL;
	key_strengthen();
	ncut=path_cuts(path,plen,cut);
	if(kind==IPCBUS_KIND_PATH)ncut--;
	for(;;){
		size_t missing=0;
		bool short_of=false;
		spinlock_lock(&ipcbus_ns_lock);
		hash=key_hash(kind,key,keylen);
		if((e=find_locked(kind,key,keylen,hash))){
			__atomic_add_fetch(&e->refs,1,__ATOMIC_RELAXED);
			spinlock_unlock(&ipcbus_ns_lock);
			break;
		}
		if(!create){
			spinlock_unlock(&ipcbus_ns_lock);
			r=ENOENT;
			break;
		}
		if(names.count>=IPCBUS_ENTRIES_MAX){
			spinlock_unlock(&ipcbus_ns_lock);
			r=ENOSPC;
			break;
		}
		for(size_t i=0;i<ncut;i++)if((needed[i]=!find_dir_locked(path,cut[i]))){
			missing++;
			short_of|=!pool[i];
		}
		if(!names.buckets||names.count+missing+1>names.nbuckets*HASHMAP_LOAD){
			size_t need=names.nbuckets?names.nbuckets*2:64;
			while(names.count+missing+1>need*HASHMAP_LOAD)need*=2;
			if(want<need){
				// allocate with the lock dropped, then look again
				spinlock_unlock(&ipcbus_ns_lock);
				free(buckets);
				if(!(buckets=vzalloc(need*sizeof(list*)))){
					r=ENOMEM;
					break;
				}
				want=need;
				continue;
			}
			// whichever array is no longer in use is freed at the end
			buckets=grow_locked(buckets,want);
		}
		if(!fresh||short_of){
			spinlock_unlock(&ipcbus_ns_lock);
			if(!fresh&&(r=security_ipcbus_name_create(path,name,kind)))break;
			if(!fresh)fresh=entry_new(kind,key,keylen,plen,&r);
			// the nodes of the leading parts that had none, as they will hang
			for(size_t i=0;i<ncut&&!r;i++)if(needed[i]&&!pool[i]){
				char dkey[IPCBUS_PATH_MAX+2];
				memcpy(dkey,path,cut[i]);
				dkey[cut[i]]=dkey[cut[i]+1]=0;
				pool[i]=entry_new(IPCBUS_KIND_PATH,dkey,cut[i]+2,cut[i],&r);
			}
			if(r)break;
			continue;
		}
		// the nodes from "/" down, the missing ones from the pool, then the entry off the last
		up=NULL;
		for(size_t i=0;i<ncut;i++){
			ipcbus_entry*d=find_dir_locked(path,cut[i]);
			if(!d){
				d=pool[i];
				pool[i]=NULL;
				d->hash=key_hash(IPCBUS_KIND_PATH,d->key,d->keylen);
				hashmap_add(&names,&d->hnode,d->hash);
				hang_locked(d,up);
				path_nodes++;
			}
			up=d;
		}
		e=fresh;
		fresh=NULL;
		e->refs=1;
		e->hash=hash;
		hashmap_add(&names,&e->hnode,hash);
		if(kind==IPCBUS_KIND_PATH)path_nodes++;
		else order_add(e);
		hang_locked(e,up);
		spinlock_unlock(&ipcbus_ns_lock);
		break;
	}
	// a table that lost the race, or the one a grow replaced, and nodes not needed after all
	entry_free(fresh);
	vfree(buckets);
	for(size_t i=0;i<ncut;i++)entry_free(pool[i]);
	if(r)return r;
	*out=e;
	return 0;
}

// another reference to an entry already held
ipcbus_entry*ipcbus_entry_ref(ipcbus_entry*e){
	/* The caller already owns a reference, so teardown cannot race this bump.
	 * Keep it lockless: reserve_locked runs with conn->lock held, and taking
	 * ns_lock there would reverse the documented lock order. */
	assert(e&&__atomic_load_n(&e->refs,__ATOMIC_RELAXED));
	__atomic_add_fetch(&e->refs,1,__ATOMIC_RELAXED);
	return e;
}

void ipcbus_entry_put(ipcbus_entry*e){
	ipcbus_entry*gone[PATH_DEPTH_MAX+2];
	size_t n=0;
	if(!e)return;
	spinlock_lock(&ipcbus_ns_lock);
	if(__atomic_sub_fetch(&e->refs,1,__ATOMIC_ACQ_REL)==0){
		// it goes, and every node that held nothing but it on the way up
		for(ipcbus_entry*x=e;;){
			ipcbus_entry*dir=x->dir;
			if(x->kind!=IPCBUS_KIND_PATH)avl_erase(&ordered_names,&x->order);
			hashmap_del(&names,&x->hnode,x->hash);
			if(x->kind==IPCBUS_KIND_PATH)path_nodes--;
			gone[n++]=x;
			if(!dir)break;
			list_queue_remove(&dir->below,&x->inode);
			if(__atomic_sub_fetch(&dir->refs,1,__ATOMIC_ACQ_REL))break;
			x=dir;
		}
	}
	spinlock_unlock(&ipcbus_ns_lock);
	while(n)entry_free(gone[--n]);
}

size_t ipcbus_entry_count(void){
	size_t count;
	spinlock_lock(&ipcbus_ns_lock);
	count=names.count-path_nodes;
	spinlock_unlock(&ipcbus_ns_lock);
	return count;
}

// names at or under prefix, path nodes aside
size_t ipcbus_entry_count_prefix(const char*prefix){
	ipcbus_entry*entry;
	size_t count=0,plen=strlen(prefix);
	spinlock_lock(&ipcbus_ns_lock);
	for(entry=order_after(prefix,"",0);entry&&ipcbus_path_under(entry,prefix,plen);entry=order_next(entry))
		if(entry->kind!=IPCBUS_KIND_PATH)count++;
	spinlock_unlock(&ipcbus_ns_lock);
	return count;
}

int ipcbus_error_check(const void*data,size_t len){
	ipcbus_view root=ipcbus_view_root(data,len,NULL),message;
	size_t namelen=0;
	if(ipcbus_view_type(root)!=IPCBUS_TYPE_MAP)return EINVAL;
	if(!ipcbus_view_string(ipcbus_view_get(root,"error"),&namelen)||!namelen)return EINVAL;
	message=ipcbus_view_get(root,"message");
	if(message.at&&!ipcbus_view_string(message,NULL))return EINVAL;
	return 0;
}

bool ipcbus_path_under(const ipcbus_entry*e,const char*prefix,size_t len){
	size_t plen=(size_t)(e->name-e->key)-1;
	if(len==1)return true;
	return plen>=len&&!memcmp(e->key,prefix,len)&&(plen==len||e->key[len]=='/');
}

// after x in a walk of what hangs off top, x's own first, NULL at the end
static ipcbus_entry*walk_next(ipcbus_entry*x,ipcbus_entry*top,bool deep){
	if(x->kind==IPCBUS_KIND_PATH&&(deep||x==top)&&x->below.head)return container_of(x->below.head,ipcbus_entry,inode);
	for(;x!=top;x=x->dir){
		list*next=list_next(&x->inode);
		if(next)return container_of(next,ipcbus_entry,inode);
	}
	return NULL;
}

size_t ipcbus_entry_collect_visible(const char*prefix,bool deep,ipcbus_entry**out,size_t cap,size_t*total,const ipcbus_kread*read,const perm_cred*cred){
	size_t n=0,all=0;
	ipcbus_entry*top;
	spinlock_lock(&ipcbus_ns_lock);
	// nothing is under a path no node is kept for
	if(names.buckets&&(top=find_dir_locked(prefix,strlen(prefix))))
		for(ipcbus_entry*x=walk_next(top,top,deep);x;x=walk_next(x,top,deep)){
			bool live;
			if(x->kind==IPCBUS_KIND_PATH)continue;
			/*
			 * Only names something is at: a name only subscribed to, as anyone
			 * may make under any path, would else count towards the limit and
			 * have a listing of what is there refused for good.
			 */
			spinlock_lock(&x->lock);
			// a name the caller is not shown would count towards the limit too
			live=(x->ch||x->m||x->prop)&&ipcbus_perm_listed_locked(ipcbus_entry_perm_locked(x),read?read->bus:0,cred);
			spinlock_unlock(&x->lock);
			if(!live||!ipcbus_entry_visible(x,read))continue;
			// no further than a list may go, the lock held for no longer than that walk
			if(all==IPCBUS_LIST_MAX){
				all++;
				break;
			}
			all++;
			if(n<cap){
				__atomic_add_fetch(&x->refs,1,__ATOMIC_RELAXED);
				out[n++]=x;
			}
		}
	spinlock_unlock(&ipcbus_ns_lock);
	*total=all;
	return n;
}

size_t ipcbus_entry_collect(const char*prefix,bool deep,ipcbus_entry**out,size_t cap,size_t*total){
	const ipcbus_kread kernel={.kernel=true};
	return ipcbus_entry_collect_visible(prefix,deep,out,cap,total,&kernel,NULL);
}

bool ipcbus_entry_visible(const ipcbus_entry*entry,const ipcbus_kread*read){
	if(ipcbus_path_under(entry,"/kernel/sensor",sizeof("/kernel/sensor")-1))
		return !sensor_access_check(read);
	return true;
}

size_t ipcbus_entry_page_visible(const char*prefix,const char*path,const char*name,uint8_t kind,ipcbus_entry**out,size_t cap,bool*more,const ipcbus_kread*read,const perm_cred*cred){
	size_t n=0;
	size_t plen=strlen(prefix);
	bool descendants=path&&strcmp(path,prefix);
	char child[IPCBUS_PATH_MAX+1];
	*more=false;
	if(!cap)return 0;
	spinlock_lock(&ipcbus_ns_lock);
	ipcbus_entry*entry=order_after(path?:prefix,name?:"",path?kind:0);
	while(entry){
		if(!ipcbus_path_under(entry,prefix,plen)){
			if(descendants)break;
			memcpy(child,prefix,plen);child[plen]='/';child[plen+1]=0;
			entry=order_after(child,"",0);
			descendants=true;
			continue;
		}
		if(strcmp(entry->key,prefix))descendants=true;
		spinlock_lock(&entry->lock);
		// left out here, or the page's continuation could name it
		bool live=(entry->ch||entry->m||entry->prop)&&
			ipcbus_perm_listed_locked(ipcbus_entry_perm_locked(entry),read->bus,cred);
		spinlock_unlock(&entry->lock);
		if(live&&ipcbus_entry_visible(entry,read)){
			if(n==cap){*more=true;break;}
			out[n++]=entry;
		}
		entry=order_next(entry);
	}
	for(size_t i=0;i<n;i++)__atomic_add_fetch(&out[i]->refs,1,__ATOMIC_RELAXED);
	spinlock_unlock(&ipcbus_ns_lock);
	return n;
}

size_t ipcbus_entry_page(const char*prefix,const char*path,const char*name,uint8_t kind,ipcbus_entry**out,size_t cap,bool*more){
	const ipcbus_kread kernel={.kernel=true};
	return ipcbus_entry_page_visible(prefix,path,name,kind,out,cap,more,&kernel,NULL);
}

int ipcbus_describe(ipcbus_entry*e,ipcbus_pvalue**slot,ipcbus_pvalue*value,ipcbus_charge*charge){
	ipcbus_pvalue*old;
	int r;
	// counted before it is kept, the one it replaces given back after: never both on nobody
	if(charge&&(r=ipcbus_charge_grow(charge,ipcbus_value_weight(value)))){
		ipcbus_pvalue_put(value);
		return r;
	}
	spinlock_lock(&e->lock);
	old=*slot;
	*slot=value;
	spinlock_unlock(&e->lock);
	if(charge)ipcbus_charge_shrink(charge,ipcbus_value_weight(old));
	ipcbus_pvalue_put(old);
	return 0;
}

int ipcbus_call_lookup(const char*path,const char*name,const perm_cred*cred,ipcbus_method**out){
	int prepared=ipcbus_namespace_prepare(path);
	if(prepared){*out=NULL;return prepared;}
	char key[IPCBUS_PATH_MAX+IPCBUS_NAME_MAX];
	size_t keylen=make_key(key,path,name);
	ipcbus_method*m=NULL;
	ipcbus_entry*e;
	int r=ENOENT;
	spinlock_lock(&ipcbus_ns_lock);
	// hashed under the lock, which the key changes under
	if((e=find_locked(IPCBUS_KIND_METHOD,key,keylen,key_hash(IPCBUS_KIND_METHOD,key,keylen)))){
		spinlock_lock(&e->lock);
		if(e->m){
			bool capable=cred&&e->m->required_cap<=NS_CAP_LAST&&
				(cred->caps&(UINT64_C(1)<<e->m->required_cap));
			bool permitted=ipcbus_perm_allows_locked(&e->m->perm,cred,PERM_EXEC);
			r=permitted&&(e->m->required_cap>NS_CAP_LAST||capable)?0:EACCES;
		}
		if(!r&&e->m){
			m=ipcbus_method_get(e->m);
			r=0;
		}
		spinlock_unlock(&e->lock);
	}
	spinlock_unlock(&ipcbus_ns_lock);
	if(!r&&(r=security_ipcbus_method_call(cred,m->entry))){ipcbus_method_put(m);m=NULL;}
	*out=m;
	return r;
}

void ipcbus_sender_current(ipcbus_sender*who,const ipcbus_conn*bus){
	task*t=task_current();
	perm_cred current,bounded;
	*who=(ipcbus_sender){.bus=bus?bus->id:0};
	if(!t)return;
	nsproxy*proxy=task_nsproxy_get(t);
	who->pid=t->pid;
	who->tgid=t->tgid;
	who->sid=t->sid;
	who->ruid=t->uid;
	who->start_ns=t->start_ns;
	who->uid=t->euid;
	who->gid=t->egid;
	who->ngroups=MIN(t->ngroups,(uint32_t)IPCBUS_MAX_GROUPS);
	memcpy(who->groups,t->groups,who->ngroups*sizeof(who->groups[0]));
	who->role=t->aux_role;
	/* Only a service has a unit; any other role is stamped with none. */
	if(t->aux_role==AUX_ROLE_SERVICE)
		strlcpy(who->role_unit,t->aux_role_unit,sizeof(who->role_unit));
	who->cgroup=cgroup_current();
	who->initial_user_namespace=proxy&&proxy->ns[NS_USER]==ns_initial(NS_USER);
	if(who->initial_user_namespace)who->caps=t->cap_effective;
	nsproxy_put(proxy);
	if(!bus||bus->kernel)return;
	/* A sender is never stamped with more than the bus was opened with. */
	perm_cred_current(&current);
	if(!ipcbus_conn_cred_bound((ipcbus_conn*)bus,&current,&bounded))
		ipcbus_cred_invalid(&bounded);
	who->uid=bounded.uid;
	who->gid=bounded.gid;
	who->ngroups=MIN(bounded.ngroups,(uint32_t)IPCBUS_MAX_GROUPS);
	memcpy(who->groups,bounded.groups,who->ngroups*sizeof(who->groups[0]));
	who->ruid=bounded.ruid;
	who->rgid=bounded.rgid;
	who->invalid=bounded.invalid;
	if(who->initial_user_namespace)who->caps=bounded.caps;
	who->permitted=bounded.permitted;
	who->service_grants=bounded.service_grants;
	who->role=bounded.role;
	strlcpy(who->role_unit,bounded.role_unit,sizeof(who->role_unit));
}

void ipcbus_sender_put(ipcbus_sender*who){
	if(!who)return;
	cgroup_put(who->cgroup);
	who->cgroup=NULL;
}

void ipcbus_sender_copy(ipcbus_sender*to,const ipcbus_sender*from){
	*to=*from;
	if(to->cgroup)to->cgroup=cgroup_get(to->cgroup);
}

int ipcbus_src_read(const ipcbus_src*src,size_t off,void*dst,size_t len){
	if(!len)return 0;
	if(off>src->len||len>src->len-off)return EINVAL;
	if(src->kptr){
		memcpy(dst,(const uint8_t*)src->kptr+off,len);
		return 0;
	}
	return mm_copy_from_user(src->mm,dst,src->uaddr+off,len);
}
