/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "mempolicy"
#include"../vma/vma-private.h"
#include<kernel/task/sync.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/mempolicy.h>

typedef struct migration_alias{
	mm_struct*mm;
	vm_area*area;
	uintn_t va;
	mm_invalidation invalidation;
}migration_alias_t;

static mutex migration_lock=mutex_initiator("numa-migration");
static void(*migration_test_hook)(void);
#ifdef CONFIG_MM_SELFTEST
static void(*migration_wait_test_hook)(void);
#endif

#ifdef CONFIG_MM_SELFTEST
static void(*mm_mempolicy_test_hook)(mm_struct*,uintn_t);

void mm_mempolicy_test_set_unlock_hook(void(*hook)(mm_struct*,uintn_t)){
	mm_mempolicy_test_hook=hook;
}

void mm_mempolicy_test_after_unlock(mm_struct*mm,uintn_t address){
	if(mm_mempolicy_test_hook)mm_mempolicy_test_hook(mm,address);
}
#endif

void mm_migration_test_set_hook(void(*hook)(void)){
	migration_test_hook=hook;
}

#ifdef CONFIG_MM_SELFTEST
void mm_migration_test_set_wait_hook(void(*hook)(void)){
	migration_wait_test_hook=hook;
}

int mm_migration_test_lock(void){
	return mutex_lock_uninterruptible(&migration_lock);
}

void mm_migration_test_unlock(void){
	mutex_unlock(&migration_lock);
}
#endif

static bool alias_excluded(const vm_area*a){
	return a->flags&(VM_PINNED|VM_PINNED_CACHE|VM_LOCKED|VM_PFNMAP);
}

static page*alloc_migration_page(int nid){
	nodemask_t one;
	if(nid==NUMA_NO_NODE)
		return alloc_pages_flags(0,MM_ALLOC_RESERVE|MM_ALLOC_MOVABLE);
	nodemask_zero(&one);
	nodemask_set(&one,(unsigned)nid);
	return alloc_pages_policy(
		0,MM_ALLOC_RESERVE|MM_ALLOC_MOVABLE,&one,true
	);
}

/* A migration swaps the page mapped for its copy, or back. */
static memory_map_flags migration_flags(vm_area*a){
	memory_map_flags flags;
	if(has_bit(a->flags,VM_COW))flags=prot_to_ro_flags(a->prot);
	else if(a->backing&&has_bit(a->flags,VM_SHARED))
		flags=direct_file_map_flags(a,a->prot);
	else flags=prot_to_flags(a->prot);
	flags.num|=MEM_FLAG_REPLACE;
	return flags;
}

static void migration_stats(int result){
	numa_topology_t*topology=numa_topology_get();
	int nid=mempolicy_local_node();
	if(!topology||nid<0||(unsigned)nid>=topology->nr_nodes)goto done;
	numa_stats_t*stats=&topology->nodes[nid].stats;
	if(result>0)__atomic_add_fetch(&stats->migrate_succeeded,1,__ATOMIC_RELAXED);
	else if(result<0)__atomic_add_fetch(&stats->migrate_failed,1,__ATOMIC_RELAXED);
	done:
	numa_topology_put(topology);
}

static void migration_attempt(void){
	numa_topology_t*topology=numa_topology_get();
	int nid=mempolicy_local_node();
	if(topology&&nid>=0&&(unsigned)nid<topology->nr_nodes)
		__atomic_add_fetch(
			&topology->nodes[nid].stats.migrate_attempted,1,__ATOMIC_RELAXED
		);
	numa_topology_put(topology);
}

