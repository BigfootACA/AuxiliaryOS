/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS receive pools
 *
 * Pinned memory: the kernel writes it through its own mapping, from the
 * sender's context, and the receiver maps the same pages read only. A
 * message is copied once, from the sender's buffer to where the receiver
 * reads it. Large pools use order-0 pages, so fragmentation cannot refuse
 * a pool that has enough free memory.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"
#include<kernel/mm/fault.h>
#include<kernel/task/task-api.h>

#define UNIT IPCBUS_ALIGN

#ifdef CONFIG_FULL_SELFTEST
const task*ipcbus_snap_test_fail;
#endif

ipcbus_snap*ipcbus_snap_new(const perm_cred*cred,uint32_t alloc_flags){
	ipcbus_snap*snap;
#ifdef CONFIG_FULL_SELFTEST
	const task*fail=__atomic_load_n(&ipcbus_snap_test_fail,__ATOMIC_RELAXED);
	if(fail&&fail==task_current())return NULL;
#endif
	if(!(snap=mm_slab_alloc_flags(sizeof(*snap),alloc_flags)))return NULL;
	snap->refs=1;
	snap->pid=0;
	snap->start_ns=0;
	snap->cred=*cred;
	return snap;
}

// only the count of a snapshot ever changes
const ipcbus_snap*ipcbus_snap_get(const ipcbus_snap*snap){
	if(snap)__atomic_add_fetch(&((ipcbus_snap*)snap)->refs,1,__ATOMIC_RELAXED);
	return snap;
}

void ipcbus_snap_put(const ipcbus_snap*snap){
	if(!snap||__atomic_sub_fetch(&((ipcbus_snap*)snap)->refs,1,__ATOMIC_ACQ_REL))return;
	free((ipcbus_snap*)snap);
}

int ipcbus_pool_init(ipcbus_pool*pool,uint32_t size){
	uint32_t slots;
	memzero(pool,sizeof(*pool));
	if(!size)size=IPCBUS_POOL_DEFAULT;
	if(size<IPCBUS_POOL_MIN||size>IPCBUS_POOL_MAX||(size&(size-1)))return EINVAL;
	if(size<PAGE_SIZE)size=PAGE_SIZE;
	slots=size/IPCBUS_SLOT_BYTES;
	if(slots<IPCBUS_SLOTS_MIN)slots=IPCBUS_SLOTS_MIN;
	if(slots>IPCBUS_SLOTS_MAX)slots=IPCBUS_SLOTS_MAX;
	pool->units=size/UNIT;
	pool->desc=vzalloc(sizeof(*pool->desc)*slots);
	pool->free_desc=vzalloc(sizeof(*pool->free_desc)*slots);
	pool->map=vzalloc(round_up(pool->units,64)/8);
	if(!pool->desc||!pool->free_desc||!pool->map||
		!(pool->region=mm_pinned_alloc_scattered(size/PAGE_SIZE))){
		ipcbus_pool_fini(pool);
		return ENOMEM;
	}
	pool->base=mm_pinned_data(pool->region);
	pool->size=size;
	pool->ndesc=slots;
	// the lowest index on top, so a quiet pool keeps reusing the same few
	for(uint32_t i=0;i<slots;i++)pool->free_desc[i]=slots-1-i;
	// stale bytes from a previous owner of these pages must not show
	memzero(pool->base,size);
	return 0;
}

void ipcbus_pool_fini(ipcbus_pool*pool){
	for(unsigned i=0;i<IPCBUS_POOL_SHARES;i++){
		ipcbus_share*s,*next;
		for(s=pool->shares[i];s;s=next){next=s->next;free(s);}
		for(s=pool->processes[i];s;s=next){next=s->next;free(s);}
	}
	if(pool->desc){
		for(uint32_t i=0;i<pool->ndesc;i++){
			if(pool->desc[i].secret)explicit_bzero(pool->base+pool->desc[i].off,pool->desc[i].size);
			free(pool->desc[i].files);
			cgroup_put(pool->desc[i].cgroup);
			ipcbus_snap_put(pool->desc[i].snap);
		}
		vfree(pool->desc);
	}
	vfree(pool->free_desc);
	vfree(pool->map);
	// a mapping that is still alive holds its own reference
	if(pool->region)mm_pinned_unref(pool->region);
	memzero(pool,sizeof(*pool));
}

uint32_t ipcbus_msg_size(size_t len,uint16_t nfiles,size_t namelen){
	size_t size=sizeof(struct ipcbus_msg_hdr)+round_up((size_t)nfiles*sizeof(int32_t),8)+round_up(namelen,8)+len;
	if(len>IPCBUS_PAYLOAD_MAX)return 0;
	return (uint32_t)round_up(size,IPCBUS_ALIGN);
}

/*
 * The first run of n free units starting in [from, to); -1 if none. It
 * steps from one change between free and taken to the next, a count of
 * trailing zeros or ones at a time, so its cost is the number of runs it
 * passes, not the number of units.
 */
static int64_t find_run(const ipcbus_pool*pool,uint32_t from,uint32_t to,uint32_t n){
	uint32_t at=from,start=from,run=0;
	while(at<to){
		uint32_t bit=at%64,len;
		uint64_t word=pool->map[at/64]>>bit;
		if(word&1){
			// taken: skip to the next free unit, which starts a new run
			len=~word?(uint32_t)__builtin_ctzll(~word):64-bit;
			at+=MIN(len,64-bit);
			run=0;
			start=at;
			continue;
		}
		// free: as far as the next taken unit, or the end of this word
		len=word?(uint32_t)__builtin_ctzll(word):64-bit;
		len=MIN(len,64-bit);
		if(!run)start=at;
		run+=len;
		at+=len;
		if(run>=n)return start+n<=to?(int64_t)start:-1;
	}
	return -1;
}

