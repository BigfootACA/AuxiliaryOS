/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The small memory controller used by cgroup2.  Charges are attached to
 * physical order-zero pages, so a shared page is counted once and remains in
 * the group that first populated it.  Anonymous and file-backed pages share
 * the same hard limit and have separate counters for memory.stat.
 */
#include"cgroup-private.h"
#include<kernel/mm/page.h>
#include<kernel/mm/oom.h>
#include<kernel/mm/swap.h>
#include<kernel/mm/vma.h>
#include<kernel/task/signal.h>
#include<kernel/task/task-api.h>

typedef struct memory_page_charge{
	list node;
	page*page;
	cgroup*cg;
	enum cgroup_memory_kind kind;
	page_memory_reclaim_fn reclaim;
	void*reclaim_data;
	void(*reclaim_get)(void*data);
	void(*reclaim_put)(void*data);
	void(*reclaim_active_put)(void*data);
	uint64_t reclaim_generation;
}memory_page_charge;

#define MEMORY_PAGE_BUCKETS 256U
static list_queue memory_page_charges[MEMORY_PAGE_BUCKETS];
static uint64_t memory_file_reclaim_generation;

size_t cgroup_memory_reclaim_file_cache(cgroup*cg,size_t pages);

static list_queue*page_charge_bucket(page*page){
	uintptr_t key=(uintptr_t)page;
	return &memory_page_charges[(key>>6)&(MEMORY_PAGE_BUCKETS-1U)];
}

static memory_page_charge*page_charge_locked(page*page){
	list*l;
	if(!page)return NULL;
	for(l=page_charge_bucket(page)->head;l;l=l->next){
		memory_page_charge*charge=container_of(l,memory_page_charge,node);
		if(charge->page==page)return charge;
	}
	return NULL;
}

static cgroup*limit_hit_locked(cgroup*cg,size_t bytes){
	for(;cg;cg=cg->parent)
		if(cg->memory_max!=SIZE_MAX&&
			(bytes>cg->memory_max||cg->memory_current>cg->memory_max-bytes))
			return cg;
	return NULL;
}

static cgroup*memory_target_locked(cgroup*cg){
	while(cg!=&cgroup_root&&cg->parent&&!cg->parent->memory_subtree)
		cg=cg->parent;
	return cg;
}

static cgroup*memory_live_target_locked(cgroup*cg){
	for(;cg&&cg!=&cgroup_root;cg=cg->parent){
		cgroup*target;
		if(cg->removed)continue;
		target=memory_target_locked(cg);
		if(target==&cgroup_root)return NULL;
		if(target&&!target->removed)return target;
	}
	return NULL;
}

cgroup*cgroup_memory_store_target(cgroup*origin){
	cgroup*target;
	if(!origin)return NULL;
	spinlock_lock(&cgroup_lock);
	target=memory_live_target_locked(origin);
	if(target)cgroup_get_locked(target);
	spinlock_unlock(&cgroup_lock);
	return target;
}

static cgroup*memory_target(cgroup*cg){
	cgroup*target;
	bool replaced;
	if(!cg)return NULL;
	spinlock_lock(&cgroup_lock);
	target=memory_target_locked(cg);
	replaced=target!=cg;
	/* The root enables controllers for children; root-only tasks need no
	 * per-page record in this small controller. */
	if(target==&cgroup_root)target=NULL;
	if(target&&replaced)cgroup_get_locked(target);
	spinlock_unlock(&cgroup_lock);
	if(replaced)cgroup_put(cg);
	return target;
}

static void event_max_locked(cgroup*cg,bool oom){
	for(;cg;cg=cg->parent){
		cg->memory_events_max++;
		if(oom)cg->memory_events_oom++;
	}
}

static void add_locked(cgroup*cg,size_t bytes,enum cgroup_memory_kind kind){
	for(;cg;cg=cg->parent){
		cg->memory_current+=bytes;
		if(kind==CGROUP_MEMORY_FILE)cg->memory_file+=bytes;
		else cg->memory_anon+=bytes;
		if(cg->memory_current>cg->memory_peak)
			cg->memory_peak=cg->memory_current;
	}
}

