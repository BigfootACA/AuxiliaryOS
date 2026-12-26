#define TAG "vma"
#include"vma-private.h"
#include<kernel/security/security.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/mempolicy.h>
#include<kernel/mm/oom.h>
#include<kernel/task/exec.h>
#include<kernel/core/cmdline.h>

#ifdef CONFIG_MM_SELFTEST
static completion*clone_mapping_entered;
static completion*clone_mapping_release;
void mm_clone_test_set_mapping_hooks(completion*entered,completion*release){
	clone_mapping_entered=entered;
	clone_mapping_release=release;
}
#ifdef CONFIG_MM_SELFTEST
static completion*user_access_unlocked;
static completion*user_access_resume;
static completion*user_page_map_entered;
static completion*user_page_map_resume;
static completion*nofault_map_entered;
static completion*nofault_map_resume;
static bool *nofault_lock_probe;
void mm_user_access_test_set_hooks(completion*unlocked,completion*resume){
	user_access_unlocked=unlocked;
	user_access_resume=resume;
}
void mm_user_page_test_set_map_hooks(completion*entered,completion*resume){
	user_page_map_entered=entered;
	user_page_map_resume=resume;
}
void mm_nofault_test_set_map_hooks(completion*entered,completion*resume){
	nofault_map_entered=entered;
	nofault_map_resume=resume;
}
void mm_nofault_test_set_lock_probe(bool*held){
	nofault_lock_probe=held;
}
#endif
#endif

/* Lock every file mapping before taking the source mm lock. */
static int clone_mapping_locks(mm_struct*src,file***owners_out,
	size_t*count_out){
#ifdef CONFIG_MM_SELFTEST
	bool hook_fired=false;
#endif
	for(;;){
		file**owners=NULL;
		size_t capacity=0,used=0;
		uint64_t generation;
		spinlock_lock(&src->lock);
		generation=src->map_generation;
		for(list*l=list_first(src->areas);l;l=list_next(l)){
			vm_area*a=container_of(l,vm_area,node);
			if(a->backing&&a->backing->f_mapping)capacity++;
		}
		spinlock_unlock(&src->lock);
		if(capacity&&(owners=malloc(capacity*sizeof(*owners)))==NULL)return ENOMEM;
		spinlock_lock(&src->lock);
		if(src->map_generation!=generation){
			spinlock_unlock(&src->lock);
			free(owners);
			continue;
		}
		bool overflow=false;
		for(list*l=list_first(src->areas);l;l=list_next(l)){
			vm_area*a=container_of(l,vm_area,node);
			if(!a->backing||!a->backing->f_mapping)continue;
			if(used==capacity){overflow=true;break;}
			owners[used++]=file_ref(a->backing);
		}
		spinlock_unlock(&src->lock);
		if(overflow){
			for(size_t i=0;i<used;i++)file_unref(owners[i]);
			free(owners);
			continue;
		}
		for(size_t i=1;i<used;i++){
			file*owner=owners[i];
			uintptr_t mapping=(uintptr_t)owner->f_mapping;
			size_t j=i;
			while(j&&(uintptr_t)owners[j-1]->f_mapping>mapping){
				owners[j]=owners[j-1];
				j--;
			}
			owners[j]=owner;
		}
		size_t unique=0;
		for(size_t i=0;i<used;i++){
			if(unique&&owners[i]->f_mapping==owners[unique-1]->f_mapping){
				file_unref(owners[i]);
				continue;
			}
			owners[unique++]=owners[i];
		}
		used=unique;
		for(size_t i=0;i<used;i++){
			int error=down_read(&owners[i]->f_mapping->invalidate_lock);
			if(error){
				for(size_t j=0;j<i;j++){
					up_read(&owners[j]->f_mapping->invalidate_lock);
					file_unref(owners[j]);
				}
				for(size_t j=i;j<used;j++)file_unref(owners[j]);
				free(owners);
				return error;
			}
		}
		spinlock_lock(&src->lock);
		if(src->map_generation==generation){
			spinlock_unlock(&src->lock);
		}else{
			spinlock_unlock(&src->lock);
			for(size_t i=0;i<used;i++){
				up_read(&owners[i]->f_mapping->invalidate_lock);
				file_unref(owners[i]);
			}
			free(owners);
			continue;
		}
#ifdef CONFIG_MM_SELFTEST
		if(!hook_fired&&clone_mapping_entered){
			hook_fired=true;
			complete(clone_mapping_entered);
			if(clone_mapping_release)
				(void)wait_for_completion_uninterruptible(clone_mapping_release);
		}
#endif
		spinlock_lock(&src->lock);
		if(src->map_generation==generation){
			*owners_out=owners;
			*count_out=used;
			return 0;
		}
		spinlock_unlock(&src->lock);
		for(size_t i=0;i<used;i++){
			up_read(&owners[i]->f_mapping->invalidate_lock);
			file_unref(owners[i]);
		}
		free(owners);
	}
}

static void clone_mapping_unlocks(file**owners,size_t count){
	if(!owners)return;
	for(size_t i=0;i<count;i++){
		up_read(&owners[i]->f_mapping->invalidate_lock);
		file_unref(owners[i]);
	}
	free(owners);
}

static bool area_has_permissions(vm_area *a, uint32_t permissions)
{
	uint32_t required = permissions;

	if (permissions & VM_READ) {
		required &= ~VM_READ;
		if (!(a->prot & (VM_READ | VM_WRITE)) &&
		    !(mm_arch_exec_implies_read() && has_bit(a->prot, VM_EXEC)))
			return false;
	}
	return (a->prot & required) == required;
}

#define FILE_FAULT_READ_ATTEMPTS 4
#define FAULT_RECLAIM_PAGES 32
#define FAULT_RECLAIM_ATTEMPTS 2
static bool fault_remap_test;
static task*fault_oom_test_task;
#ifdef CONFIG_MM_SELFTEST
static bool mm_populate_test_preflight_fail;
REGISTER_CMDLINE(mm_populate_test_preflight_fail){
	.key="mm_populate_test_preflight_fail",
	.type=cmd_cb_bool,
	.target.boolean=&mm_populate_test_preflight_fail,
	.val_len=sizeof(mm_populate_test_preflight_fail),
};
static bool mm_populate_test_page_present(mm_struct*mm,uintn_t va){
	table_desc*d;
	uint8_t level;
	d=mmu_lookup_map_in(mm->root,round_down(va,PAGE_SIZE),&level);
	return table_desc_present(d)&&level==MMU_LAST_LEVEL&&mmu_leaf_user(d);
}
#endif

static int fault_memory_oom(
	mm_struct*mm,uintn_t addr,cgroup*prepared_limit,
	bool*requester_killed,bool*retry_out
){
	cgroup*cg=prepared_limit;
	int victims;
	bool retry=false;
	if(retry_out)*retry_out=false;
	if(!cg)cg=mm?mm_swap_origin(mm,round_down(addr,PAGE_SIZE)):NULL;
	if(!cg)cg=cgroup_current();
	if(cg){
		victims=cgroup_memory_oom_result(
			cg,task_current(),requester_killed,&retry
		);
		cgroup_put(cg);
		if(retry_out)*retry_out=retry;
		return victims;
	}
	(void)oom_handle_allocation(0,MM_ALLOC_OOM);
	if(requester_killed)*requester_killed=true;
	if(retry_out)*retry_out=false;
	return 1;
}

void mm_user_fault_test_force_retries(bool enable){
	fault_remap_test=enable;
}

void mm_user_fault_test_force_oom(bool enable){
	task*current=task_current();
	fault_oom_test_task=enable?current:NULL;
}

typedef struct file_fault_read{
	file*backing;
	uintn_t start;
	uintn_t end;
	uintn_t offset;
	uint32_t prot;
	uint32_t flags;
	page*page;
	size_t got;
	bool prepared;
	cgroup*oom_cgroup;
}file_fault_read;

/*
 * Back one page of a region with real memory. Anonymous pages start as
 * zeroes; a private file backed page is filled from the file, and the tail
 * past the end of the file is zeroed.
 */