static int collect_aliases(
	mm_struct**mms,size_t count,page*old,migration_alias_t*aliases,
	size_t capacity,size_t*found,file**shmem,bool*has_target,
	mm_struct*target,uintn_t target_va,bool*has_shared
){
	/*
	 * Every page-table update takes the owning mm->lock: faults and
	 * population, unmap/remap/protect, and file-backed invalidation all
	 * run through that lock. The caller holds every snapshot mm->lock,
	 * so this walk and the later verification see a stable set of
	 * aliases. Holes are not aliases; the page reference count is the
	 * backstop for mappings outside mm->areas (cache, pinned or DMA
	 * users), which makes the final expected count mismatch and fails
	 * the move with EBUSY instead of leaving a stale mapping behind.
	 * Pinned, mlocked, device and non-linear mappings are never moved.
	 */
	size_t total=0;
	*shmem=NULL;
	*has_target=false;
	*has_shared=false;
	for(size_t mi=0;mi<count;mi++)for(list*l=list_first(mms[mi]->areas);l;l=list_next(l)){
		uintn_t va;
		container_val(a,l,vm_area,node);
		if(alias_excluded(a))continue;
		for(va=a->start;va<a->end;){
			uint8_t level=0;
			table_desc*d=mmu_lookup_map_in(mms[mi]->root,va,&level);
			if(table_desc_present(d)&&level==MMU_LAST_LEVEL&&phys_to_page(ADDR_FROM_PAGE(d->page))==old){
				if(total==capacity){
					*found=total;
					return E2BIG;
				}
				aliases[total++]=(migration_alias_t){
					.mm=mms[mi],.area=a,.va=va,
				};
				if(has_bit(a->flags,VM_SHARED))*has_shared=true;
				if(mms[mi]==target&&va==target_va)*has_target=true;
				if(a->backing)if(has_bit(a->flags,VM_SHARED)){
					if(!shmem_file_is(a->backing)){
						*found=total;
						return ENOTSUP;
					}
					if(*shmem&&*shmem!=a->backing){
						*found=total;
						return EXDEV;
					}
					*shmem=a->backing;
				}
			}
			va=mm_walk_next(va,d,level,a->end);
		}
	}
	*found=total;
	return 0;
}

static void rollback_aliases(
	migration_alias_t*aliases,size_t count,page*old,page*new
){
	/*
	 * Only permissions and page-table entries change before the commit
	 * point, so putting the old page back in every slot restores the
	 * mappings. The alias list was gathered before the address spaces
	 * were unlocked, so a concurrent unmap may have freed the VMA and
	 * left a different page or a hole here. Revalidate both under the
	 * lock and only undo a slot this migration still owns.
	 */
	for(size_t i=0;i<count;i++){
		migration_alias_t*alias=&aliases[i];
		vm_area*a=find_area_locked(alias->mm,alias->va);
		uint8_t level=0;
		table_desc*d=a?mmu_lookup_map_in(
			alias->mm->root,alias->va,&level
		):NULL;
		if(!a||!table_desc_present(d)||level!=MMU_LAST_LEVEL)continue;
		page*current=phys_to_page(ADDR_FROM_PAGE(d->page));
		if(current!=old&&current!=new)continue;
		mmu_map_virt_to_phy(
			alias->mm->root,alias->va,page_to_phys(old),PAGE_SIZE,
			prot_to_type(a->prot),migration_flags(a)
		);
		arch_flush_tlb_after_map(alias->va);
	}
}

static void end_notifications(migration_alias_t*aliases,size_t count){
	for(size_t i=0;i<count;i++)
		mm_notify_end_locked(&aliases[i].invalidation);
}

static int begin_notifications(
	migration_alias_t*aliases,size_t count,size_t*started
){
	*started=0;
	for(size_t i=0;i<count;i++){
		migration_alias_t*alias=&aliases[i];
		int error=mm_notify_begin_locked(
			alias->mm,&alias->invalidation,alias->va,alias->va+PAGE_SIZE,
			MM_INVALIDATE_MIGRATE
		);
		if(error)return error;
		(*started)++;
	}
	return 0;
}

static int write_protect_aliases(
	migration_alias_t*aliases,size_t count,page*old
){
	for(size_t i=0;i<count;i++){
		uint8_t level=0;
		uintn_t va=aliases[i].va;
		table_desc*d=mmu_lookup_map_in(aliases[i].mm->root,va,&level);
	if(!table_desc_present(d)||level!=MMU_LAST_LEVEL||
			phys_to_page(ADDR_FROM_PAGE(d->page))!=old)return EAGAIN;
		if(mmu_leaf_writable(d)){
			table_desc readonly=*d;
			mmu_leaf_wrprotect(&readonly);
			d->value=readonly.value;
		}
	}
	return 0;
}