static void sub_locked(cgroup*cg,size_t bytes,enum cgroup_memory_kind kind){
	for(;cg;cg=cg->parent){
		cg->memory_current-=MIN(cg->memory_current,bytes);
		if(kind==CGROUP_MEMORY_FILE)
			cg->memory_file-=MIN(cg->memory_file,bytes);
		else cg->memory_anon-=MIN(cg->memory_anon,bytes);
	}
}

static bool reclaim_interrupted(const int*error){
	return error&&*error==EINTR;
}

/*
 * From the address spaces of every task, for a page outlives its task's stay
 * in the group. With error, as control files ask, it waits for whoever else
 * reclaims one. A fault does not: it may hold what that reclaim waits for.
 */
static size_t reclaim_tasks(cgroup*cg,size_t target,uint32_t mode,int*error){
	task*tasks[64];
	size_t n,reclaimed=0;
	uint64_t last=0;
	while(reclaimed<target&&!reclaim_interrupted(error)&&
		(n=task_snapshot_next(tasks,ARRAYLEN(tasks),&last)))
		for(size_t i=0;i<n;i++){
			int missed=0;
			mm_struct*mm=NULL;
			if(reclaimed<target&&!reclaim_interrupted(error))mm=error?
				task_mm_reclaim_begin_wait(tasks[i],&missed):
				task_mm_reclaim_begin(tasks[i]);
			if(mm){
				reclaimed+=mm_reclaim_address_space_cgroup(
					mm,target-reclaimed,mode,cg
				);
				task_mm_reclaim_end(mm);
			}else if(missed==EINTR||(missed==EBUSY&&cgroup_task_in(tasks[i],cg)))
				*error=missed;
			task_put(tasks[i]);
		}
	return reclaimed;
}

/*
 * *error, if given, is set to EBUSY when a task of the group could not be
 * looked at just now, and to EINTR when a signal ended the pass.
 */
static size_t reclaim_group(cgroup*cg,size_t bytes,int*error){
	size_t reclaimed=0;
	size_t target;
	if(!cg||!bytes)return 0;
	if(bytes>SIZE_MAX-(PAGE_SIZE-1U))return 0;
	target=round_up(bytes,PAGE_SIZE)/PAGE_SIZE;
	/* The caller may be the only task holding reclaimable file pages. */
	task*current=task_current();
	if(current&&current->mm)
		reclaimed+=mm_reclaim_address_space_cgroup(
			current->mm,target,MM_RECLAIM_FILE|MM_RECLAIM_SWAP,cg
		);
	if(reclaimed>=target)return reclaimed*PAGE_SIZE;
	reclaimed+=reclaim_tasks(cg,target-reclaimed,MM_RECLAIM_FILE,error);
	if(reclaimed<target)
		reclaimed+=reclaim_tasks(cg,target-reclaimed,MM_RECLAIM_SWAP,error);
	if(reclaimed<target&&!reclaim_interrupted(error))
		reclaimed+=cgroup_memory_reclaim_file_cache(cg,target-reclaimed);
	return reclaimed*PAGE_SIZE;
}

size_t cgroup_memory_reclaim(cgroup*cg,size_t bytes){
	return reclaim_group(cg,bytes,NULL);
}

int cgroup_memory_prepare_for(size_t bytes,cgroup**limit){
	cgroup*cg=memory_target(cgroup_current());
	cgroup*hit,*scope=NULL;
	if(limit)*limit=NULL;
	if(!cg)return 0;
	spinlock_lock(&cgroup_lock);
	hit=limit_hit_locked(cg,bytes);
	if(hit)scope=cgroup_get_locked(hit);
	spinlock_unlock(&cgroup_lock);
	if(scope)reclaim_group(scope,bytes,NULL);
	spinlock_lock(&cgroup_lock);
	hit=limit_hit_locked(cg,bytes);
	if(hit){
		event_max_locked(hit,false);
		if(limit)*limit=cgroup_get_locked(hit);
	}
	spinlock_unlock(&cgroup_lock);
	if(scope)cgroup_put(scope);
	cgroup_put(cg);
	return hit?ENOMEM:0;
}