static int populate_page_storage_locked(mm_struct*mm,vm_area*a,uintn_t addr,file_fault_read*read){
	int r;
	page*p;
	cgroup*origin=NULL;
	cgroup**limit=read?&read->oom_cgroup:NULL;
	uintn_t va;
	void*dst;
	bool swapped;
	if(unlikely(!mm||!a))RET(EINVAL);
	va=round_down(addr,PAGE_SIZE);
	if(unlikely(va<a->start||va>=a->end))RET(EINVAL);
	if((a->flags&VM_PINNED_CACHE)&&!a->prot)return EFAULT;
	if(has_bit(a->flags,VM_PINNED)){
		if(!a->pinned)return EFAULT;
		r=mmu_map_virt_to_phy(
			mm->root,va,mm_pinned_phys_at(a->pinned,a->offset+va-a->start),
			PAGE_SIZE,prot_to_type(a->prot),prot_to_flags(a->prot)
		);
		if(!r)mm_mapped_pages_add_area(mm,a,1);
		return r;
	}
	swapped=mm_swap_contains(mm,va);
	if(!swapped&&a->backing&&has_bit(a->flags,VM_SHARED)){
		r=populate_shared_file_page_locked(mm,a,va);
		if(!r)return 0;
		if(r!=ENOTSUP&&r!=ENOSYS)return r;
	}
	if(read&&read->prepared&&!swapped){
		p=read->page;
		dst=page_to_virt(p);
	}else{
		if(read&&read->prepared){
			free_page(read->page);
			read->page=NULL;
		}
		/* A file page without its prepared read would be published empty. */
		if(unlikely(!swapped&&a->backing))RET(EFAULT);
		/* Stays armed: a retry after reclaim has to fail too, to reach the OOM handler. */
		if(unlikely(fault_oom_test_task&&fault_oom_test_task==task_current()))
			RET(ENOMEM);
		if(unlikely(!(p=mempolicy_alloc_page(
			a->mempolicy, (va - a->start) / PAGE_SIZE, true,
			MM_ALLOC_MOVABLE | MM_ALLOC_RECLAIM
		))))return ENOMEM;
		enum cgroup_memory_kind kind=a->backing?
			CGROUP_MEMORY_FILE:CGROUP_MEMORY_ANON;
		if(swapped)origin=mm_swap_origin_kind(mm,va,&kind);
		r=origin?cgroup_memory_charge_page_to_with_limit(
			p,kind,origin,limit
		):cgroup_memory_charge_page_with_limit(
			p,kind,limit
		);
		cgroup_put(origin);
		if(unlikely(r!=0)){
			free_page(p);
			return r;
		}
		dst=page_to_virt(p);
		if(swapped){
			if(unlikely((r=mm_swap_read(mm,va,dst))!=0)){
				free_page(p);
				RET(r);
			}
		}else memzero(dst,PAGE_SIZE);
	}
	/*
	 * File/anon pages are filled through the D-cache. Before user mode can
	 * fetch instructions from an executable mapping, clean to PoU and drop
	 * any stale I-cache lines for this physical page (common under KVM).
	 * That has to be done before the mapping is published: another thread
	 * of the process finds it there without faulting, and would fetch
	 * whatever the I-cache still held.
	 */
	if(has_bit(a->prot,VM_EXEC))cache_inv_ins(dst,PAGE_SIZE);
	/*
	 * No TLB holds an entry that was invalid, and the table writer orders
	 * the new one, so only replacing a live one needs a flush. mm->lock is
	 * held, and whoever cleared an entry under it flushed before letting go.
	 */
	uint8_t level;
	bool live=mmu_lookup_map_in(mm->root,va,&level)!=NULL;
	r=mmu_map_virt_to_phy(
		mm->root,va,page_to_phys(p),PAGE_SIZE,
		prot_to_type(a->prot),prot_to_flags(a->prot)
	);
	if(unlikely(r!=0))goto free;
	if(live)arch_flush_tlb_after_map(va);
	page_owner_set(p,mm,va);
	if (a->backing && has_bit(a->flags, VM_PRIVATE) &&
	    has_bit(a->prot, VM_WRITE))
		p->flags |= PAGE_FLAG_PRIVATE_FILE_DIRTY;
	if(read&&read->prepared)read->page=NULL;
	mm_mapped_pages_add_page(mm,a,p);
	if(swapped&&mm_swap_discard(mm,va)&&mm->swapped_pages>0)
		mm->swapped_pages--;
	return 0;
free:
	free_page(p);
	if(read&&read->prepared)read->page=NULL;
	return r;
}

static int file_fault_read_prepare(file*backing,vm_area*a,uintn_t addr,file_fault_read*read){
	uintn_t va=round_down(addr,PAGE_SIZE);
	file_flag access=FILE_READ;
	int r;
	if(unlikely(!backing||!a||va<a->start||va>=a->end))return EINVAL;
	if(has_bit(a->prot,VM_WRITE)&&has_bit(a->flags,VM_SHARED))access|=FILE_WRITE;
	if(has_bit(a->prot,VM_EXEC))access|=FILE_EXEC;
	/*
	 * Recheck the mount edge on every fault that materializes a file page.
	 * Existing PTEs are invalidated by remount, but private and special-file
	 * reads must still observe the policy at the fault that creates them.
	 */
	if((r=file_mapping_policy(backing,access))!=0)return r;
	if(unlikely(!(read->page=mempolicy_alloc_page(
		a->mempolicy,(va-a->start)/PAGE_SIZE,true,MM_ALLOC_MOVABLE
	))))return ENOMEM;
	r=cgroup_memory_charge_page_with_limit(
		read->page,CGROUP_MEMORY_FILE,&read->oom_cgroup
	);
	if(unlikely(r!=0)){
		free_page(read->page);
		read->page=NULL;
		return r;
	}
	memzero(page_to_virt(read->page),PAGE_SIZE);
	read->backing=file_ref(backing);
	read->start=a->start;
	read->end=a->end;
	read->offset=(uintn_t)(a->offset+(off_t)(va-a->start));
	read->prot=a->prot;
	read->flags=a->flags;
	read->prepared=true;
	return 0;
}

static int file_fault_read_do(file_fault_read*read){
	int r;
	size_t got=0;
	if(unlikely(!read||!read->backing||!read->page))return EINVAL;
	/*
	* A file's last page legitimately may be short. Read at an explicit
	* offset and leave the handle's position alone: the region shares its
	* backing handle with the descriptor the process mapped it through,
	* and dragging that position around on every fault would be visible.
	*/
	might_sleep();
	if((r=file_read_at(read->backing,(off_t)read->offset,
		page_to_virt(read->page),PAGE_SIZE,&got))!=0)
		return r;
	if(got>PAGE_SIZE)return EIO;
	if(got<PAGE_SIZE)memzero(page_to_virt(read->page)+got,PAGE_SIZE-got);
	read->got=got;
	return 0;
}

static void file_fault_read_put(file_fault_read*read){
	if(read&&read->backing)file_unref(read->backing);
	if(read&&read->page)free_page(read->page);
	if(read)cgroup_put(read->oom_cgroup);
	if(read)memzero(read,sizeof(*read));
}

static bool file_fault_read_match(file_fault_read*read,vm_area*a,uintn_t addr){
	uintn_t va=round_down(addr,PAGE_SIZE);
	return read&&read->prepared&&read->start==a->start&&read->end==a->end&&
		read->backing==a->backing&&read->prot==a->prot&&
		read->flags==a->flags&&
		read->offset==(uintn_t)(a->offset+(off_t)(va-a->start));
}

static bool file_mapping_supported(file*backing){
	if(!backing)return false;
	if(backing->ops)return backing->ops->map!=NULL;
	return backing->fs&&backing->fs->drv&&backing->fs->drv->fs_map;
}

static bool page_present_locked(mm_struct*mm,uintn_t va);

/*
 * A file that cannot provide a directly mapped page has to be read into
 * memory first. That covers private mappings and read-only shared mappings;
 * writable shared mappings without writeback are refused when mapped.
 */
static bool file_fault_read_needed(vm_area*a,bool swapped){
	if(!a||!a->backing||swapped)return false;
	if(vma_file_mapping(a))
		return has_bit(a->flags,VM_SHARED)&&
			!file_mapping_supported(a->backing);
	if(!has_bit(a->flags,VM_SHARED))return true;
	if(has_bit(a->prot,VM_WRITE))return false;
	return !file_mapping_supported(a->backing);
}

static int finish_filemap_fault_locked(
	mm_struct*mm,vm_area*a,uintn_t va,struct address_space*m,
	uint64_t index,folio*f,bool write
){
	uint8_t level;
	table_desc*d=mmu_lookup_map_in(mm->root,va,&level);
	bool present=table_desc_present(d)&&level==MMU_LAST_LEVEL&&mmu_leaf_user(d);
	if(!m->size||index>(m->size-1)>>PAGE_SIZE_BITS)return ENXIO;
	if(present&&(!write||mmu_leaf_writable(d)))return 0;
	if(present)return mm_break_cow_locked(mm,a,va);
	if(!f||f->mapping!=m)
		return ENXIO;
	bool shared=has_bit(a->flags,VM_SHARED);
	page_ref_inc(f);
	int r=mmu_map_virt_to_phy(mm->root,va,page_to_phys(f),PAGE_SIZE,
		prot_to_type(a->prot),shared?prot_to_flags(a->prot):prot_to_ro_flags(a->prot));
	if(r){folio_put(f);return r;}
	if(d)arch_flush_tlb_after_map(va);
	mm_mapped_pages_add_area(mm,a,1);
	if(!shared){
		a->flags|=VM_COW;
		if(write)r=mm_break_cow_locked(mm,a,va);
	}
	return r;
}

