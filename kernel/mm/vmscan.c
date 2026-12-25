/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "vmscan"
#include<defines.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/mm/numa.h>
#include<kernel/task/wait-event.h>
#include"filemap-private.h"
#include"page_alloc/page-allocator-private.h"
#include"vmscan.h"

static void lru_add(struct lruvec*lru,folio*f,enum lru_list which){
	list_queue_push(&lru->lists[which],&f->node);
	f->lru_list=which;
}

static void lru_del(struct lruvec*lru,folio*f){
	list_queue_remove(&lru->lists[f->lru_list],&f->node);
	f->lru_list=LRU_NONE;
}

void folio_add_lru(folio*f){
	struct lruvec*lru=&mm_zones[f->nid].file_lru;
	uintn_t flags=spinlock_lock_irqsave(&lru->lock);
	folio_add_lru_locked(f);
	spinlock_unlock_irqrestore(&lru->lock,flags);
}

void folio_add_lru_locked(folio*f){
	struct lruvec*lru;
	if(!f)return;
	lru=&mm_zones[f->nid].file_lru;
	if(f->lru_list==LRU_NONE)lru_add(lru,f,LRU_INACTIVE_FILE);
}

bool folio_del_lru(folio*f){
	struct lruvec*lru=&mm_zones[f->nid].file_lru;
	uintn_t flags=spinlock_lock_irqsave(&lru->lock);
	bool linked=folio_del_lru_locked(f);
	spinlock_unlock_irqrestore(&lru->lock,flags);
	return linked;
}

bool folio_del_lru_locked(folio*f){
	struct lruvec*lru;
	bool linked;
	if(!f)return false;
	lru=&mm_zones[f->nid].file_lru;
	linked=f->lru_list!=LRU_NONE;
	if(linked)lru_del(lru,f);
	return linked;
}

void folio_mark_accessed(folio*f){
	struct lruvec*lru=&mm_zones[f->nid].file_lru;
	uintn_t flags=spinlock_lock_irqsave(&lru->lock);
	if(f->lru_list==LRU_ACTIVE_FILE||
		(f->lru_list==LRU_INACTIVE_FILE&&
		 (__atomic_fetch_or(&f->folio_flags,1UL<<FOLIO_REFERENCED,__ATOMIC_RELAXED)&(1UL<<FOLIO_REFERENCED)))){
		lru_del(lru,f);
		lru_add(lru,f,LRU_ACTIVE_FILE);
	}
	spinlock_unlock_irqrestore(&lru->lock,flags);
}

#ifdef CONFIG_MM_SELFTEST
static void(*remove_mapping_test_hook)(struct address_space*m);

void vmscan_test_set_remove_hook(void(*hook)(struct address_space*m)){
	__atomic_store_n(&remove_mapping_test_hook,hook,__ATOMIC_RELEASE);
}
#endif

/*
 * f is on the LRU. All other removals take it off first, and nothing frees a mapping
 * that has folios, so m lasts for as long as lru->lock has been held since f was found.
 */
static bool remove_mapping_locked(folio*f,struct filemap_owner_release*release){
	struct address_space*m=f->mapping;
	uintn_t xa_flags;
	bool removed=false;
#ifdef CONFIG_MM_SELFTEST
	void(*hook)(struct address_space*)=__atomic_load_n(&remove_mapping_test_hook,__ATOMIC_ACQUIRE);
	if(hook)hook(m);
#endif
	if(!m||!filemap_folio_reclaimable(f))return false;
	xa_flags=spinlock_lock_irqsave(&m->i_pages.xa_lock);
	/* The index and the scanner own the only pins. Check state after pins. */
	if(page_ref_read(f)==2&&page_user_mapping_count(f)==0&&
		filemap_folio_clean(f)&&
		filemap_remove_folio_locked(m,f,release)){
		folio_del_lru_locked(f);
		removed=true;
	}
	spinlock_unlock_irqrestore(&m->i_pages.xa_lock,xa_flags);
	return removed;
}