static void lock_address_spaces(mm_struct**mms,size_t count){
	for(size_t i=0;i<count;i++)spinlock_lock(&mms[i]->lock);
}

static void unlock_address_spaces(mm_struct**mms,size_t count){
	for(size_t i=count;i;i--)spinlock_unlock(&mms[i-1]->lock);
}

int mm_migrate_user_page_to(
	mm_struct*mm,uintn_t address,int nid,bool allow_shared
){
	mm_struct**mms=NULL;
	migration_alias_t*aliases=NULL;
	page*old=NULL,*new=NULL;
	file*shmem=NULL;
	size_t mm_count=0,alias_count=0,capacity=0,expected=0;
	size_t expected_aliases=0;
	uintn_t va=round_down(address,PAGE_SIZE),owner_va=0;
	mm_struct*owner=NULL;
	int refs=0,object_pages=0,error=0;
	size_t notifications=0;
	bool target=false,shared=false,locked=false,protected=false,flush=false;
	bool migrating=false;
	if(!mm||!mm->root)RET(EINVAL);
#ifdef CONFIG_MM_SELFTEST
	if(migration_wait_test_hook)migration_wait_test_hook();
#endif
	if(mutex_lock(&migration_lock))RET(EINTR);
	spinlock_lock(&mm->lock);
	vm_area*a=find_area_locked(mm,va);
	uint8_t level=0;
	table_desc*d=a?mmu_lookup_map_in(mm->root,va,&level):NULL;
	if(!a||!table_desc_present(d)||level!=MMU_LAST_LEVEL||
		!(old=phys_to_page(ADDR_FROM_PAGE(d->page)))||page_ref_inc(old)<=0)
		error=ENOENT;
	spinlock_unlock(&mm->lock);
	if(error)goto done;
	migration_attempt();
	if((error=mm_snapshot_refs(&mms,&mm_count)))goto done;
	refs=page_ref_read(old);
	if(refs<2){error=EBUSY;goto done;}
	capacity=(size_t)refs;
	if(capacity>SIZE_MAX/sizeof(*aliases)){error=EOVERFLOW;goto done;}
	if(!(aliases=malloc(capacity*sizeof(*aliases)))){error=ENOMEM;goto done;}
	if(!(new=alloc_migration_page(nid))){error=ENOMEM;goto done;}
	lock_address_spaces(mms,mm_count);
	locked=true;
	error=collect_aliases(
		mms,mm_count,old,aliases,capacity,&alias_count,&shmem,&target,mm,va,
		&shared
	);
	if(error)goto migrate_done;
	if(!target||!alias_count||(!allow_shared&&shared)){
		error=EBUSY;
		goto migrate_done;
	}
	if(shmem){
		if(shmem_file_uncached(shmem)){error=ENOTSUP;goto migrate_done;}
		if((object_pages=shmem_file_page_count(shmem,old))<0){
			error=-object_pages;
			goto migrate_done;
		}
		if(object_pages>1){error=EIO;goto migrate_done;}
	}
	expected=alias_count+(size_t)object_pages;
	expected_aliases=alias_count;
	if(page_ref_read(old)!=refs||(size_t)refs!=expected+1U){
		error=EBUSY;
		goto migrate_done;
	}
	if((error=begin_notifications(aliases,alias_count,&notifications)))
		goto migrate_done;
	old->flags|=PAGE_FLAG_MIGRATING;
	migrating=true;
	protected=true;
	if((error=write_protect_aliases(aliases,alias_count,old)))
		goto migrate_done;
	end_notifications(aliases,notifications);
	notifications=0;
	unlock_address_spaces(mms,mm_count);
	locked=false;
	/* No address-space spinlock is held while waiting for remote TLBs. */
	if(migration_test_hook)migration_test_hook();
	arch_flush_tlb_all();
	flush=false;

	lock_address_spaces(mms,mm_count);
	locked=true;
	size_t verify_count=0;
	file*verify_shmem=NULL;
	bool verify_target=false,verify_shared=false;
	error=collect_aliases(
		mms,mm_count,old,aliases,capacity,&verify_count,&verify_shmem,
		&verify_target,mm,va,&verify_shared
	);
	if(error){
		alias_count=MAX(alias_count,verify_count);
		goto migrate_done;
	}
	alias_count=verify_count;
	if(verify_count!=expected_aliases||verify_shmem!=shmem||
		verify_target!=target||verify_shared!=shared||
		page_ref_read(old)!=refs||(size_t)refs!=expected+1U){
		error=EBUSY;
		goto migrate_done;
	}
	if((error=begin_notifications(aliases,alias_count,&notifications)))
		goto migrate_done;
	if((error=write_protect_aliases(aliases,alias_count,old)))
		goto migrate_done;
	memcpy(page_to_virt(new),page_to_virt(old),PAGE_SIZE);
	new->flags |= old->flags & PAGE_FLAG_PRIVATE_FILE_DIRTY;
	for(size_t i=0;i<alias_count;i++){
		migration_alias_t*alias=&aliases[i];
		if(has_bit(alias->area->prot,VM_EXEC))
			cache_inv_ins(page_to_virt(new),PAGE_SIZE);
		error=mmu_map_virt_to_phy(
			alias->mm->root,alias->va,page_to_phys(new),PAGE_SIZE,
			prot_to_type(alias->area->prot),migration_flags(alias->area)
		);
		if(error)break;
	}
	if(error)goto migrate_done;
	if(shmem&&object_pages&&!shmem_file_exchange_page(shmem,old,new)){
		error=EAGAIN;
		goto migrate_done;
	}
	for(size_t i=1;i<expected;i++)page_ref_inc(new);
	if(alias_count==1&&!object_pages&&page_owner_peek(old,&owner,&owner_va)&&
		owner==mm&&owner_va==va)page_owner_set(new,owner,owner_va);
	else page_owner_set(new,NULL,0);
	page_owner_set(old,NULL,0);
	cgroup_memory_transfer_page(old,new);
	for(size_t i=0;i<expected;i++)page_ref_dec(old);
	migration_stats(1);
	flush=true;
	migrate_done:
	if(error&&protected)rollback_aliases(aliases,alias_count,old,new);
	if(migrating)old->flags&=~PAGE_FLAG_MIGRATING;
	end_notifications(aliases,notifications);
	if(locked)unlock_address_spaces(mms,mm_count);
	if(error&&protected)flush=true;
	if(flush)arch_flush_tlb_all();
	done:
	if(error)migration_stats(-1);
	if(new&&error)free_page(new);
	/* Drop the guard taken before the mm locks. */
	if(old&&page_ref_dec(old)==0)free_page(old);
	free(aliases);
	if(mms)for(size_t i=0;i<mm_count;i++)mm_unref(mms[i]);
	free(mms);
	mutex_unlock(&migration_lock);
	return error;
}