/* Resolve a managed file fault without holding mm->lock across I/O. */
static int filemap_fault_user(mm_struct*mm,uintn_t addr,bool write){
	for(;;){
		spinlock_lock(&mm->lock);
		vm_area*a=find_area_locked(mm,addr);
		uintn_t va=round_down(addr,PAGE_SIZE);
		if(!a||!a->backing||!a->backing->f_mapping){
			spinlock_unlock(&mm->lock);
			return ENOTSUP;
		}
		if(a->offset<0||(uint64_t)a->offset>UINT64_MAX-(va-a->start)){
			spinlock_unlock(&mm->lock);
			return EINVAL;
		}
		uint64_t index=(uint64_t)(a->offset+(off_t)(va-a->start))>>PAGE_SIZE_BITS;
		struct address_space*m=a->backing->f_mapping;
		file*backing=file_ref(a->backing);
		uint64_t generation=mm->map_generation;
		uintn_t area_start=a->start,area_end=a->end;
		off_t area_offset=a->offset;
		uint32_t area_prot=a->prot,area_flags=a->flags;
		spinlock_unlock(&mm->lock);
		int r=down_read(&m->invalidate_lock);
		folio*f=NULL;
		bool locked=!r;
		if(locked)r=filemap_fault_locked(m,index,&f,NULL);
		if(!r){
			spinlock_lock(&mm->lock);
			a=find_area_locked(mm,addr);
			if(!a||a->backing!=backing||a->start!=area_start||
				a->end!=area_end||a->offset!=area_offset||
				a->prot!=area_prot||a->flags!=area_flags||
				mm->map_generation!=generation)
				r=EAGAIN;
			else r=finish_filemap_fault_locked(mm,a,va,m,index,f,write);
			spinlock_unlock(&mm->lock);
		}
		if(f){folio_unlock(f);folio_put(f);}
		if(locked)up_read(&m->invalidate_lock);
		file_unref(backing);
		if(r==EAGAIN)continue;
		return r;
	}
}

/* Direct fs_map mappings use the same invalidate lock as page-cache faults.
 * The lock is acquired before mm->lock, so truncate can zap every live VMA. */
static int direct_file_fault_user(mm_struct*mm,uintn_t addr){
	for(;;){
		spinlock_lock(&mm->lock);
		vm_area*a=find_area_locked(mm,addr);
		uintn_t va=round_down(addr,PAGE_SIZE);
		if(!a||!a->backing||!has_bit(a->flags,VM_SHARED)||
			!a->backing->f_mapping){
			spinlock_unlock(&mm->lock);
			return ENOTSUP;
		}
		if(a->offset<0||(uint64_t)a->offset>UINT64_MAX-(va-a->start)){
			spinlock_unlock(&mm->lock);
			return EINVAL;
		}
		struct address_space*m=a->backing->f_mapping;
		file*backing=file_ref(a->backing);
		uint64_t generation=mm->map_generation;
		uintn_t area_start=a->start,area_end=a->end;
		off_t area_offset=a->offset;
		uint32_t area_prot=a->prot,area_flags=a->flags;
		spinlock_unlock(&mm->lock);
		int r=down_read(&m->invalidate_lock);
		if(!r){
			spinlock_lock(&mm->lock);
			a=find_area_locked(mm,addr);
			if(!a||a->backing!=backing||a->start!=area_start||
				a->end!=area_end||a->offset!=area_offset||
				a->prot!=area_prot||a->flags!=area_flags||
				mm->map_generation!=generation)
				r=EAGAIN;
			else if(page_present_locked(mm,va))r=0;
			else r=populate_shared_file_page_locked(mm,a,va);
			spinlock_unlock(&mm->lock);
			up_read(&m->invalidate_lock);
		}
		file_unref(backing);
		if(r==EAGAIN)continue;
		return r;
	}
}

static int file_fault_user_retry_oom(mm_struct*mm,uintn_t addr,bool write){
	for(;;){
		int r=filemap_fault_user(mm,addr,write);
		if(r!=ENOMEM)return r;
		bool requester_killed=false,retry=false;
		int victims=fault_memory_oom(mm,addr,NULL,&requester_killed,&retry);
		if(requester_killed||!(victims||retry)){
			signal_raise(SIGKILL,SI_KERNEL,addr);
			return EINTR;
		}
	}
}

static int direct_file_fault_retry_oom(mm_struct*mm,uintn_t addr){
	for(;;){
		int r=direct_file_fault_user(mm,addr);
		if(r!=ENOMEM)return r;
		bool requester_killed=false,retry=false;
		int victims=fault_memory_oom(mm,addr,NULL,&requester_killed,&retry);
		if(requester_killed||!(victims||retry)){
			signal_raise(SIGKILL,SI_KERNEL,addr);
			return EINTR;
		}
	}
}

static int populate_page_locked(mm_struct*mm,vm_area*area,uintn_t address,file_fault_read*read){
	uintn_t base=round_down(address,PAGE_SIZE);
	uint8_t level;
	table_desc*d;
	mm_invalidation range={0};
	/*
	 * Population only promises residency. Rebuilding an already present
	 * private page would discard its COW contents by reloading the file
	 * and would break code already running from that page.
	 */
	d=mmu_lookup_map_in(mm->root,base,&level);
	if(table_desc_present(d)&&level==MMU_LAST_LEVEL&&mmu_leaf_user(d))return 0;
	int result=mm_notify_begin_locked(mm,&range,base,base+PAGE_SIZE,MM_INVALIDATE_POPULATE);
	if(!result)result=populate_page_storage_locked(mm,area,address,read);
	mm_notify_end_locked(&range);
	return result;
}

static bool page_present_locked(mm_struct*mm,uintn_t va){
	table_desc*d;
	uint8_t level;
	d=mmu_lookup_map_in(mm->root,round_down(va,PAGE_SIZE),&level);
	return table_desc_present(d)&&level==MMU_LAST_LEVEL&&mmu_leaf_user(d);
}

static int mm_populate_page_internal(mm_struct*mm,vm_area*expected,uintn_t addr){
	int r;
	vm_area*current;
	bool managed=false;
	bool direct=false;
	uintn_t va=round_down(addr,PAGE_SIZE);
	if(unlikely(!mm))RET(EINVAL);
	file_fault_read read={0};
	spinlock_lock(&mm->lock);
	current=find_area_locked(mm,va);
	if(unlikely(!current||(expected&&current!=expected)))r=expected?EINVAL:EFAULT;
	else r=area_accessible(current)?0:EFAULT;
	spinlock_unlock(&mm->lock);
	if(r)return r;
	spinlock_lock(&mm->lock);
	current=find_area_locked(mm,va);
	if(unlikely(!current||(expected&&current!=expected)))r=expected?EINVAL:EFAULT;
	else if(page_present_locked(mm,va))r=0;
	spinlock_unlock(&mm->lock);
	if(r)return r;
#ifdef CONFIG_MM_SELFTEST
	spinlock_lock(&mm->lock);
	bool test_page_present=mm_populate_test_page_present(mm,va)&&current&&
		current->backing&&has_bit(current->flags,VM_SHARED)&&
		current->end-current->start==PAGE_SIZE;
	spinlock_unlock(&mm->lock);
	if(test_page_present&&__atomic_exchange_n(&mm_populate_test_preflight_fail,
		false,__ATOMIC_ACQ_REL))return ENOMEM;
#endif
	if(unlikely((r=cgroup_memory_prepare(PAGE_SIZE))!=0)){
		spinlock_lock(&mm->lock);
		current=find_area_locked(mm,va);
		if(current&&(!expected||current==expected)&&page_present_locked(mm,va))r=0;
		spinlock_unlock(&mm->lock);
		return r;
	}
	spinlock_lock(&mm->lock);
	current=find_area_locked(mm,va);
	if(unlikely(!current||(expected&&current!=expected)))r=expected?EINVAL:EFAULT;
	else if(current->backing&&current->backing->f_mapping&&
		!mm_swap_contains(mm,va)&&
		(!has_bit(current->flags, VM_SHARED) ||
			!file_mapping_supported(current->backing))) {
		managed=true;
		spinlock_unlock(&mm->lock);
		r=filemap_fault_user(mm,va,false);
	}else if(current->backing&&current->backing->f_mapping&&
		has_bit(current->flags,VM_SHARED)&&
		file_mapping_supported(current->backing)){
		direct=true;
		spinlock_unlock(&mm->lock);
		r=direct_file_fault_user(mm,va);
	}else if(file_fault_read_needed(current,mm_swap_contains(mm,va))){
		r=file_fault_read_prepare(current->backing,current,va,&read);
		if(!r)r=EAGAIN;
	}else r=populate_page_locked(mm,current,va,NULL);
	if(!managed&&!direct)spinlock_unlock(&mm->lock);
	if(r==EAGAIN){
		r=file_fault_read_do(&read);
	}
	if(r==0&&read.prepared){
		spinlock_lock(&mm->lock);
		current=find_area_locked(mm,va);
		if(!current||!file_fault_read_match(&read,current,va))r=EFAULT;
		else r=populate_page_locked(mm,current,va,&read);
		spinlock_unlock(&mm->lock);
	}
	file_fault_read_put(&read);
	return r;
}