static size_t shrink_folio_list(struct lruvec*lru,enum lru_list which,size_t target){
	size_t reclaimed=0,remaining;
	uintn_t flags=spinlock_lock_irqsave(&lru->lock);
	remaining=lru->lists[which].count;
	while(remaining--&&reclaimed<target&&lru->lists[which].head){
		folio*f=container_of(lru->lists[which].head,folio,node);
		lru_del(lru,f);
		lru_add(lru,f,LRU_INACTIVE_FILE);
		if(which==LRU_ACTIVE_FILE)
			__atomic_fetch_and(&f->folio_flags,~(1UL<<FOLIO_REFERENCED),__ATOMIC_RELAXED);
		bool locked=folio_trylock(f),pinned=locked&&folio_try_get(f);
		if(!pinned){
			if(locked)folio_unlock(f);
			spinlock_unlock_irqrestore(&lru->lock,flags);
		}else{
			struct filemap_owner_release release={};
			bool removed=remove_mapping_locked(f,&release);
			spinlock_unlock_irqrestore(&lru->lock,flags);
			folio_unlock(f);
			filemap_owner_release(&release);
			if(removed){
				folio_put(f);
				reclaimed++;
			}
			folio_put(f);
		}
		if(reclaimed==target)return reclaimed;
		flags=spinlock_lock_irqsave(&lru->lock);
	}
	spinlock_unlock_irqrestore(&lru->lock,flags);
	return reclaimed;
}

size_t shrink_node(mm_zone*zone,size_t target,bool background){
	struct lruvec*lru=&zone->file_lru;
	size_t n=shrink_folio_list(lru,LRU_INACTIVE_FILE,target);
	if(n<target)n+=shrink_folio_list(lru,LRU_ACTIVE_FILE,target-n);
	if(n){
		uintn_t flags=spinlock_lock_irqsave(&lru->lock);
		if(background)lru->kswapd_reclaimed+=n;
		else lru->direct_reclaimed+=n;
		spinlock_unlock_irqrestore(&lru->lock,flags);
	}
	return n;
}

static void balance_pgdat(mm_zone*zone){
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&page_lock);
		size_t free=zone->free_pages,high=zone->watermarks.high;
		spinlock_unlock_irqrestore(&page_lock,flags);
		if(free>=high||!shrink_node(zone,high-free,true))return;
		task_yield();
	}
}

static int kswapd(void*arg){
	mm_zone*zone=arg;
	task_current()->memalloc=true;
	for(;;){
		if(wait_event(&zone->kswapd_wait,__atomic_load_n(&zone->kswapd_pending,__ATOMIC_ACQUIRE))){
			task_msleep(1);
			continue;
		}
		__atomic_store_n(&zone->kswapd_pending,false,__ATOMIC_RELEASE);
		balance_pgdat(zone);
	}
	return 0;
}

void wakeup_kswapd(mm_zone*zone){
	if(!__atomic_load_n(&zone->kswapd_ready,__ATOMIC_ACQUIRE))return;
	if(!__atomic_exchange_n(&zone->kswapd_pending,true,__ATOMIC_RELEASE))
		wait_queue_wake_all_context(&zone->kswapd_wait);
}

static void kswapd_init(void){
	for(unsigned nid=0;nid<mm_zone_count;nid++){
		mm_zone*zone=&mm_zones[nid];
		numa_node_t node;
		if(!zone->managed_pages&&numa_node_get(nid,&node))continue;
		char name[24];
		snprintf(name,sizeof(name),"kswapd%u",nid);
		zone->kswapd_wait=wait_queue_initiator("kswapd");
		task*t=task_create_kernel(name,kswapd,zone);
		if(!t||task_start(t)){
			if(t)task_free(t);
			log_warn("cannot start kswapd%u",nid);
			continue;
		}
		__atomic_store_n(&zone->kswapd_ready,true,__ATOMIC_RELEASE);
	}
}

REGISTER_TASK_INIT(kswapd_init);

uint64_t mm_file_lru_stat(enum file_lru_stat stat){
	uint64_t n=0;
	for(unsigned nid=0;nid<mm_zone_count;nid++){
		struct lruvec*lru=&mm_zones[nid].file_lru;
		uintn_t flags=spinlock_lock_irqsave(&lru->lock);
		switch(stat){
			case FILE_LRU_ACTIVE:n+=lru->lists[LRU_ACTIVE_FILE].count;break;
			case FILE_LRU_INACTIVE:n+=lru->lists[LRU_INACTIVE_FILE].count;break;
			case FILE_LRU_DIRECT:n+=lru->direct_reclaimed;break;
			case FILE_LRU_KSWAPD:n+=lru->kswapd_reclaimed;break;
		}
		spinlock_unlock_irqrestore(&lru->lock,flags);
	}
	return n;
}