int cgroup_memory_prepare(size_t bytes){
	cgroup*limit=NULL;
	int r=cgroup_memory_prepare_for(bytes,&limit);
	cgroup_put(limit);
	return r;
}

static int charge_page_to(
	page*page,enum cgroup_memory_kind kind,cgroup*cg,cgroup**limit
){
	memory_page_charge*charge;
	if(limit)*limit=NULL;
	if(!page||kind>CGROUP_MEMORY_FILE)return EINVAL;
	if(!cg)return 0;
	charge=malloc(sizeof(*charge));
	if(!charge){
		cgroup_put(cg);
		return ENOMEM;
	}
	spinlock_lock(&cgroup_lock);
	/* Reclaim is deliberately done by the caller before its allocation lock. */
	/* A target may disappear while this charge is in flight.  Revalidate
	 * every replacement under the installation lock before recording it. */
	for(;;){
		if(!cg||!cg->removed)break;
		cgroup*replacement=memory_target_locked(cg->parent?:&cgroup_root);
		if(replacement==&cgroup_root)replacement=NULL;
		if(replacement)cgroup_get_locked(replacement);
		spinlock_unlock(&cgroup_lock);
		cgroup_put(cg);
		cg=replacement;
		if(!cg){
			free(charge);
			return 0;
		}
		spinlock_lock(&cgroup_lock);
	}
	if(page_charge_locked(page)){
		spinlock_unlock(&cgroup_lock);
		free(charge);
		cgroup_put(cg);
		return EALREADY;
	}
	cgroup*hit=limit_hit_locked(cg,PAGE_SIZE);
	if(hit){
		event_max_locked(hit,false);
		if(limit)*limit=cgroup_get_locked(hit);
		spinlock_unlock(&cgroup_lock);
		free(charge);
		cgroup_put(cg);
		return ENOMEM;
	}
	charge->page=page;
	charge->cg=cg;
	charge->kind=kind;
	charge->reclaim=NULL;
	charge->reclaim_data=NULL;
	charge->reclaim_get=NULL;
	charge->reclaim_put=NULL;
	charge->reclaim_active_put=NULL;
	charge->reclaim_generation=0;
	list_queue_push(page_charge_bucket(page),&charge->node);
	add_locked(cg,PAGE_SIZE,kind);
	spinlock_unlock(&cgroup_lock);
	/* The charge record owns the reference taken by cgroup_current(). */
	return 0;
}

int cgroup_memory_charge_page(page*page,enum cgroup_memory_kind kind){
	cgroup*cg=memory_target(cgroup_current());
	return charge_page_to(page,kind,cg,NULL);
}

int cgroup_memory_charge_page_with_limit(
	page*page,enum cgroup_memory_kind kind,cgroup**limit
){
	cgroup*cg=memory_target(cgroup_current());
	return charge_page_to(page,kind,cg,limit);
}

int cgroup_memory_charge_page_to(
	page*page,enum cgroup_memory_kind kind,cgroup*origin
){
	cgroup*cg=origin?cgroup_get(origin):NULL;
	return charge_page_to(page,kind,cg,NULL);
}

int cgroup_memory_charge_page_to_with_limit(
	page*page,enum cgroup_memory_kind kind,cgroup*origin,cgroup**limit
){
	cgroup*cg=origin?cgroup_get(origin):NULL;
	return charge_page_to(page,kind,cg,limit);
}

struct cgroup_memory_reservation{
	list node;
	cgroup*cg;
	size_t bytes;
};
static list_queue memory_reservations;