int mm_populate_page(mm_struct*mm,vm_area*a,uintn_t addr){
	if(unlikely(!mm||!a))RET(EINVAL);
	return mm_populate_page_internal(mm,a,addr);
}

int mm_populate_user(mm_struct*mm,uintn_t addr){
	return mm_populate_page_internal(mm,NULL,addr);
}

/*
 * Kernel accesses to user memory take the mm lock.  A private file page
 * cannot be read from its backing file there, so fault it in first.  Other
 * page kinds keep their existing lazy population path.
 */
static int prepare_user_access(mm_struct*mm,uintn_t addr,uint32_t permissions){
	vm_area*a;
	file*backing=NULL;
	bool file=false;
	file_flag access=FILE_READ;
	int policy=0;
	bool shared=false;
	bool mapped=false;
	if(!mm)RET(EINVAL);
	spinlock_lock(&mm->lock);
	a=find_area_locked(mm,addr);
	bool swapped=mm_swap_contains(mm,round_down(addr,PAGE_SIZE));
	if (!a || !area_has_permissions(a, permissions)) {
		spinlock_unlock(&mm->lock);
		RET(EFAULT);
	}
	if(a->backing&&a->backing->f_mapping&&!swapped){
		backing=file_ref(a->backing);
		shared=has_bit(a->flags,VM_SHARED);
		mapped=file_mapping_supported(backing);
		if(shared){
			if(permissions&VM_EXEC)access|=FILE_EXEC;
			if((permissions&VM_WRITE)&&has_bit(a->flags,VM_SHARED))
				access|=FILE_WRITE;
			policy=file_mapping_policy(backing,access);
		}
		spinlock_unlock(&mm->lock);
#ifdef CONFIG_MM_SELFTEST
		if(user_access_unlocked){
			complete(user_access_unlocked);
			if(user_access_resume)
				(void)wait_for_completion_uninterruptible(user_access_resume);
		}
#endif
		int result=shared&&policy?policy:
			shared&&mapped?direct_file_fault_user(mm,addr):
			filemap_fault_user(mm,addr,has_bit(permissions,VM_WRITE));
		file_unref(backing);
		return result;
	}
	file=file_fault_read_needed(a,false);
	if(file){
		spinlock_unlock(&mm->lock);
		return mm_populate_user(mm,addr);
	}
	if(permissions&VM_EXEC)access|=FILE_EXEC;
	if((permissions&VM_WRITE)&&has_bit(a->flags,VM_SHARED))access|=FILE_WRITE;
	policy=a->backing?file_mapping_policy(a->backing,access):0;
	spinlock_unlock(&mm->lock);
	return policy;
}

static bool user_page_needs_file_map(const vm_area*a){
	return a&&a->backing&&(has_bit(a->flags,VM_PFNMAP)||
		(has_bit(a->flags,VM_SHARED)&&file_mapping_uncached(a->backing)));
}

static bool file_source_matches_locked(mm_struct*mm,uintn_t va,uintptr_t source){
	table_desc*d;
	uint8_t level;
	uintn_t phys;
	if(!source)return false;
	phys=mm_virt_to_phys(source);
	if(phys==UINTN_MAX)return false;
	d=mmu_lookup_map_in(mm->root,round_down(va,PAGE_SIZE),&level);
	return table_desc_present(d)&&level==MMU_LAST_LEVEL&&
		ADDR_FROM_PAGE(d->page)==round_down(phys,PAGE_SIZE);
}

static int user_file_map_length(
	file*backing,off_t offset,size_t maximum,size_t*length
){
	size_t size=0;
	int r;
	if(!backing||!length||offset<0)RET(EINVAL);
	*length=maximum;
	if(backing->f_mapping)
		size=__atomic_load_n(&backing->f_mapping->size,__ATOMIC_ACQUIRE);
	else if((r=file_get_size(backing,&size))!=0){
		if(r==ENOTSUP||r==EBADF)return 0;
		return r;
	}
	if((uint64_t)offset>=size)RET(ENXIO);
	*length=MIN(maximum,size-(size_t)offset);
	return *length?0:ENXIO;
}

/*
 * The kernel address of a user page, mapping it first when it is missing.
 *
 * `write` must be set by every caller that intends to modify the page. The
 * linear map alias this returns is writable no matter what the *user*
 * descriptor says, so writing through it without breaking copy-on-write
 * first would silently modify a page another address space still shares.
 */
void*user_page_kaddr_locked(
	mm_struct*mm,vm_area*a,uintn_t addr,bool write
){
	uint8_t lvl;
	table_desc*d;
	uintn_t va=round_down(addr,PAGE_SIZE);
	if((d=mmu_lookup_map_in(mm->root,va,&lvl))&&table_desc_present(d)&&lvl==MMU_LAST_LEVEL&&mmu_leaf_user(d)){
		// a shared page has to become private before it can be written
		if(write&&a&&has_bit(a->flags,VM_COW)&&!mmu_leaf_writable(d)){
			int error=mm_break_cow_locked(mm,a,va);
			if(error)EPRET(error);
			if(!(d=mmu_lookup_map_in(mm->root,va,&lvl))||!table_desc_present(d))
				return NULL;
		}
		if(user_page_needs_file_map(a)){
			errno=EAGAIN;
			return NULL;
		}
		return (void*)mm_phys_to_virt(ADDR_FROM_PAGE(d->page));
	}
	if(!a)return NULL;
	/*
	 * A private file page has to be filled by its sleepable fault path. If
	 * the mapping changed between that fault and this locked access, fail
	 * instead of installing an unread zero page.
	 */
	if(file_fault_read_needed(a,mm_swap_contains(mm,va))){
		errno=EAGAIN;
		return NULL;
	}
	int error=populate_page_locked(mm,a,va,NULL);
	if(error)EPRET(error);
	if(!(d=mmu_lookup_map_in(mm->root,va,&lvl))||!table_desc_present(d))return NULL;
	if(user_page_needs_file_map(a)){
		errno=EAGAIN;
		return NULL;
	}
	return (void*)mm_phys_to_virt(ADDR_FROM_PAGE(d->page));
}

/* Return a user page address while keeping mm->lock held on success. */
int mm_user_page_kaddr(
	mm_struct*mm,uintn_t addr,bool write,void**out
){
	uint32_t permissions=write?VM_WRITE:VM_READ;
	if(!out)RET(EINVAL);
	*out=NULL;
	for(unsigned attempt=0;attempt<FILE_FAULT_READ_ATTEMPTS;attempt++){
		int r=prepare_user_access(mm,addr,permissions);
		if(r)return r;
		spinlock_lock(&mm->lock);
		vm_area*a=find_area_locked(mm,addr);
		uintn_t va=round_down(addr,PAGE_SIZE);
		if(!a||!area_has_permissions(a,permissions)){
			spinlock_unlock(&mm->lock);
			RET(EFAULT);
		}
		if(user_page_needs_file_map(a)){
			if(!page_present_locked(mm,va)){
				r=populate_shared_file_page_locked(mm,a,va);
				if(r){
					spinlock_unlock(&mm->lock);
					if(r==EAGAIN)continue;
					return r;
				}
				a=find_area_locked(mm,addr);
				if(!a||!page_present_locked(mm,va)){
					spinlock_unlock(&mm->lock);
					continue;
				}
			}
			file*backing=file_ref(a->backing);
			uintn_t area_start=a->start,area_end=a->end;
			off_t area_offset=a->offset;
			uint32_t area_prot=a->prot,area_flags=a->flags;
			uint64_t generation=mm->map_generation;
			off_t offset=area_offset+(off_t)(va-area_start);
			size_t length=MIN(PAGE_SIZE,(size_t)(area_end-va));
			spinlock_unlock(&mm->lock);
			uintptr_t source=0;
			page*held=NULL;
			r=user_file_map_length(backing,offset,length,&length);
			if(!r)r=file_map_ref(backing,&source,offset,length,write?FILE_WRITE:FILE_READ,&held);
#ifdef CONFIG_MM_SELFTEST
			if(user_page_map_entered){
				complete(user_page_map_entered);
				if(user_page_map_resume)
					(void)wait_for_completion_uninterruptible(user_page_map_resume);
			}
#endif
			spinlock_lock(&mm->lock);
			a=find_area_locked(mm,addr);
			if(!r&&a&&a->backing==backing&&a->start==area_start&&
				a->end==area_end&&a->offset==area_offset&&
				a->prot==area_prot&&a->flags==area_flags&&
				mm->map_generation==generation&&
				file_source_matches_locked(mm,va,source)){
				if(held&&page_ref_dec(held)==0)free_page(held);
				*out=(void*)source;
				file_unref(backing);
				return 0;
			}
			spinlock_unlock(&mm->lock);
			if(held&&page_ref_dec(held)==0)free_page(held);
			file_unref(backing);
			if(!r)r=EAGAIN;
			if(r==EAGAIN)continue;
			return r;
		}
		void*k=user_page_kaddr_locked(mm,a,addr,write);
		if(k){
			*out=k;
			return 0;
		}
		r=errno?errno:EFAULT;
		spinlock_unlock(&mm->lock);
		if(r==EAGAIN)continue;
		return r;
	}
	RET(EAGAIN);
}