void mm_migration_wait(void){
	if(mutex_lock_uninterruptible(&migration_lock))return;
	mutex_unlock(&migration_lock);
}

int mm_migrate_user_page(mm_struct*mm,uintn_t addr){
	int error=mm_migrate_user_page_to(mm,addr,NUMA_NO_NODE,false);
	return error==EBUSY||error==ENOENT?EAGAIN:error;
}

static int page_desc_nid_locked(table_desc*d,uint8_t level,unsigned*nid){
	page*p;
	uintn_t phys;
	if(!table_desc_present(d)||level!=MMU_LAST_LEVEL)RET(ENOENT);
	phys=ADDR_FROM_PAGE(d->page);
	if((p=phys_to_page(phys))){
		*nid=p->nid;
		return 0;
	}
	RET(ENOENT);
}

int mm_page_nid(mm_struct*mm,uintn_t address,unsigned*nid,bool populate){
	bool retry=populate;
	if(!mm||!nid)RET(EINVAL);
	for(;;){
		uint8_t level=0;
		table_desc*d;
		bool leaf=false;
		int error=ENOENT;
		spinlock_lock(&mm->lock);
		if(!find_area_locked(mm,address)){
			spinlock_unlock(&mm->lock);
			RET(ENOENT);
		}
		d=mmu_lookup_map_in(mm->root,round_down(address,PAGE_SIZE),&level);
		if(table_desc_present(d)&&level==MMU_LAST_LEVEL){
			leaf=true;
			error=page_desc_nid_locked(d,level,nid);
		}
		spinlock_unlock(&mm->lock);
#ifdef CONFIG_MM_SELFTEST
		mm_mempolicy_test_after_unlock(mm,address);
#endif
		if(leaf)return error;
		if(!retry)RET(ENOENT);
		retry=false;
		if((error=mm_populate_user(mm,address)))RET(error);
	}
}