int cgroup_memory_reserve(size_t bytes,cgroup_memory_reservation**out){
	cgroup_memory_reservation*reservation;
	cgroup*cg,*hit;
	int r;
	*out=NULL;
	if(!(cg=memory_target(cgroup_current())))return 0;
	/* Reclaim what the group can before refusing. */
	if((r=cgroup_memory_prepare(bytes))!=0||!(reservation=zalloc(sizeof(*reservation)))){
		cgroup_put(cg);
		return r?:ENOMEM;
	}
	reservation->cg=cg,reservation->bytes=bytes;
	spinlock_lock(&cgroup_lock);
	if((hit=limit_hit_locked(cg,bytes))){
		event_max_locked(hit,false);
		spinlock_unlock(&cgroup_lock);
		free(reservation);
		cgroup_put(cg);
		return ENOMEM;
	}
	list_queue_push(&memory_reservations,&reservation->node);
	add_locked(cg,bytes,CGROUP_MEMORY_FILE);
	spinlock_unlock(&cgroup_lock);
	*out=reservation;
	return 0;
}

void cgroup_memory_unreserve(cgroup_memory_reservation*reservation){
	cgroup*cg;
	if(!reservation)return;
	spinlock_lock(&cgroup_lock);
	cg=reservation->cg;
	list_queue_remove(&memory_reservations,&reservation->node);
	sub_locked(cg,reservation->bytes,CGROUP_MEMORY_FILE);
	spinlock_unlock(&cgroup_lock);
	free(reservation);
	cgroup_put(cg);
}

void cgroup_memory_uncharge_page(page*page){
	memory_page_charge*charge;
	cgroup*cg=NULL;
	enum cgroup_memory_kind kind=CGROUP_MEMORY_ANON;
	void(*reclaim_put)(void*)=NULL;
	void*reclaim_data=NULL;
	if(!page)return;
	spinlock_lock(&cgroup_lock);
	charge=page_charge_locked(page);
	if(charge){
		cg=charge->cg;
		kind=charge->kind;
		list_queue_remove(page_charge_bucket(page),&charge->node);
		sub_locked(cg,PAGE_SIZE,kind);
	}
	spinlock_unlock(&cgroup_lock);
	if(charge){
		reclaim_put=charge->reclaim_put;
		reclaim_data=charge->reclaim_data;
		free(charge);
		cgroup_put(cg);
		if(reclaim_put)reclaim_put(reclaim_data);
	}
}

void cgroup_memory_transfer_page(page*from,page*to){
	memory_page_charge*charge;
	if(!from||!to)return;
	spinlock_lock(&cgroup_lock);
	charge=page_charge_locked(from);
	if(charge&&!page_charge_locked(to)){
		list_queue_remove(page_charge_bucket(from),&charge->node);
		charge->page=to;
		list_queue_push(page_charge_bucket(to),&charge->node);
	}
	spinlock_unlock(&cgroup_lock);
}

void cgroup_memory_set_file_reclaim(
	page*page,page_memory_reclaim_fn reclaim,void*data
){
	cgroup_memory_set_file_reclaim_ref(page,reclaim,data,NULL);
}

void cgroup_memory_set_file_reclaim_ref(
	page*page,page_memory_reclaim_fn reclaim,void*data,void(*put)(void*)
){
	cgroup_memory_set_file_reclaim_ref_active(page,reclaim,data,NULL,put,NULL);
}

void cgroup_memory_set_file_reclaim_ref_active(
	page*page,page_memory_reclaim_fn reclaim,void*data,
	void(*get)(void*),void(*put)(void*),void(*active_put)(void*)
){
	memory_page_charge*charge;
	bool installed=false;
	if(!page){
		if(put)put(data);
		return;
	}
	spinlock_lock(&cgroup_lock);
	charge=page_charge_locked(page);
	if(charge&&charge->kind==CGROUP_MEMORY_FILE){
		charge->reclaim=reclaim;
		charge->reclaim_data=data;
		charge->reclaim_get=get;
		charge->reclaim_put=put;
		charge->reclaim_active_put=active_put;
		installed=true;
	}
	spinlock_unlock(&cgroup_lock);
	if(!installed&&put)put(data);
}