int mm_write_user(mm_struct*mm,uintn_t addr,const void*src,size_t len){
	size_t chunk,done=0;
	vm_area*a;
	void*k;
	int r;
	if(unlikely(!mm||!src))RET(EINVAL);
	while(done<len){
		if(unlikely((r=mm_user_page_kaddr(mm,addr+done,true,&k))))RET(r);
		a=find_area_locked(mm,addr+done);
		chunk=MIN(len-done,PAGE_SIZE-((addr+done)%PAGE_SIZE));
		memcpy(k+((addr+done)%PAGE_SIZE),src+done,chunk);
		if(has_bit(a->prot,VM_EXEC)&&mm_virt_is_normal(k,PAGE_SIZE))
			cache_inv_ins(k+((addr+done)%PAGE_SIZE),chunk);
		spinlock_unlock(&mm->lock);
		done+=chunk;
	}
	return 0;
}

int mm_zero_user(mm_struct*mm,uintn_t addr,size_t len){
	size_t chunk,done=0;
	vm_area*a;
	void*k;
	int r;
	if(unlikely(!mm))RET(EINVAL);
	while(done<len){
		if(unlikely((r=mm_user_page_kaddr(mm,addr+done,true,&k))))RET(r);
		a=find_area_locked(mm,addr+done);
		chunk=MIN(len-done,PAGE_SIZE-((addr+done)%PAGE_SIZE));
		memzero(k+((addr+done)%PAGE_SIZE),chunk);
		if(has_bit(a->prot,VM_EXEC)&&mm_virt_is_normal(k,PAGE_SIZE))
			cache_inv_ins(k+((addr+done)%PAGE_SIZE),chunk);
		spinlock_unlock(&mm->lock);
		done+=chunk;
	}
	return 0;
}

/*
 * Copy across the user boundary.
 *
 * Both directions go through the kernel's linear mapping of the underlying
 * page rather than dereferencing the user pointer directly. That keeps them
 * correct whether or not PSTATE.PAN is set, and it means a bad user pointer
 * comes back as EFAULT instead of as a fault inside the kernel.
 */
static int copy_from_area(mm_struct*mm,void*dst,uintn_t src,size_t len,uint32_t permissions){
	size_t chunk,done=0;
	vm_area*a;
	void*k;
	int r;
	if(unlikely(!mm||!dst))RET(EINVAL);
	if(unlikely(src<VIRT_USER_START||src+len>VIRT_USER_END))RET(EFAULT);
	if(unlikely(src+len<src))RET(EFAULT);
	while(done<len){
		if(unlikely((r=mm_user_page_kaddr(mm,src+done,false,&k))))RET(r);
		a=find_area_locked(mm,src+done);
		if(unlikely(!a||!area_has_permissions(a,permissions))){
			spinlock_unlock(&mm->lock);
			RET(EFAULT);
		}
		chunk=MIN(len-done,PAGE_SIZE-((src+done)%PAGE_SIZE));
		memcpy(dst+done,k+((src+done)%PAGE_SIZE),chunk);
		spinlock_unlock(&mm->lock);
		done+=chunk;
	}
	return 0;
}

int mm_copy_from_user_nofault_locked(
	mm_struct*mm,void*dst,uintn_t src,size_t len
){
	size_t chunk,done=0;
	vm_area*a;
	table_desc*d;
	uint8_t level;
	void*k;
	if(unlikely(!mm||!dst))RET(EINVAL);
	if(unlikely(src<VIRT_USER_START||src+len>VIRT_USER_END))RET(EFAULT);
	if(unlikely(src+len<src))RET(EFAULT);
	while(done<len){
#ifdef CONFIG_MM_SELFTEST
		if(done&&nofault_lock_probe)
			*nofault_lock_probe=spinlock_locked(&mm->lock);
#endif
		a=find_area_locked(mm,src+done);
		if(unlikely(!a||(a->prot&VM_READ)!=VM_READ)){
			RET(EFAULT);
		}
		d=mmu_lookup_map_in(mm->root,round_down(src+done,PAGE_SIZE),&level);
		if(unlikely(!table_desc_present(d)||level!=3||!mmu_leaf_user(d))){
			RET(EAGAIN);
		}
		k=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(d->page));
		chunk=MIN(len-done,PAGE_SIZE-((src+done)%PAGE_SIZE));
		memcpy(dst+done,k+((src+done)%PAGE_SIZE),chunk);
		done+=chunk;
	}
	return 0;
}

int mm_copy_from_user_nofault(mm_struct*mm,void*dst,uintn_t src,size_t len){
	size_t chunk,done=0;
	vm_area*a;
	table_desc*d;
	uint8_t level;
	void*k;
	int r;
	if(unlikely(!mm||!dst))RET(EINVAL);
	if(unlikely(src<VIRT_USER_START||src+len>VIRT_USER_END))RET(EFAULT);
	if(unlikely(src+len<src))RET(EFAULT);
	spinlock_lock(&mm->lock);
	while(done<len){
#ifdef CONFIG_MM_SELFTEST
		if(done&&nofault_lock_probe)
			*nofault_lock_probe=spinlock_locked(&mm->lock);
#endif
		a=find_area_locked(mm,src+done);
		if(unlikely(!a||(a->prot&VM_READ)!=VM_READ)){
			spinlock_unlock(&mm->lock);
			RET(EFAULT);
		}
		if(user_page_needs_file_map(a)){
			file*backing=file_ref(a->backing);
			uintn_t va=round_down(src+done,PAGE_SIZE);
			uintn_t area_start=a->start,area_end=a->end;
			off_t area_offset=a->offset;
			uint32_t area_prot=a->prot,area_flags=a->flags;
			uint64_t generation=mm->map_generation;
			off_t offset=area_offset+(off_t)(va-area_start);
			size_t length=MIN(PAGE_SIZE,(size_t)(area_end-va));
			spinlock_unlock(&mm->lock);
			uintptr_t source=0;
			page*held=NULL;
			r=user_file_map_length(backing,offset,length,&length);
			if(!r)r=file_map_ref(backing,&source,offset,length,FILE_READ,&held);
#ifdef CONFIG_MM_SELFTEST
			if(nofault_map_entered){
				complete(nofault_map_entered);
				if(nofault_map_resume)
					(void)wait_for_completion_uninterruptible(nofault_map_resume);
			}
#endif
			spinlock_lock(&mm->lock);
			a=find_area_locked(mm,src+done);
			bool valid=!r&&a&&a->backing==backing&&a->start==area_start&&
				a->end==area_end&&a->offset==area_offset&&a->prot==area_prot&&
				a->flags==area_flags&&mm->map_generation==generation&&
				file_source_matches_locked(mm,va,source);
			if(!valid){
				spinlock_unlock(&mm->lock);
				if(held&&page_ref_dec(held)==0)free_page(held);
				file_unref(backing);
				RET(r?EFAULT:EAGAIN);
			}
			chunk=MIN(len-done,PAGE_SIZE-((src+done)%PAGE_SIZE));
			memcpy(dst+done,(void*)source+((src+done)%PAGE_SIZE),chunk);
			if(held&&page_ref_dec(held)==0)free_page(held);
			file_unref(backing);
			done+=chunk;
			continue;
		}
		d=mmu_lookup_map_in(mm->root,round_down(src+done,PAGE_SIZE),&level);
		if(unlikely(!table_desc_present(d)||level!=3||!mmu_leaf_user(d))){
			spinlock_unlock(&mm->lock);
			RET(EAGAIN);
		}
		k=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(d->page));
		chunk=MIN(len-done,PAGE_SIZE-((src+done)%PAGE_SIZE));
		memcpy(dst+done,k+((src+done)%PAGE_SIZE),chunk);
		done+=chunk;
	}
	spinlock_unlock(&mm->lock);
	return 0;
}