static void mark(ipcbus_pool*pool,uint32_t first,uint32_t n,bool taken){
	while(n){
		uint32_t bit=first%64,count=MIN(n,64-bit);
		uint64_t mask=(count==64?UINT64_MAX:((UINT64_C(1)<<count)-1))<<bit;
		if(taken)pool->map[first/64]|=mask;
		else pool->map[first/64]&=~mask;
		first+=count;
		n-=count;
	}
}

ipcbus_desc*ipcbus_pool_alloc_locked(ipcbus_pool*pool,uint32_t size){
	uint32_t n=size/UNIT;
	ipcbus_desc*d;
	int64_t at;
	if(!size||size%UNIT||size>pool->size/2)return NULL;
	if(pool->dused==pool->ndesc||pool->used+size>pool->size)return NULL;
	/*
	 * First fit from the start: while the receiver keeps up, messages
	 * keep landing in the same few cache-warm lines instead of walking
	 * the whole pool.
	 */
	if((at=find_run(pool,0,pool->units,n))<0)return NULL;
	mark(pool,(uint32_t)at,n,true);
	pool->used+=size;
	d=&pool->desc[pool->free_desc[pool->ndesc-1-pool->dused]];
	pool->dused++;
	d->off=(uint32_t)at*UNIT;
	d->size=size;
	// handles carry the generation, 0 is never a valid one
	if(!++d->gen)d->gen=1;
	d->state=IPCBUS_DESC_FILL;
	d->type=0;
	d->secret=false;
	d->cookie=0;
	d->sub=NULL;
	d->sub_ref=NULL;
	d->pending=NULL;
	d->method=NULL;
	d->method_ref=NULL;
	d->entry=NULL;
	d->snap=NULL;
	d->nfiles=0;
	d->share_uid=0;
	d->share_charged = false;
	d->share_pid=0;
	d->cgroup=NULL;
	d->q=(ipcbus_qnode){.kind=IPCBUS_Q_DESC};
	return d;
}

static int share_locked(ipcbus_pool*pool,ipcbus_desc*d,ipcbus_share**table,uint32_t id,unsigned divisor){
	ipcbus_share**head=&table[id%IPCBUS_POOL_SHARES],*slot=*head;
	while(slot&&slot->id!=id)slot=slot->next;
	if(d->size>pool->size/divisor)return ENOBUFS;
	if(slot&&(slot->bytes+d->size>pool->size/divisor||slot->descs+1>pool->ndesc/divisor))return ENOBUFS;
	if(!slot){
		if(!(slot=mm_slab_alloc_flags(sizeof(*slot),0)))return ENOMEM;
		memzero(slot,sizeof(*slot));
		slot->id=id,slot->next=*head,*head=slot;
	}
	slot->bytes+=d->size;
	slot->descs++;
	return 0;
}

int ipcbus_pool_share_locked(ipcbus_pool*pool,ipcbus_desc*d,uint32_t uid){
	int r=share_locked(pool,d,pool->shares,uid,2);
	if(r)return r;
	d->share_uid=uid;
	d->share_charged = true;
	return 0;
}

int ipcbus_pool_process_locked(ipcbus_pool*pool,ipcbus_desc*d,uint32_t pid){
	int r=share_locked(pool,d,pool->processes,pid,4);
	if(r)return r;
	d->share_pid=pid;
	return 0;
}

static void unshare(ipcbus_share**table,uint32_t id,uint32_t size){
	ipcbus_share**at=&table[id%IPCBUS_POOL_SHARES],*s;
	while((s=*at)&&s->id!=id)at=&s->next;
	if(!s)return;
	s->bytes-=size;
	if(!--s->descs){*at=s->next;free(s);}
}

static void unshare_locked(ipcbus_pool*pool,ipcbus_desc*d){
	if (d->share_pid)
		unshare(pool->processes, d->share_pid, d->size);
	if (d->share_charged)
		unshare(pool->shares, d->share_uid, d->size);
	d->share_pid=d->share_uid=0;
	d->share_charged = false;
}

void ipcbus_pool_free_locked(ipcbus_pool*pool,ipcbus_desc*d){
	/* A released slot may have been mapped by another co-holder. */
	explicit_bzero(pool->base+d->off,d->size);
	/* The owner reference is released after the connection lock is dropped. */
	d->entry=NULL;
	unshare_locked(pool,d);
	cgroup_put(d->cgroup);
	d->cgroup=NULL;
	ipcbus_snap_put(d->snap);
	d->snap=NULL;
	d->state=IPCBUS_DESC_FREE;
	d->sub=NULL;
	d->pending=NULL;
	d->method=NULL;
	d->sub_ref=NULL;
	d->method_ref=NULL;
	mark(pool,d->off/UNIT,d->size/UNIT,false);
	pool->used-=d->size;
	pool->dused--;
	pool->free_desc[pool->ndesc-1-pool->dused]=(uint32_t)(d-pool->desc);
}

uint32_t ipcbus_pool_handle(const ipcbus_pool*pool,const ipcbus_desc*d){
	return ((uint32_t)d->gen<<16)|(uint32_t)(d-pool->desc);
}

// only a message the receiver was given can be released by it
ipcbus_desc*ipcbus_pool_find_locked(ipcbus_pool*pool,uint32_t handle){
	uint32_t index=handle&0xFFFFU;
	ipcbus_desc*d;
	if(index>=pool->ndesc)return NULL;
	d=&pool->desc[index];
	if(d->gen!=(uint16_t)(handle>>16)||d->state!=IPCBUS_DESC_HELD)return NULL;
	return d;
}