void cgroup_memory_clear_file_reclaim_deferred(
	page*page,void(**put)(void*),void**data
){
	memory_page_charge*charge;
	void(*release)(void*)=NULL;
	void*release_data=NULL;
	if(put)*put=NULL;
	if(data)*data=NULL;
	if(!page)return;
	spinlock_lock(&cgroup_lock);
	charge=page_charge_locked(page);
	if(charge&&charge->kind==CGROUP_MEMORY_FILE){
		release=charge->reclaim_put;
		release_data=charge->reclaim_data;
		charge->reclaim=NULL;
		charge->reclaim_data=NULL;
		charge->reclaim_get=NULL;
		charge->reclaim_put=NULL;
		charge->reclaim_active_put=NULL;
	}
	spinlock_unlock(&cgroup_lock);
	if(put)*put=release;
	if(data)*data=release_data;
}

void cgroup_memory_clear_file_reclaim(page*page){
	void(*put)(void*)=NULL;
	void*data=NULL;
	cgroup_memory_clear_file_reclaim_deferred(page,&put,&data);
	if(put)put(data);
}

bool cgroup_memory_drop_file_cache(page*page,bool from_cache){
	memory_page_charge*charge;
	page_memory_reclaim_fn reclaim;
	void(*reclaim_get)(void*)=NULL;
	void(*reclaim_active_put)(void*)=NULL;
	void*reclaim_data=NULL;
	if(!page)return false;
	spinlock_lock(&cgroup_lock);
	charge=page_charge_locked(page);
	if(!charge||charge->kind!=CGROUP_MEMORY_FILE){
		spinlock_unlock(&cgroup_lock);
		return false;
	}
	reclaim=charge->reclaim;
	reclaim_get=charge->reclaim_get;
	reclaim_active_put=charge->reclaim_active_put;
	reclaim_data=charge->reclaim_data;
	if(reclaim&&reclaim_get&&reclaim_active_put)
		reclaim_get(reclaim_data);
	spinlock_unlock(&cgroup_lock);
	if(!reclaim)return false;
	bool dropped=reclaim(page,from_cache);
	if(reclaim_active_put)reclaim_active_put(reclaim_data);
	return dropped;
}

bool cgroup_memory_file_reclaimable(page*page){
	memory_page_charge*charge;
	bool reclaimable=false;
	if(!page)return false;
	spinlock_lock(&cgroup_lock);
	charge=page_charge_locked(page);
	if(charge&&charge->kind==CGROUP_MEMORY_FILE)
		reclaimable=charge->reclaim!=NULL;
	spinlock_unlock(&cgroup_lock);
	return reclaimable;
}

void*cgroup_memory_file_data(page*page){
	memory_page_charge*charge;
	void*data=NULL;
	if(!page)return NULL;
	spinlock_lock(&cgroup_lock);
	charge=page_charge_locked(page);
	if(charge&&charge->kind==CGROUP_MEMORY_FILE)
		data=charge->reclaim_data;
	spinlock_unlock(&cgroup_lock);
	return data;
}

bool cgroup_memory_page_in(page*page,cgroup*root){
	memory_page_charge*charge;
	bool found=false;
	if(!page||!root)return false;
	spinlock_lock(&cgroup_lock);
	charge=page_charge_locked(page);
	if(charge)for(cgroup*cg=charge->cg;cg;cg=cg->parent)
		if(cg==root){found=true;break;}
	spinlock_unlock(&cgroup_lock);
	return found;
}

cgroup*cgroup_memory_page_group(page*page){
	memory_page_charge*charge;
	cgroup*cg=NULL;
	if(!page)return NULL;
	spinlock_lock(&cgroup_lock);
	charge=page_charge_locked(page);
	if(charge)cg=cgroup_get_locked(charge->cg);
	spinlock_unlock(&cgroup_lock);
	return cg;
}