int mm_fault_in_user(mm_struct*mm,uintn_t addr,bool write){
	if(unlikely(!mm))RET(EINVAL);
	if(unlikely(addr<VIRT_USER_START||addr>=VIRT_USER_END))RET(EFAULT);
	void*k=NULL;
	int r=mm_user_page_kaddr(mm,addr,write,&k);
	if(!r)spinlock_unlock(&mm->lock);
	return r;
}

int mm_copy_from_user(mm_struct*mm,void*dst,uintn_t src,size_t len){
	if(unlikely(!mm||!dst))RET(EINVAL);
	exec_memory_access access={.operation=EXEC_MEMORY_READ,.address=src,.buffer=dst,.size=len,.permissions=VM_READ};
	int delegated=exec_task_memory_access(task_current(),mm,&access);
	if(delegated!=ENOSYS)return delegated;
	return copy_from_area(mm,dst,src,len,VM_READ);
}

int mm_copy_from_executable(mm_struct*mm,void*dst,uintn_t src,size_t len){
	return copy_from_area(mm,dst,src,len,VM_READ|VM_EXEC);
}

int mm_copy_to_user(mm_struct*mm,uintn_t dst,const void*src,size_t len){
	size_t chunk,done=0;
	vm_area*a;
	void*k;
	int r;
	if(unlikely(!mm||!src))RET(EINVAL);
	exec_memory_access access={.operation=EXEC_MEMORY_WRITE,.address=dst,.buffer=(void*)src,.size=len,.permissions=VM_WRITE};
	int delegated=exec_task_memory_access(task_current(),mm,&access);
	if(delegated!=ENOSYS)return delegated;
	if(unlikely(dst<VIRT_USER_START||dst+len>VIRT_USER_END))RET(EFAULT);
	if(unlikely(dst+len<dst))RET(EFAULT);
	while(done<len){
		if(unlikely((r=mm_user_page_kaddr(mm,dst+done,true,&k))))RET(r);
		a=find_area_locked(mm,dst+done);
		chunk=MIN(len-done,PAGE_SIZE-((dst+done)%PAGE_SIZE));
		memcpy(k+((dst+done)%PAGE_SIZE),src+done,chunk);
		if(has_bit(a->prot,VM_EXEC)&&mm_virt_is_normal(k,PAGE_SIZE))
			cache_inv_ins(k+((dst+done)%PAGE_SIZE),chunk);
		spinlock_unlock(&mm->lock);
		done+=chunk;
	}
	return 0;
}

/*
 * Copy a NUL terminated string out of user space. It is read a page at a
 * time and never past the page holding its NUL, so a string running up to
 * the end of a region is not treated as a fault. A task whose memory is
 * reached through its exec binding still goes a byte at a time.
 */
int mm_copy_str_from_user(mm_struct*mm,char*dst,uintn_t src,size_t len){
	size_t done=0;
	int r;
	if(unlikely(!mm||!dst||len==0))RET(EINVAL);
	if(exec_task_memory_delegated(task_current())){
		for(size_t i=0;i<len;i++){
			if(unlikely(mm_copy_from_user(mm,dst+i,src+i,1)!=0))RET(EFAULT);
			if(!dst[i])return 0;
		}
		RET(ENAMETOOLONG);
	}
	while(done<len){
		uintn_t at=src+done;
		size_t chunk=MIN(len-done,PAGE_SIZE-at%PAGE_SIZE),n;
		const char*from,*nul;
		void*k;
		if(unlikely(at<src||at<VIRT_USER_START||at>=VIRT_USER_END))RET(EFAULT);
		if(unlikely((r=mm_user_page_kaddr(mm,at,false,&k))))RET(r);
		from=(const char*)k+at%PAGE_SIZE;
		nul=memchr(from,0,chunk);
		n=nul?(size_t)(nul-from)+1:chunk;
		memcpy(dst+done,from,n);
		spinlock_unlock(&mm->lock);
		if(nul)return 0;
		done+=n;
	}
	RET(ENAMETOOLONG);
}

/* Whether the protection of a does not allow what faulted, told apart from other failures. */
static bool area_refuses(vm_area*a,const fault_info*fi,task*t){
	if(fi->write)t->fault_refused=!has_bit(a->prot,VM_WRITE);
	else if(fi->exec)t->fault_refused=!has_bit(a->prot,VM_EXEC);
	else t->fault_refused=!area_has_permissions(a,VM_READ);
	return t->fault_refused;
}

/* Whether the page allows by now what faulted: another thread gave it back meanwhile. */
static bool leaf_allows_locked(mm_struct*mm,const fault_info*fi){
	uint8_t level=0;
	const table_desc*d=mmu_lookup_map_in(mm->root,round_down(fi->addr,PAGE_SIZE),&level);
	if(!table_desc_present(d)||level!=MMU_LAST_LEVEL)return false;
	if(fi->exec)return mmu_leaf_user_exec(d);
	return mmu_leaf_user_access(d)&&(!fi->write||mmu_leaf_writable(d));
}

bool mm_user_fault(fault_info*fi){
	task*t;
	mm_struct*mm;
	vm_area*a;
	file_fault_read read={0};
	unsigned attempts=0;
	unsigned reclaim_attempts=0;
	int r=EFAULT;
	bool handled=false;
	bool prepared=false;
	cgroup*prepared_limit=NULL;
	if(unlikely(!fi||!fi->user))return false;
	if(unlikely(!(t=task_current())||!(mm=t->mm)))return false;
	t->fault_refused=false;
	if(unlikely(fi->addr>=VIRT_USER_END))return false;
	spinlock_lock(&mm->lock);
	a=find_area_locked(mm,fi->addr);
	bool swapped=mm_swap_contains(mm,round_down(fi->addr,PAGE_SIZE));
	if(a&&a->backing&&vma_file_mapping(a)&&!swapped&&
		(!has_bit(a->flags,VM_SHARED)||!file_mapping_supported(a->backing))){
		if(area_refuses(a,fi,t)){
			spinlock_unlock(&mm->lock);
			return false;
		}
		spinlock_unlock(&mm->lock);
		r=file_fault_user_retry_oom(mm,fi->addr,fi->write);
		if(r==ENXIO){
			signal_raise(SIGBUS,BUS_ADRERR,fi->addr);
			return true;
		}
		return r==0||r==ENOMEM;
	}
	if(a&&a->backing&&vma_file_mapping(a)&&
		has_bit(a->flags,VM_SHARED)&&file_mapping_supported(a->backing)){
		if(area_refuses(a,fi,t)){
			spinlock_unlock(&mm->lock);
			return false;
		}
		spinlock_unlock(&mm->lock);
		r=direct_file_fault_retry_oom(mm,fi->addr);
		if(r==ENXIO){
			signal_raise(SIGBUS,BUS_ADRERR,fi->addr);
			return true;
		}
		return r==0||r==ENOMEM;
	}
	spinlock_unlock(&mm->lock);
	retry_fault:
	while(attempts++<FILE_FAULT_READ_ATTEMPTS){
		spinlock_lock(&mm->lock);
		if(!(a=find_area_locked(mm,fi->addr)))goto out;
		/* A translation fault outside the selected VMA is an access
		 * violation; do not run memory preflight or enter cgroup OOM. */
		if(unlikely(fi->addr<a->start||fi->addr>=a->end))goto out;
		if(unlikely(fault_remap_test)){
			spinlock_unlock(&mm->lock);
			continue;
		}
		// a write to a region that is not writable is a real access violation
		if(area_refuses(a,fi,t))goto out;
		/* A resident shared file page needs no new charge. */
		if(fi->kind==FAULT_TRANSLATION&&a->backing&&
			has_bit(a->flags,VM_SHARED)&&!read.prepared){
			r=populate_shared_file_page_locked(mm,a,fi->addr);
			if(!r){
				handled=true;
				goto out;
			}
			if(r!=ENOTSUP&&r!=ENOSYS){
				handled=r==ENOMEM;
				goto out;
			}
		}
		if((fi->kind==FAULT_TRANSLATION||
			(fi->kind==FAULT_PERMISSION&&fi->write&&has_bit(a->flags,VM_COW)))&&
			!read.prepared&&!prepared){
			spinlock_unlock(&mm->lock);
				if(cgroup_memory_prepare_for(PAGE_SIZE,&prepared_limit)!=0){
				r=ENOMEM;
				handled=true;
				goto read_done;
			}
			prepared=true;
			continue;
		}
		if(fi->kind==FAULT_TRANSLATION&&
			file_fault_read_needed(a,mm_swap_contains(mm,fi->addr))&&
			!read.prepared){
			if((r=file_fault_read_prepare(a->backing,a,fi->addr,&read))){
				handled=r==ENOMEM;
				goto out;
			}
			spinlock_unlock(&mm->lock);
			if((r=file_fault_read_do(&read)))goto read_done;
			continue;
		}
		if(read.prepared&&!file_fault_read_match(&read,a,fi->addr)){
			file_fault_read_put(&read);
			spinlock_unlock(&mm->lock);
			r=0;
			continue;
		}
		if(fi->kind!=FAULT_TRANSLATION&&leaf_allows_locked(mm,fi)){
			r=0;
			handled=true;
			goto out;
		}
		switch(fi->kind){
			case FAULT_TRANSLATION:
				// the page has never been touched, back it now
				r=populate_page_locked(mm,a,fi->addr,read.prepared?&read:NULL);
				handled=r==0||r==ENOMEM;
				break;
			case FAULT_PERMISSION:
				/*
				* The region allows the access but the descriptor does
				* not, which is exactly what a copy-on-write page looks
				* like on its first write.
				*/
				if(!fi->write)break;
				uint8_t level=0;
				table_desc*d=mmu_lookup_map_in(
					mm->root,round_down(fi->addr,PAGE_SIZE),&level
				);
				if(table_desc_present(d)&&level==3){
					page*p=phys_to_page(ADDR_FROM_PAGE(d->page));
					if(p&&has_bit(p->flags,PAGE_FLAG_MIGRATING)){
						spinlock_unlock(&mm->lock);
						file_fault_read_put(&read);
						mm_migration_wait();
						continue;
					}
				}
				if(!has_bit(a->flags,VM_COW))break;
				r=mm_break_cow_locked(mm,a,fi->addr);
				handled=r==0||r==ENOMEM;
				break;
			default:break;
		}
		goto out;
	}
	/*
	 * A concurrent remap can invalidate every prepared read. Retry the
	 * original fault rather than turning a transient race into SIGSEGV.
	 */
	r=EAGAIN;
	handled=true;
	goto read_done;
out:
	spinlock_unlock(&mm->lock);
read_done:
	if(unlikely(r==ENOMEM)&&!prepared_limit&&read.oom_cgroup){
		prepared_limit=read.oom_cgroup;
		read.oom_cgroup=NULL;
	}
	file_fault_read_put(&read);
	if(unlikely(r==ENOMEM)){
		if(reclaim_attempts++<FAULT_RECLAIM_ATTEMPTS&&
			mm_direct_reclaim(FAULT_RECLAIM_PAGES,MM_ALLOC_RECLAIM)){
			cgroup_put(prepared_limit);
			prepared_limit=NULL;
			attempts=0;
			prepared=false;
			handled=false;
			goto retry_fault;
		}
		bool requester_killed=false;
		bool retry=false;
		int victims=fault_memory_oom(
				mm,fi->addr,prepared_limit,&requester_killed,&retry
		);
		prepared_limit=NULL;
		if(requester_killed){
			signal_raise(SIGKILL,SI_KERNEL,fi->addr);
			handled=true;
		}else if((victims||retry)&&attempts<FILE_FAULT_READ_ATTEMPTS){
			handled=true;
			prepared=false;
			goto retry_fault;
			}else{
				/* A failed OOM decision is still a memory failure. */
				signal_raise(SIGKILL,SI_KERNEL,fi->addr);
				handled=true;
			}
	}
	cgroup_put(prepared_limit);
	return handled;
}