int mm_next_mapped_page(mm_struct*mm,uintn_t cursor,uintn_t*address,int*nid){
	if(!mm||!address||!nid)RET(EINVAL);
	spinlock_lock(&mm->lock);
	for(list*l=list_first(mm->areas);l;l=list_next(l)){
		uintn_t va;
		container_val(a,l,vm_area,node);
		if(a->end<=cursor)continue;
		va=MAX(cursor,round_up(a->start,PAGE_SIZE));
		while(va<a->end){
			uint8_t level=0;
			table_desc*d=mmu_lookup_map_in(mm->root,va,&level);
			if(table_desc_present(d)&&level==MMU_LAST_LEVEL){
				page*p=phys_to_page(ADDR_FROM_PAGE(d->page));
				if(p){
					*address=va;
					*nid=p->nid;
					spinlock_unlock(&mm->lock);
					return 0;
				}
			}
			va=mm_walk_next(va,d,level,a->end);
		}
	}
	spinlock_unlock(&mm->lock);
	RET(ENOENT);
}

int mm_next_mapped_page_stats(mm_struct*mm,uintn_t cursor,uintn_t end,
	uintn_t*address,int*nid,uint32_t*flags,uint32_t*mapcount){
	uintn_t va;
	uint8_t level;
	if(!mm||!address||!nid||!flags||!mapcount||cursor>=end)RET(EINVAL);
	spinlock_lock(&mm->lock);
	va=round_up(cursor,PAGE_SIZE);
	while(va<end){
		level=0;
		table_desc*d=mmu_lookup_map_in(mm->root,va,&level);
		if(d&&d->valid&&level==MMU_LAST_LEVEL){
			page*p=phys_to_page(ADDR_FROM_PAGE(d->page));
			if(p){
				*address=va;
				*nid=p->nid;
				*flags=p->flags;
				*mapcount=MAX((uint32_t)1,(uint32_t)page_ref_read(p));
				spinlock_unlock(&mm->lock);
				return 0;
			}
		}
		va=mm_walk_next(va,d,level,end);
	}
	spinlock_unlock(&mm->lock);
	RET(ENOENT);
}

int mm_mapped_page_stats(mm_struct*mm,uintn_t address,
	uint32_t*flags,uint32_t*mapcount){
	uint8_t level=0;
	table_desc*d;
	page*p;
	if(!mm||!flags||!mapcount)RET(EINVAL);
	spinlock_lock(&mm->lock);
	d=mmu_lookup_map_in(mm->root,round_down(address,PAGE_SIZE),&level);
	if(!d||!d->valid||level!=MMU_LAST_LEVEL||
		!(p=phys_to_page(ADDR_FROM_PAGE(d->page)))){
		spinlock_unlock(&mm->lock);
		RET(ENOENT);
	}
	*flags=p->flags;
	/* The mapping counter is not maintained by every legacy map path yet;
	 * the physical reference count still records shared user mappings. */
	*mapcount=MAX((uint32_t)1,(uint32_t)page_ref_read(p));
	spinlock_unlock(&mm->lock);
	return 0;
}