enum cgroup_memory_kind cgroup_memory_page_kind(page*page){
	memory_page_charge*charge;
	enum cgroup_memory_kind kind=CGROUP_MEMORY_ANON;
	if(!page)return kind;
	spinlock_lock(&cgroup_lock);
	charge=page_charge_locked(page);
	if(charge)kind=charge->kind;
	spinlock_unlock(&cgroup_lock);
	return kind;
}

static bool page_in_subtree_locked(cgroup*cg,cgroup*root){
	for(;cg;cg=cg->parent)if(cg==root)return true;
	return false;
}

size_t cgroup_memory_reclaim_file_cache(cgroup*cg,size_t pages){
	size_t reclaimed=0;
	uint64_t generation;
	if(!cg||!pages)return 0;
	spinlock_lock(&cgroup_lock);
	generation=++memory_file_reclaim_generation;
	spinlock_unlock(&cgroup_lock);
	while(reclaimed<pages){
		page*p=NULL;
		bool only=false;
		spinlock_lock(&cgroup_lock);
		for(unsigned bucket=0;bucket<MEMORY_PAGE_BUCKETS&&!p;bucket++)
			for(list*l=memory_page_charges[bucket].head;l;l=l->next){
				memory_page_charge*charge=container_of(l,memory_page_charge,node);
				/* One tried by a later scan too, or two at once hand it to each other for ever. */
				if(charge->kind!=CGROUP_MEMORY_FILE||!charge->reclaim||
					!page_in_subtree_locked(charge->cg,cg)||
					charge->reclaim_generation>=generation)continue;
				charge->reclaim_generation=generation;
				if(page_ref_inc(charge->page)>0){
					p=charge->page;
					if(page_ref_read(p)!=2){
						/* Everyone else let go of it: freeing it takes the lock held here. */
						only=page_ref_dec(p)==0;
						if(!only)p=NULL;
					}
				}
				if(p)break;
			}
		spinlock_unlock(&cgroup_lock);
		if(!p)break;
		if(only){
			free_page(p);
			reclaimed++;
		}else if(cgroup_memory_drop_file_cache(p,true)){
			int refs=page_ref_dec(p);
			if(refs>0&&page_ref_dec(p)==0)free_page(p);
			reclaimed++;
		}else if(page_ref_dec(p)==0){
			free_page(p);
			reclaimed++;
		}
	}
	return reclaimed;
}

void cgroup_memory_offline(cgroup*cg,cgroup*parent){
	unsigned moved=0;
	if(!cg||!parent||cg==parent)return;
	spinlock_lock(&cgroup_lock);
	for(unsigned bucket=0;bucket<MEMORY_PAGE_BUCKETS;bucket++)
		for(list*l=memory_page_charges[bucket].head;l;l=list_next(l)){
			memory_page_charge*charge=container_of(l,memory_page_charge,node);
			if(charge->cg!=cg)continue;
			cgroup*target=memory_live_target_locked(parent);
			sub_locked(cg,PAGE_SIZE,charge->kind);
			if(!target)target=&cgroup_root;
			add_locked(target,PAGE_SIZE,charge->kind);
			if(target!=&cgroup_root)cgroup_get_locked(target);
			charge->cg=target;
			moved++;
		}
	for(list*l=memory_reservations.head;l;l=list_next(l)){
		cgroup_memory_reservation*reservation=container_of(l,cgroup_memory_reservation,node);
		if(reservation->cg!=cg)continue;
		cgroup*target=memory_live_target_locked(parent);
		sub_locked(cg,reservation->bytes,CGROUP_MEMORY_FILE);
		if(!target)target=&cgroup_root;
		add_locked(target,reservation->bytes,CGROUP_MEMORY_FILE);
		if(target!=&cgroup_root)cgroup_get_locked(target);
		reservation->cg=target;
		moved++;
	}
	spinlock_unlock(&cgroup_lock);
	while(moved--)cgroup_put(cg);
}