size_t mm_mapped_pages(mm_struct*mm){
	return mm?mm->mapped_pages:0;
}

/*
 * Give one copy-on-write page a private copy.
 *
 * The page is currently mapped read only and shared with at least one other
 * address space. When we are the last user there is nobody to be private
 * from, so the mapping is simply made writable again instead of copying.
 */
int mm_break_cow_locked(mm_struct*mm,vm_area*a,uintn_t addr){
	int r;
	uint8_t lvl;
	table_desc*d;
	page*old,*new;
	memory_map_flags flags;
	mm_invalidation range={0};
	uintn_t va=round_down(addr,PAGE_SIZE);
	if(unlikely(!mm||!a))RET(EINVAL);
	if(unlikely(!(d=mmu_lookup_map_in(mm->root,va,&lvl))||!table_desc_present(d)||lvl!=MMU_LAST_LEVEL))
		RET(EFAULT);
	if(unlikely(!(old=phys_to_page(ADDR_FROM_PAGE(d->page)))))RET(EFAULT);
	if((r=mm_notify_begin_locked(mm,&range,va,va+PAGE_SIZE,MM_INVALIDATE_COW)))return r;
	if(page_ref_read(old)<=1){
		// sole owner, just restore write access
		r=mmu_map_virt_to_phy(
			mm->root,va,page_to_phys(old),PAGE_SIZE,
			prot_to_type(a->prot),prot_to_flags(a->prot)
		);
		if(unlikely(r!=0))goto done;
		arch_flush_tlb_after_map(va);
		page_owner_set(old,mm,va);
		mm_rss_class old_class=mm_rss_classify(a,old);
		if(a->backing&&!has_bit(a->flags,VM_SHARED))
			old->flags|=PAGE_FLAG_PRIVATE_FILE_DIRTY;
		mm_rss_move(mm,old_class,mm_rss_classify(a,old));
		goto done;
	}
	if(unlikely(!(new=mempolicy_alloc_page(
		a->mempolicy,(va-a->start)/PAGE_SIZE,true,MM_ALLOC_MOVABLE
	)))){
		r=ENOMEM;
		goto done;
	}
	r=cgroup_memory_charge_page(new,CGROUP_MEMORY_ANON);
	if(unlikely(r!=0)){
		free_page(new);
		new=NULL;
		goto done;
	}
	memcpy(page_to_virt(new),page_to_virt(old),PAGE_SIZE);
	new->flags |= old->flags & PAGE_FLAG_PRIVATE_FILE_DIRTY;
	if(a->backing&&!has_bit(a->flags,VM_SHARED))
		new->flags|=PAGE_FLAG_PRIVATE_FILE_DIRTY;
	// as for a page filled on first touch, before another thread can fetch from it
	if(has_bit(a->prot,VM_EXEC))cache_inv_ins(page_to_virt(new),PAGE_SIZE);
	flags=prot_to_flags(a->prot);
	flags.num|=MEM_FLAG_REPLACE;
	r=mmu_map_virt_to_phy(
		mm->root,va,page_to_phys(new),PAGE_SIZE,
		prot_to_type(a->prot),flags
	);
	if(unlikely(r!=0)){
		free_page(new);
		goto done;
	}
	arch_flush_tlb_after_map(va);
	page_owner_set(new,mm,va);
	page_owner_set(old,NULL,0);
	mm_mapped_pages_reclassify(mm,a,old,new);
	// one fewer sharer of the original
	if(page_ref_dec(old)==0)free_page(old);
done:
	mm_notify_end_locked(&range);
	return r;
}

int mm_break_cow(mm_struct*mm,vm_area*a,uintn_t addr){
	int r;
	vm_area*current;
	uintn_t va=round_down(addr,PAGE_SIZE);
	if(unlikely(!mm||!a))RET(EINVAL);
	spinlock_lock(&mm->lock);
	current=find_area_locked(mm,va);
	if(unlikely(!current||current!=a))r=EINVAL;
	else r=mm_break_cow_locked(mm,current,va);
	spinlock_unlock(&mm->lock);
	return r;
}

/*
 * MEM_FLAG_EXEC_SYNCED when a clone of leaf d of area a needs no work on the
 * I-cache: it maps the same page at the same address, and that was done for
 * the parent. Whatever the kernel writes to a mapped page after that it either
 * does the same for, or unmaps first, as a write to the file does with the lock
 * the clone holds. One the parent may write to itself is not left out, nor one
 * shared with a file that has no such lock; a private one of it is a copy.
 */
static uint32_t clone_exec_synced(const vm_area*a,const table_desc*d){
	if(has_bit(a->flags,VM_SHARED)&&a->backing&&!a->backing->f_mapping)return 0;
	if(has_bit(a->prot,VM_WRITE)||mmu_leaf_writable(d)||!mmu_leaf_user_exec(d))return 0;
	return MEM_FLAG_EXEC_SYNCED;
}

#ifndef HAVE_mmu_map_pages
static int mmu_map_pages(mmu_table*root,uintn_t va,page*const*pages,size_t count,mem_type type,memory_map_flags flags){
	for(size_t i=0;i<count;i++){
		int r=mmu_map_virt_to_phy(root,va+i*PAGE_SIZE,page_to_phys(pages[i]),PAGE_SIZE,type,flags);
		if(likely(r==0))continue;
		if(i)mmu_unmap_virt(root,va,i*PAGE_SIZE);
		return r;
	}
	return 0;
}
#endif

// pages mapped one after another by one last-level table, shared in one call at most
#define CLONE_RUN_MAX 64U

// a run of pages a clone shares with its parent the same way
typedef struct clone_run{
	page*pages[CLONE_RUN_MAX];
	uintn_t start;
	size_t count;
	uint32_t synced;
}clone_run;