int cgroup_memory_oom_result(
	cgroup*cg,task*requester,bool*requester_killed,bool*retry
){
	size_t victims;
	if(requester_killed)*requester_killed=false;
	if(retry)*retry=false;
	if(!cg||cg==&cgroup_root){
		(void)oom_handle_allocation(0,MM_ALLOC_OOM);
		if(requester_killed)*requester_killed=true;
		return 1;
	}
	spinlock_lock(&cgroup_lock);
	for(cgroup*walk=cg;walk;walk=walk->parent)walk->memory_events_oom++;
	spinlock_unlock(&cgroup_lock);
	victims=oom_handle_allocation_in(
		cg,requester,0,MM_ALLOC_OOM,requester_killed,retry
	);
	if(victims){
		spinlock_lock(&cgroup_lock);
		for(cgroup*walk=cg;walk;walk=walk->parent)
			walk->memory_events_oom_kill++;
		spinlock_unlock(&cgroup_lock);
	}
	return (int)victims;
}

bool cgroup_memory_oom(cgroup*cg){
	bool requester_killed=false;
	(void)cgroup_memory_oom_result(cg,task_current(),&requester_killed,NULL);
	return requester_killed;
}

static int parse_limit(const char*buffer,size_t size,size_t*out){
	char text[64],*end,*first;
	unsigned long long value,multiplier=1;
	if(!buffer||!out||!size||size>=sizeof(text))return EINVAL;
	memcpy(text,buffer,size);
	text[size]=0;
	while(size&&(text[size-1]==' '||text[size-1]=='\t'||text[size-1]=='\n'))text[--size]=0;
	if(!strcmp(text,"max")){*out=SIZE_MAX;return 0;}
	first=text;
	while(*first==' '||*first=='\t')first++;
	if(*first=='+'||*first=='-')return EINVAL;
	errno=0;
	value=strtoull(text,&end,10);
	if(end==text||errno==ERANGE)return errno==ERANGE?EOVERFLOW:EINVAL;
	if(*end){
		switch(*end++){
			case 'k':case 'K':multiplier=1024ULL;break;
			case 'm':case 'M':multiplier=1024ULL*1024ULL;break;
			case 'g':case 'G':multiplier=1024ULL*1024ULL*1024ULL;break;
			default:return EINVAL;
		}
		if(*end=='b'||*end=='B')end++;
		if(*end)return EINVAL;
	}
	if(value>SIZE_MAX/multiplier)return EOVERFLOW;
	*out=(size_t)(value*multiplier);
	return 0;
}

int cgroup_memory_set_max(cgroup*cg,const char*buffer,size_t size){
	size_t max,excess=0;
	bool over=false,interrupted;
	int r=EINVAL,error=0;
	if(!cg)return r;
	if((r=parse_limit(buffer,size,&max)))return r;
	spinlock_lock(&cgroup_lock);
	if(cg->removed)r=ENOENT;
	else if(cg!=&cgroup_root&&(!cg->parent||!cg->parent->memory_subtree))r=ENODEV;
	else{
		cg->memory_max=max;
		over=cg->memory_current>max;
	}
	spinlock_unlock(&cgroup_lock);
	if(r||!over)return r;
	/*
	 * The limit holds from here on. One writer at a time brings the group
	 * below it, or each would reclaim the same excess again. Raising it
	 * waits for none of them. As on Linux, a signal ends the wait.
	 */
	if(mutex_lock(&cg->memory_max_lock))return 0;
	spinlock_lock(&cgroup_lock);
	if(cg->memory_current>cg->memory_max)excess=cg->memory_current-cg->memory_max;
	spinlock_unlock(&cgroup_lock);
	if(excess)reclaim_group(cg,excess,&error);
	/* A signal ends this too, before it comes to an OOM. */
	interrupted=error==EINTR||signal_pending(task_current());
	/* Never enter OOM for a limit that is no longer installed. */
	spinlock_lock(&cgroup_lock);
	over=!interrupted&&!cg->removed&&cg->memory_current>cg->memory_max;
	if(over)event_max_locked(cg,false);
	spinlock_unlock(&cgroup_lock);
	if(over)cgroup_memory_oom(cg);
	mutex_unlock(&cg->memory_max_lock);
	return 0;
}