// map the run into region a of a clone and count the extra sharer of each page
static int clone_run_share(mm_struct*dst,vm_area*a,clone_run*run){
	int r=EFAULT;
	size_t held,count=run->count;
	run->count=0;
	if(!count)return 0;
	memory_map_flags flags=has_bit(a->flags,VM_COW)?prot_to_ro_flags(a->prot):direct_file_map_flags(a,a->prot);
	flags.num|=run->synced;
	/* Hold the frames before publishing a second hardware-visible mapping. */
	held=page_share_run(run->pages,count);
	if(likely(held==count))r=mmu_map_pages(dst->root,run->start,run->pages,count,prot_to_type(a->prot),flags);
	if(unlikely(r!=0)){
		while(held)page_ref_dec(run->pages[--held]);
		RET(r);
	}
	for(size_t i=0;i<count;i++)mm_mapped_pages_add_page(dst,a,run->pages[i]);
	return 0;
}

// add the page at va to the run, once what was there before is shared if it does not go on there
static int clone_run_add(mm_struct*dst,vm_area*a,clone_run*run,uintn_t va,page*p,uint32_t synced){
	int r=0;
	if(run->count&&(run->count==CLONE_RUN_MAX||run->synced!=synced||
		va!=run->start+run->count*PAGE_SIZE||!(va%MMU_BLOCK_SIZE(MMU_LAST_LEVEL-1))))
		r=clone_run_share(dst,a,run);
	if(unlikely(r!=0))return r;
	if(!run->count)run->start=va,run->synced=synced;
	run->pages[run->count++]=p;
	return 0;
}

#ifdef CONFIG_MM_SELFTEST
static void(*mm_clone_test_hook)(mm_struct*);
static void(*mm_clone_pre_publish_test_hook)(mm_struct*);

void mm_clone_test_set_hook(void(*hook)(mm_struct*)){
	mm_clone_test_hook=hook;
}

void mm_clone_test_set_pre_publish_hook(void(*hook)(mm_struct*)){
	mm_clone_pre_publish_test_hook=hook;
}
#endif

mm_struct*mm_clone(mm_struct*src){
	int r;
	list*l;
	uint8_t lvl;
	uintn_t va;
	table_desc*d;
	page*p;
	vm_area*n;
	mm_struct*dst;
	file**mapping_owners=NULL;
	size_t mapping_count=0;
	bool failed=false,pfnmap,protected=false;
	mm_invalidation range={0};
	clone_run run;
	run.count=0;
	if(unlikely(!src))EPRET(EINVAL);
	if(unlikely(!(dst=mm_alloc())))return NULL;
	int error=security_mm_clone(dst,src);
	if(error){mm_unref(dst);EPRET(error);}
	dst->nondumpable=__atomic_load_n(&src->nondumpable,__ATOMIC_RELAXED);
	dst->exec_guard=file_read_guard_ref(src->exec_guard);
	int mapping_error=clone_mapping_locks(src,&mapping_owners,&mapping_count);
	if(mapping_error){
		mm_unref(dst);
		EPRET(mapping_error);
	}
	dst->brk_start=src->brk_start;
	dst->brk_end=src->brk_end;
	dst->start_code=src->start_code;
	dst->end_code=src->end_code;
	dst->start_data=src->start_data;
	dst->end_data=src->end_data;
	dst->arg_start=src->arg_start;
	dst->arg_end=src->arg_end;
	dst->env_start=src->env_start;
	dst->env_end=src->env_end;
	dst->stack_top=src->stack_top;
	dst->start_stack=src->start_stack;
	if(mm_notify_begin_locked(src,&range,VIRT_USER_START,VIRT_USER_END,MM_INVALIDATE_CLONE)){
		spinlock_unlock(&src->lock);
		clone_mapping_unlocks(mapping_owners,mapping_count);
		mm_unref(dst);
		EPRET(EAGAIN);
	}
	if((l=list_first(src->areas)))do{
		container_val(a,l,vm_area,node);
		if(a->flags&(VM_DONTFORK|VM_DONTFORK_LOCKED|VM_NOINHERIT))continue;
		if(has_bit(a->flags,VM_PINNED)){
			r=mm_map_pinned_flags(dst,a->start,a->pinned,a->offset,a->end-a->start,a->prot,
				a->flags&(VM_NOWRITE|VM_CRED_REVOKE));
			if(r){
				failed=true;
				break;
			}
			continue;
		}
		if(unlikely(!(n=alloc_area_locked()))){
			failed=true;
			break;
		}
		n->start=a->start;
		n->end=a->end;
		n->prot=a->prot;
		pfnmap=has_bit(a->flags,VM_PFNMAP);
		/* The child faults against whatever storage the file exposes now. */
		/* Locking is per address space: fork starts the child unlocked. */
		n->flags=a->flags&~(VM_PFNMAP|VM_LOCKED);
		n->offset=a->offset;
		n->backing=a->backing?file_ref(a->backing):NULL;
		n->mempolicy=mempolicy_ref(a->mempolicy);
		if(has_bit(a->flags,VM_SHARED)&&a->backing&&a->backing->ops&&
			a->backing->ops->check_map_access&&
			(a->backing->ops->check_map_access(a->backing,dst,a->prot&VM_WRITE))){
			n->prot&=~VM_WRITE;
			n->flags|=VM_NOWRITE;
		}
		/*
		* A private region becomes copy-on-write in both address
		* spaces. A shared one is left alone: both sides are supposed
		* to see each other's writes.
		*/
		if(!has_bit(a->flags,VM_SHARED)){
			n->flags|=VM_COW;
			a->flags|=VM_COW;
		}
		insert_area_locked(dst,n);
		/* Device/PFN mappings are re-established lazily through file_map(). */
		if(pfnmap)continue;
		/* WIPEONFORK promises zeroes, so no page is shared with the parent. */
		if(has_bit(a->flags,VM_WIPEONFORK))continue;
		// what of it is swapped out, in one look through the swap slots
		if((r=mm_swap_clone_range(src,dst,a->start,a->end))<0){
			failed=true;
			break;
		}
		dst->swapped_pages+=(size_t)r;
		/*
		 * Carry over every page that is already backed. A table missing
		 * at some level is that whole level's span with nothing in it,
		 * skipped at once: a large region little of which was ever
		 * touched costs what was touched, not what was reserved.
		 */
		for(va=a->start;va<a->end;){
#ifdef CONFIG_MM_SELFTEST
			dst->clone_walk_steps++;
#endif
			if(!(d=mmu_lookup_map_in(src->root,va,&lvl))||!table_desc_present(d)||lvl!=MMU_LAST_LEVEL){
				va=mm_walk_next(va,d,lvl,a->end);
				continue;
			}
			if(!(p=phys_to_page(ADDR_FROM_PAGE(d->page)))){
				va+=PAGE_SIZE;
				continue;
			}
			uint32_t synced=clone_exec_synced(a,d);
#ifdef CONFIG_MM_SELFTEST
			if(synced)dst->clone_exec_synced++;
#endif
			if(clone_run_add(dst,n,&run,va,p,synced)!=0){
				failed=true;
				break;
			}
			/*
			* The parent has to lose write access too,
			* otherwise it could modify a page the child
			* is still sharing. Only the write permission of
			* the entry found changes, in place: the same page
			* mapped as executable as before, which the
			* physical inventory counts, so it is not remapped
			* and counted out and in again. Should the child not
			* get the page after all, the parent's next write
			* finds it has it alone and takes the access back.
			*/
			if(has_bit(n->flags,VM_COW)&&mmu_leaf_writable(d)){
				table_desc readonly=*d;
				mmu_leaf_wrprotect(&readonly);
				d->value=readonly.value;
				// its TLB entries go all at once, when every page is done
				protected=true;
			}
			va+=PAGE_SIZE;
		}
		if(failed||clone_run_share(dst,n,&run)!=0){
			failed=true;
			break;
		}
	}while((l=list_next(l)));
	/*
	 * The parent's writable entries made read only, flushed at once rather
	 * than a page at a time: a write that went through a stale one before
	 * this happened before the fork as far as the child is concerned, which
	 * does not run yet.
	 */
	if(protected){
		// the entries written before the walker may read them again
		mem_barrier();
		arch_flush_tlb_all();
	}
	mm_notify_end_locked(&range);
	spinlock_unlock(&src->lock);
	if(failed){
		clone_mapping_unlocks(mapping_owners,mapping_count);
		mm_unref(dst);
		EPRET(ENOMEM);
	}
	dst->hiwater_vm=dst->total_vm;
	dst->hiwater_rss=dst->mapped_pages;
#ifdef CONFIG_MM_SELFTEST
	if(mm_clone_pre_publish_test_hook)mm_clone_pre_publish_test_hook(dst);
#endif
	mm_publish(dst);
	clone_mapping_unlocks(mapping_owners,mapping_count);
#ifdef CONFIG_MM_SELFTEST
	if(mm_clone_test_hook)mm_clone_test_hook(dst);
#endif
	return dst;
}