/* As many as Linux's MAX_RECLAIM_RETRIES. */
#define MEMORY_RECLAIM_RETRIES 16U

int cgroup_memory_reclaim_write(cgroup*cg,const char*buffer,size_t size){
	size_t bytes,reclaimed=0;
	unsigned retries=MEMORY_RECLAIM_RETRIES;
	int r=parse_limit(buffer,size,&bytes);
	if(r||!bytes||bytes==SIZE_MAX)return r?r:EINVAL;
	spinlock_lock(&cgroup_lock);
	if(cg&&cg!=&cgroup_root&&(!cg->parent||!cg->parent->memory_subtree))
		r=ENODEV;
	spinlock_unlock(&cgroup_lock);
	if(r)return r;
	/*
	 * A pass misses pages another one holds for a moment, so only one that
	 * finds none ends this. A task of the group on a CPU gets a few more.
	 * What is still missing then is EAGAIN, as on Linux.
	 */
	while(reclaimed<bytes){
		bool removed;
		int error=0;
		size_t got;
		if(signal_pending(task_current()))return EINTR;
		spinlock_lock(&cgroup_lock);
		removed=cg->removed;
		spinlock_unlock(&cgroup_lock);
		if(removed)return EAGAIN;
		got=reclaim_group(cg,bytes-reclaimed,&error);
		reclaimed+=got;
		if(got)continue;
		if(error==EINTR||signal_pending(task_current()))return EINTR;
		if(error!=EBUSY||!retries--)return EAGAIN;
		if((r=task_msleep_interruptible(1)))return r;
	}
	return 0;
}

int cgroup_memory_subtree_check_locked(cgroup*cg,bool enable){
	if(enable)return cg==&cgroup_root||(cg->parent&&cg->parent->memory_subtree)?0:ENODEV;
	for(list*l=cg->children.head;l;l=list_next(l)){
		cgroup*child=container_of(l,cgroup,sibling);
		if(child->memory_subtree||child->memory_max!=SIZE_MAX)return EBUSY;
	}
	return 0;
}

int cgroup_memory_text(cgroup*cg,enum cgroup_memory_file kind,char*buffer,size_t size){
	int n;
	size_t current,max,anon,file,peak;
	uint64_t events_max,events_oom,events_kill;
	if(!cg||!buffer||!size)return EINVAL;
	spinlock_lock(&cgroup_lock);
	current=cg->memory_current;
	max=cg->memory_max;
	anon=cg->memory_anon;
	file=cg->memory_file;
	peak=cg->memory_peak;
	events_max=cg->memory_events_max;
	events_oom=cg->memory_events_oom;
	events_kill=cg->memory_events_oom_kill;
	spinlock_unlock(&cgroup_lock);
	switch(kind){
		case CGROUP_MEMORY_CURRENT:n=snprintf(buffer,size,"%"FMT_S"\n",current);break;
		case CGROUP_MEMORY_MAX:
			n=max==SIZE_MAX?snprintf(buffer,size,"max\n"):snprintf(buffer,size,"%"FMT_S"\n",max);
			break;
		case CGROUP_MEMORY_PEAK:n=snprintf(buffer,size,"%"FMT_S"\n",peak);break;
		case CGROUP_MEMORY_STAT:
			n=snprintf(buffer,size,"anon %"FMT_S"\nfile %"FMT_S"\n",anon,file);
			break;
		case CGROUP_MEMORY_EVENTS:
			n=snprintf(buffer,size,"low 0\nhigh 0\nmax %"FMT_U64"\noom %"FMT_U64"\noom_kill %"FMT_U64"\n",events_max,events_oom,events_kill);
			break;
		default:return EINVAL;
	}
	return n<0||((size_t)n>=size)?ENAMETOOLONG:0;
}
