/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "file-reclaim-test"
#include<defines.h>
#include<platform.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/filemap.h>
#include<kernel/mm/mempolicy.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/oom.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/swap.h>
#include<kernel/task/cgroup.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include"../../mm/filemap-private.h"
#include"../../mm/vmscan.h"
#include"../../mm/page_alloc/page-allocator-private.h"

static int fill(struct address_space*m,folio*f){
	(void)m;
	*(uint8_t*)page_to_virt(f)=(uint8_t)f->index;
	return 0;
}

static const struct address_space_operations ops={.read_folio=fill};

struct reclaim_owner_probe{
	unsigned refs,final_puts;
};

static void reclaim_owner_get_final_probe(void*data){
	(void)data;
}

static void reclaim_owner_put(void*data){
	struct reclaim_owner_probe*probe=data;
	if(!probe||!probe->refs)return;
	if(--probe->refs)return;
	probe->final_puts++;
	might_sleep();
}

static void reclaim_owner_get_ref(void*data){
	(void)data;
}

static void reclaim_owner_put_ref(void*data){
	struct address_space*m=data;
	if(m&&m->owner_put)m->owner_put(m->private);
}

static bool owner_release_after_lru_unlock(void){
	struct address_space m;
	struct reclaim_owner_probe owner={.refs=2};
	folio*f=NULL;
	unsigned warnings=might_sleep_warning_count();
	filemap_init(&m,&ops,PAGE_SIZE);
	m.private=&owner;
	m.owner_get=reclaim_owner_get_final_probe;
	m.owner_put=reclaim_owner_put;
	if(filemap_add_folio(&m,0,&f,NULL))return false;
	folio_unlock(f);
	/* The kernel test task has no process cgroup; charge its folio explicitly. */
	if(cgroup_memory_charge_page_to(f,CGROUP_MEMORY_FILE,&cgroup_root)){
		filemap_destroy(&m);
		folio_put(f);
		return false;
	}
	cgroup_memory_set_file_reclaim_ref_active(
		f,filemap_drop_folio,&m,reclaim_owner_get_ref,
		reclaim_owner_put_ref,reclaim_owner_put_ref
	);
	bool removed=cgroup_memory_drop_file_cache(f,true);
	bool clean=!m.nrpages&&!m.i_pages.root&&!owner.refs&&owner.final_puts==1&&
		might_sleep_warning_count()==warnings;
	if(removed){
		folio_put(f);
		folio_put(f);
	}else{
		filemap_destroy(&m);
		folio_put(f);
	}
	return removed&&clean;
}

static bool read_page(struct address_space*m,uint64_t index){
	folio*f;
	size_t bytes;
	int r=filemap_read_folio(m,NULL,index<<PAGE_SIZE_BITS,PAGE_SIZE,&f,&bytes);
	if(r||!f)return false;
	bool ok=bytes==PAGE_SIZE&&*(uint8_t*)page_to_virt(f)==(uint8_t)index;
	folio_put(f);
	return ok;
}

static bool resident(struct address_space*m,uint64_t index){
	folio*f;
	if(filemap_get_folio(m,index,&f))return false;
	folio_put(f);
	return true;
}

static int test_map_ref(file*fo,uintptr_t*addr,off_t off,size_t len,
	file_flag flag,page**held){
	struct address_space*m=fo?fo->f_mapping:NULL;
	folio*f=NULL;
	(void)flag;
	if(!m||off<0||(uint64_t)off%PAGE_SIZE||len>PAGE_SIZE)return EINVAL;
	if(filemap_get_folio(m,(uint64_t)off>>PAGE_SIZE_BITS,&f))return ENOENT;
	*held=f;
	*addr=(uintptr_t)page_to_virt(f);
	return 0;
}

static int test_map(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag){
	page*held=NULL;
	int r=test_map_ref(fo,addr,off,len,flag,&held);
	if(!r&&held)folio_put(held);
	return r;
}

static const struct file_operations map_ref_ops={
	.map=test_map,.map_ref=test_map_ref,
};

static bool lifetime_test(void){
	struct address_space m;
	folio*f=NULL,*reuse=NULL,*raw=NULL;
	bool ok=true;
	filemap_init(&m,&ops,2*PAGE_SIZE);
	if(!read_page(&m,0)||filemap_get_folio(&m,0,&f)){
		log_error("FAIL: create a folio for detach lifetime regression");
		ok=false;
		goto out;
	}
	/* Reproduce an interrupted speculative path with LRU membership gone. */
	(void)folio_del_lru(f);
	raw=f;
	if(!filemap_detach_folio(&m,f)||m.nrpages){
		log_error("FAIL: detach removes a published folio exactly once");
		ok=m.nrpages==0?ok:false;
	}
	if(filemap_get_folio(&m,0,&reuse)==0){
		log_error("FAIL: detached folio remains visible through xarray");
		ok=false;
		folio_put(reuse);
	}
	/* A second detach is an idempotent no-op after membership is gone. */
	ok=ok&&!filemap_detach_folio(&m,f)&&m.nrpages==0;
	folio_put(f);
	f=NULL;
	/* The pre-fix tree leaves an owner pin and xarray entry behind. */
	if(m.i_pages.root){
		bool owner=false;
		uintn_t flags=spinlock_lock_irqsave(&m.i_pages.xa_lock);
		if(xa_load_locked(&m.i_pages,0)==raw){
			xa_erase_locked(&m.i_pages,0);
			__atomic_sub_fetch(&m.nrpages,1,__ATOMIC_RELAXED);
			raw->mapping=NULL;
			owner=true;
		}
		spinlock_unlock_irqrestore(&m.i_pages.xa_lock,flags);
		if(owner)folio_put(raw);
	}
	filemap_destroy(&m);
	if(m.i_pages.root||m.nrpages){
		log_error("FAIL: destroy repeats cleanup of an already detached folio");
		ok=false;
	}
	if(!(reuse=alloc_pages_flags(0,MM_ALLOC_RESERVE))){
		log_error("FAIL: allocate a page for stale xarray reuse check");
		ok=false;
	}else{
	if(reuse==raw){
			folio_mark_accessed(reuse);
			if(m.i_pages.root||filemap_get_folio(&m,0,&f)==0){
				log_error("FAIL: a reused folio is reachable through stale mapping");
				ok=false;
				if(f)folio_put(f);
			}
		}
		free_page(reuse);
		reuse=NULL;
	}
out:
	if(f)folio_put(f);
	if(reuse)free_page(reuse);
	filemap_destroy(&m);
	return ok;
}

static bool mapped_test(void){
	struct address_space m;
	file*backing=NULL;
	mm_struct*mm=NULL;
	folio*f=NULL;
	uintn_t base=0x3c100000;
	bool ok=false;
	filemap_init(&m,&ops,PAGE_SIZE);
	if(!read_page(&m,0)){
		log_error("FAIL: populate a folio for shared mapping reclaim");
		goto out;
	}
	backing=file_new();
	mm=mm_new();
	if(!backing||!mm){
		log_error("FAIL: create shared mapping fixture objects");
		goto out;
	}
	backing->f_mapping=&m;
	backing->ops=&map_ref_ops;
	backing->flags=FILE_READ;
	if(mm_map_area(mm,base,PAGE_SIZE,VM_READ,VM_SHARED,backing,0)!=0){
		log_error("FAIL: reserve shared mapping fixture");
		goto out;
	}
	if(mm_fault_in_user(mm,base,false)!=0){
		log_error("FAIL: populate shared mapping fixture");
		goto out;
	}
	uint8_t value=0xff;
	bool mapped_before=false,before_content=false;
	if(!filemap_get_folio(&m,0,&f)){
		mapped_before=page_user_mapping_count(f)>0;
		before_content=!mm_copy_from_user(mm,&value,base,sizeof(value))&&value==0;
		folio_put(f);
		f=NULL;
	}
	if(!mapped_before||!before_content)
		log_error("FAIL: shared mapping installs a user mapping");
	bool content=!mm_copy_from_user(mm,&value,base,sizeof(value))&&value==0;
	(void)mm_direct_reclaim(mm_page_total_count(),MM_ALLOC_RECLAIM);
	bool mapped=false,retained=false,after_content=false;
	if(!filemap_get_folio(&m,0,&f)){
		mapped=page_user_mapping_count(f)>0;
		retained=page_user_mapping_count(f)>0;
		after_content=!mm_copy_from_user(mm,&value,base,sizeof(value))&&value==0;
		folio_put(f);
		f=NULL;
	}
	if(!mapped||!content||!retained||!after_content)
		log_error("FAIL: reclaim evicts a shared mapped file folio");
	if(mm_unmap_area(mm,base,PAGE_SIZE)!=0){
		log_error("FAIL: unmap shared mapping fixture");
		goto out;
	}
	bool unmapped=false,no_mapping_ref=false;
	if(!filemap_get_folio(&m,0,&f)){
		unmapped=page_user_mapping_count(f)==0;
		no_mapping_ref=page_ref_read(f)==2;
		folio_put(f);
		f=NULL;
	}
	(void)mm_direct_reclaim(mm_page_total_count(),MM_ALLOC_RECLAIM);
	bool evicted=!resident(&m,0);
	if(!unmapped||!no_mapping_ref||!evicted)
		log_error("FAIL: unmap does not make the file folio reclaimable");
	ok=mapped_before&&before_content&&mapped&&content&&retained&&after_content&&
		unmapped&&no_mapping_ref&&evicted;
out:
	if(f)folio_put(f);
	if(mm)mm_unref(mm);
	if(backing)file_unref(backing);
	filemap_destroy(&m);
	return ok;
}

typedef struct mapping_race{
	struct address_space*m;
	volatile bool go;
}mapping_race;

static int truncate_race_worker(void*arg){
	mapping_race*r=arg;
	while(!__atomic_load_n(&r->go,__ATOMIC_ACQUIRE))task_yield();
	return filemap_truncate(r->m,0);
}

static bool truncate_race_test(void){
	struct address_space m;
	file*backing=NULL;
	mm_struct*mm=NULL;
	task*worker=NULL;
	mapping_race race={.m=&m};
	uintn_t base=0x3c200000;
	int code=-1;
	bool ok=false;
	filemap_init(&m,&ops,PAGE_SIZE);
	if(!read_page(&m,0))goto out;
	backing=file_new();
	mm=mm_new();
	if(!backing||!mm)goto out;
	backing->f_mapping=&m;
	backing->ops=&map_ref_ops;
	backing->flags=FILE_READ;
	if(mm_map_area(mm,base,PAGE_SIZE,VM_READ,VM_SHARED,backing,0)!=0||
		mm_fault_in_user(mm,base,false)!=0)goto out;
	worker=task_create_kernel_ex("file-truncate-race",truncate_race_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)!=0)goto out;
	__atomic_store_n(&race.go,true,__ATOMIC_RELEASE);
	(void)mm_direct_reclaim(mm_page_total_count(),MM_ALLOC_RECLAIM);
	if(mm_unmap_area(mm,base,PAGE_SIZE)!=0)goto out;
	code=task_join(worker,NULL);
	worker=NULL;
	(void)mm_direct_reclaim(mm_page_total_count(),MM_ALLOC_RECLAIM);
	ok=code==0&&!resident(&m,0)&&!m.nrpages;
out:
	if(worker){
		__atomic_store_n(&race.go,true,__ATOMIC_RELEASE);
		(void)task_join(worker,NULL);
	}
	if(mm)mm_unref(mm);
	if(backing)file_unref(backing);
	filemap_destroy(&m);
	if(!ok)log_error("FAIL: truncate and mapped reclaim race");
	return ok;
}

static int exit_race_worker(void*arg){
	mapping_race*r=arg;
	while(!__atomic_load_n(&r->go,__ATOMIC_ACQUIRE))task_yield();
	for(unsigned i=0;i<64;i++)task_yield();
	return 0;
}

static bool exit_race_test(void){
	struct address_space m;
	file*backing=NULL;
	mm_struct*mm=NULL;
	task*worker=NULL;
	mapping_race race={.m=&m};
	uintn_t base=0x3c300000;
	bool ok=false;
	filemap_init(&m,&ops,PAGE_SIZE);
	if(!read_page(&m,0))goto out;
	backing=file_new();
	mm=mm_new();
	if(!backing||!mm)goto out;
	backing->f_mapping=&m;
	backing->ops=&map_ref_ops;
	backing->flags=FILE_READ;
	if(mm_map_area(mm,base,PAGE_SIZE,VM_READ,VM_SHARED,backing,0)!=0||
		mm_fault_in_user(mm,base,false)!=0)goto out;
	worker=task_create_kernel_ex("file-map-exit-race",exit_race_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(!worker)goto out;
	worker->mm=mm_ref(mm);
	worker->scope=TASK_USER;
	if(task_start(worker)!=0){
		mm_unref(worker->mm);
		worker->mm=NULL;
		goto out;
	}
	__atomic_store_n(&race.go,true,__ATOMIC_RELEASE);
	bool overlapped=false;
	for(;;){
		sched_lock_acquire();
		bool releasing=worker->mm||worker->mm_releasing;
		sched_lock_release();
		if(!releasing)break;
		overlapped=true;
		(void)mm_direct_reclaim(mm_page_total_count(),MM_ALLOC_RECLAIM);
		task_yield();
	}
	if(task_join(worker,NULL)!=0)goto out;
	worker=NULL;
	mm_unref(mm);
	mm=NULL;
	(void)mm_direct_reclaim(mm_page_total_count(),MM_ALLOC_RECLAIM);
	ok=overlapped&&!resident(&m,0)&&!m.nrpages;
out:
	if(worker){
		__atomic_store_n(&race.go,true,__ATOMIC_RELEASE);
		(void)task_join(worker,NULL);
	}
	if(mm)mm_unref(mm);
	if(backing)file_unref(backing);
	filemap_destroy(&m);
	if(!ok)log_error("FAIL: mapping exit and reclaim race");
	return ok;
}

static int64_t counter(const char*name){
	uint64_t buf[8];
	size_t len;
	int64_t value=-1;
	if(ipcbus_kproperty_get("/kernel/mm",name,buf,sizeof(buf),&len,NULL))return -1;
	return ipcbus_view_int(ipcbus_view_root(buf,len,NULL),&value)?value:-1;
}

static bool scan_test(void){
	struct address_space m;
	folio*held[4]={};
	bool ok=true;
	unsigned warnings=might_sleep_warning_count();
	int64_t direct=counter("FileReclaimedDirect");
	int64_t active=counter("FileActivePages"),inactive=counter("FileInactivePages");

	filemap_init(&m,&ops,6*PAGE_SIZE);
	for(unsigned i=0;i<6;i++)
		if(!read_page(&m,i)){ok=false;goto out;}
	for(unsigned i=0;i<ARRAYLEN(held);i++)
		if(filemap_get_folio(&m,i,&held[i])){ok=false;goto out;}

	/* Dirty and writeback survive even after the last external pin drops. */
	filemap_folio_mark_dirty(held[0]);
	filemap_folio_start_writeback(held[1]);
	filemap_folio_finish_writeback(held[1],false);
	if(!filemap_folio_dirty(held[0])||!filemap_folio_dirty(held[1])||
		filemap_folio_writeback(held[1]))ok=false;
	for(unsigned i=0;i<2;i++){
		folio_put(held[i]);
		held[i]=NULL;
	}
	if(!folio_trylock(held[2])){ok=false;goto out;}
	bool hot=read_page(&m,5)&&resident(&m,5);
	bool states=active>=0&&inactive>=0&&counter("FileActivePages")>active&&counter("FileInactivePages")>=inactive+5;
	(void)mm_direct_reclaim(1,MM_ALLOC_RECLAIM);
	hot=hot&&resident(&m,5)&&!resident(&m,4);
	(void)mm_direct_reclaim(mm_page_total_count(),MM_ALLOC_RECLAIM);
	bool clean=!resident(&m,4)&&!resident(&m,5);
	bool busy=resident(&m,0)&&resident(&m,1)&&resident(&m,2)&&resident(&m,3);
	bool refs=page_ref_read(held[2])==2&&page_ref_read(held[3])==2;
	folio_unlock(held[2]);
	if(!clean)log_error("FAIL: direct reclaim evicts clean unpinned folios");
	if(!busy||!refs)log_error("FAIL: dirty, writeback, locked and pinned folios survive reclaim");
	if(!hot)log_error("FAIL: the cold folio is reclaimed before the twice accessed folio");
	if(!states||direct<0||counter("FileReclaimedDirect")<direct+2)
		log_error("FAIL: ipcbus reports active, inactive and directly reclaimed folios");
	ok=clean&&busy&&refs&&hot&&states&&direct>=0&&counter("FileReclaimedDirect")>=direct+2;

	for(unsigned i=0;i<2;i++){
		if(filemap_fault(&m,i,&held[i])){ok=false;goto out;}
		filemap_folio_clear_dirty(held[i]);
		filemap_folio_start_writeback(held[i]);
		filemap_folio_finish_writeback(held[i],true);
		folio_unlock(held[i]);
	}
	for(unsigned i=0;i<ARRAYLEN(held);i++){
		folio_put(held[i]);
		held[i]=NULL;
	}
	(void)mm_direct_reclaim(mm_page_total_count(),MM_ALLOC_RECLAIM);
	if(m.nrpages){
		log_error("FAIL: released folios reenter reclaim");
		ok=false;
	}
	if(!read_page(&m,4)||might_sleep_warning_count()!=warnings){
		log_error("FAIL: evicted contents refill and reclaim adds no atomic sleep warning");
		ok=false;
	}
out:
	for(unsigned i=0;i<ARRAYLEN(held);i++)if(held[i])folio_put(held[i]);
	filemap_destroy(&m);
	if(!ok)log_error("FAIL: file LRU scan");
	return ok;
}

static void eat_free_pages(list_queue*held,size_t budget,
	const nodemask_t*nodes){
	unsigned order=8;
	while(budget){
		while((1UL<<order)>budget)order--;
		page*p=nodes?alloc_pages_policy(order,0,nodes,true):alloc_pages_flags(order,0);
		if(!p){
			if(!order)break;
			order--;
			continue;
		}
		list_queue_push(held,&p->node);
		budget-=1UL<<order;
	}
}

static void release_pages(list_queue*held){
	while(held->head){
		page*p=container_of(held->head,page,node);
		list_queue_remove(held,&p->node);
		free_pages(p,p->order);
	}
}

static bool background_test(void){
	struct mm_page_watermarks wm;
	struct address_space m;
	list_queue held={};
	bool ok=false;
	int64_t reclaimed=counter("FileReclaimedKswapd");

	mm_page_watermarks_get(&wm);
	filemap_init(&m,&ops,2*wm.high*PAGE_SIZE);
	for(size_t i=0;i<2*wm.high;i++)
		if(!read_page(&m,i))goto out;
	size_t free=mm_page_free_count();
	eat_free_pages(&held,free-MIN(free,wm.low),NULL);
	/* No direct reclaim is allowed for the allocations above. */
	uint64_t deadline=timer_read_milliseconds()+5000;
	while(mm_page_free_count()<wm.high&&timer_read_milliseconds()<deadline)task_msleep(1);
	ok=mm_page_free_count()>=wm.high&&__atomic_load_n(&m.nrpages,__ATOMIC_RELAXED)<2*wm.high;
out:
	release_pages(&held);
	filemap_destroy(&m);
	if(!ok)log_error("FAIL: kswapd restores the high watermark after non-reclaiming allocations");
	bool observed=reclaimed>=0&&counter("FileReclaimedKswapd")>reclaimed;
	if(!observed)log_error("FAIL: ipcbus reports folios reclaimed by kswapd");
	return ok&&observed;
}

static bool pressure_test(void){
	const uint64_t size=UINT64_C(2)<<30;
	const size_t anon=150*1024*1024;
	const uintn_t base=0x30000000;
	struct address_space m;
	task*t=task_current();
	struct mm_struct*saved=t->mm,*mm=NULL;
	uint64_t events=oom_event_count();
	int64_t observed=counter("OomEvents");
	bool ok=false;

	filemap_init(&m,&ops,size);
	for(unsigned pass=0;pass<2;pass++){
		for(uint64_t i=0;i<(size>>PAGE_SIZE_BITS);i++){
			if(!read_page(&m,i)){
				log_error("FAIL: stream pass %u stops at page %llu",pass+1,(unsigned long long)i);
				goto out;
			}
		}
	}
	mm=mm_new();
	if(!mm||mm_map_area(mm,base,anon,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0))goto out;
	t->mm=mm;
	for(size_t i=0;i<anon;i+=PAGE_SIZE){
		fault_info fi={.addr=base+i,.kind=FAULT_TRANSLATION,.user=true,.write=true};
		uint8_t value=(uint8_t)(i>>PAGE_SIZE_BITS);
		if(!mm_user_fault(&fi)||mm_write_user(mm,base+i,&value,1))break;
	}
	t->mm=saved;
	size_t mapped=mm_mapped_pages(mm);
	uint64_t events_after=oom_event_count();
	int64_t observed_after=counter("OomEvents");
	ok=mapped==anon/PAGE_SIZE&&events_after==events&&
		observed>=0&&observed_after==observed;
	if(!ok){
		log_error("FAIL: anonymous pressure mapped %zu/%llu pages",mapped,
			(unsigned long long)(anon/PAGE_SIZE));
		if(events_after!=events)log_error("FAIL: anonymous pressure raised an OOM event");
		if(observed<0||observed_after!=observed)
			log_error("FAIL: ipcbus OOM event counter changed during anonymous pressure");
	}
out:
	if(mm)mm_unref(mm);
	filemap_destroy(&m);
	return ok;
}

/* A scan stopped between looking up a mapping and using it, while the mapping goes away. */
static struct{
	struct address_space*m;
	int nid;
	volatile bool found,destroyed,done;
}destroy_race;

static void destroy_race_hook(struct address_space*m){
	if(m!=destroy_race.m||__atomic_load_n(&destroy_race.found,__ATOMIC_ACQUIRE))return;
	uint64_t deadline=timer_read_milliseconds()+200;
	__atomic_store_n(&destroy_race.found,true,__ATOMIC_RELEASE);
	/* The scan may hold a spinlock that the other side needs: then it is not to wait for ever. */
	while(!__atomic_load_n(&destroy_race.destroyed,__ATOMIC_ACQUIRE)&&timer_read_milliseconds()<deadline)cpu_relax();
}

static int destroy_race_worker(void*arg){
	(void)arg;
	(void)shrink_node(&mm_zones[destroy_race.nid],mm_page_total_count(),false);
	__atomic_store_n(&destroy_race.done,true,__ATOMIC_RELEASE);
	return 0;
}

static bool destroy_race_test(void){
	struct address_space m;
	folio*f=NULL;
	bool stopped=false,untouched=false;
	filemap_init(&m,&ops,PAGE_SIZE);
	if(!read_page(&m,0)||filemap_get_folio(&m,0,&f)){
		filemap_destroy(&m);
		log_error("FAIL: read a page for a scan to find");
		return false;
	}
	destroy_race.m=&m;
	destroy_race.nid=f->nid;
	destroy_race.found=destroy_race.destroyed=destroy_race.done=false;
	folio_put(f);
	vmscan_test_set_remove_hook(destroy_race_hook);
	task*worker=task_create_kernel_ex("file-destroy-race",destroy_race_worker,NULL,TASK_PRIORITY_DEFAULT,false);
	if(worker&&task_start(worker)==0){
		uint64_t deadline=timer_read_milliseconds()+5000;
		while(!__atomic_load_n(&destroy_race.found,__ATOMIC_ACQUIRE)&&timer_read_milliseconds()<deadline)task_yield();
		stopped=destroy_race.found;
		filemap_destroy(&m);
		/* The owner frees the mapping now. A scan that still uses it stops at its lock. */
		spinlock_lock(&m.i_pages.xa_lock);
		__atomic_store_n(&destroy_race.destroyed,true,__ATOMIC_RELEASE);
		deadline=timer_read_milliseconds()+500;
		while(!__atomic_load_n(&destroy_race.done,__ATOMIC_ACQUIRE)&&timer_read_milliseconds()<deadline)cpu_relax();
		untouched=destroy_race.done;
		spinlock_unlock(&m.i_pages.xa_lock);
		(void)task_join(worker,NULL);
	}else{
		if(worker)task_free(worker);
		filemap_destroy(&m);
	}
	vmscan_test_set_remove_hook(NULL);
	if(!stopped)log_error("FAIL: a scan finds the page of a mapping");
	if(!untouched)log_error("FAIL: a scan leaves a mapping alone that was destroyed meanwhile");
	return stopped&&untouched;
}

static page*unmapped_page;
static int unmapped_refs;

static void owner_noop(void*data){
	(void)data;
}

/* Another scan gets to the page first, when only the file still holds it. */
static void unmapped_hook(page*p){
	if(p!=unmapped_page)return;
	unmapped_page=NULL;
	(void)shrink_node(&mm_zones[p->nid],mm_page_total_count(),false);
	unmapped_refs=page_ref_read(p);
}

static bool unmapped_race_test(void){
	struct address_space m;
	file*backing=NULL;
	mm_struct*mm=NULL;
	folio*f=NULL;
	uintn_t base=0x3c400000;
	bool ready=false,held=false,once=false;
	filemap_init(&m,&ops,PAGE_SIZE);
	m.owner_get=m.owner_put=owner_noop;
	if(!read_page(&m,0)||filemap_get_folio(&m,0,&f))goto out;
	if(cgroup_memory_charge_page_to(f,CGROUP_MEMORY_FILE,&cgroup_root))goto out;
	cgroup_memory_set_file_reclaim_ref_active(f,filemap_drop_folio,&m,owner_noop,owner_noop,owner_noop);
	backing=file_new();
	mm=mm_new();
	if(!backing||!mm)goto out;
	backing->f_mapping=&m;
	backing->ops=&map_ref_ops;
	backing->flags=FILE_READ;
	if(mm_map_area(mm,base,PAGE_SIZE,VM_READ,VM_SHARED,backing,0)!=0||
		mm_fault_in_user(mm,base,false)!=0)goto out;
	unmapped_page=f;
	unmapped_refs=-1;
	folio_put(f);
	f=NULL;
	ready=true;
	mm_reclaim_test_set_unmapped_hook(unmapped_hook);
	size_t reclaimed=mm_reclaim_address_space(mm,1,MM_RECLAIM_FILE);
	mm_reclaim_test_set_unmapped_hook(NULL);
	held=unmapped_refs>0;
	once=reclaimed==1&&!m.nrpages&&!mm_mapped_pages(mm);
out:
	unmapped_page=NULL;
	if(f)folio_put(f);
	if(mm)mm_unref(mm);
	if(backing)file_unref(backing);
	filemap_destroy(&m);
	if(!ready)log_error("FAIL: map a charged file page");
	else if(!held)log_error("FAIL: a page taken out of a mapping is held until its owner dropped it");
	else if(!once)log_error("FAIL: and is freed once then");
	return ready&&held&&once;
}

/* An owner that lets go of the page while it is asked to, and says that it did not. */
static bool vanish(page*p,bool from_cache){
	(void)from_cache;
	page_ref_dec(p);
	return false;
}

static void count_put(void*data){
	__atomic_add_fetch((unsigned*)data,1U,__ATOMIC_RELAXED);
}

static bool last_reference_test(void){
	unsigned freed=0;
	page*p=alloc_page();
	if(!p||cgroup_memory_charge_page_to(p,CGROUP_MEMORY_FILE,&cgroup_root)){
		if(p)free_page(p);
		log_error("FAIL: charge a page for cgroup reclaim");
		return false;
	}
	cgroup_memory_set_file_reclaim_ref(p,vanish,&freed,count_put);
	(void)cgroup_memory_reclaim_file_cache(&cgroup_root,mm_page_total_count());
	if(freed==1)return true;
	log_error("FAIL: cgroup reclaim frees a page it is the last to hold");
	if(!freed&&!page_ref_read(p))free_page(p);
	return false;
}

static int reclaim_test(void){
	bool destroy=destroy_race_test();
	bool unmapped=unmapped_race_test();
	bool last=last_reference_test();
	bool scan=scan_test();
	bool owner=owner_release_after_lru_unlock();
	bool background=background_test();
	bool pressure=pressure_test();
	bool lifetime=lifetime_test();
	bool mapped=mapped_test();
	bool truncate=truncate_race_test();
	bool exit=exit_race_test();
	unsigned passed=scan+owner+background+pressure+lifetime+mapped+truncate+exit+destroy+unmapped+last;
	log_info("file reclaim self test done: %u passed, %u failed",passed,11-passed);
	return passed==11?0:EIO;
}

REGISTER_DRIVER_SELFTEST(file_reclaim,"file-reclaim","file LRU under memory pressure",
	reclaim_test,SELFTEST_EXPLICIT);

static int numa_reclaim_test(void){
	nodemask_t nodes;
	numa_memory_mask(&nodes);
	if(!nodemask_test(&nodes,0)||!nodemask_test(&nodes,1)){
		log_error("FAIL: the NUMA reclaim fixture has two memory nodes");
		return EIO;
	}
	struct address_space m[2];
	list_queue held={};
	task*t=task_current();
	mempolicy_t*saved=mempolicy_task_ref(t);
	const size_t low=mm_zones[1].watermarks.low,high=mm_zones[1].watermarks.high;
	size_t count=2*high;
	bool ok=false;
	for(int nid=0;nid<2;nid++)filemap_init(&m[nid],&ops,count*PAGE_SIZE);
	for(int nid=0;nid<2;nid++){
		nodemask_zero(&nodes);
		nodemask_set(&nodes,nid);
		mempolicy_t*policy=mempolicy_create(MPOL_BIND,0,&nodes);
		if(!policy)goto out;
		mempolicy_task_replace(t,policy);
		for(size_t i=0;i<count;i++){
			folio*f;
			if(filemap_fault(&m[nid],i,&f))goto out;
			bool local=f->nid==nid;
			folio_unlock(f);
			folio_put(f);
			if(!local){
				log_error("FAIL: a cache miss allocates in its bound NUMA node");
				goto out;
			}
		}
	}
	size_t free=numa_node_free_bytes(1)/PAGE_SIZE;
	eat_free_pages(&held,free-MIN(free,low),&nodes);
	uint64_t deadline=timer_read_milliseconds()+5000;
	while(numa_node_free_bytes(1)/PAGE_SIZE<high&&timer_read_milliseconds()<deadline)task_msleep(1);
	ok=numa_node_free_bytes(1)/PAGE_SIZE>=high&&
		__atomic_load_n(&m[0].nrpages,__ATOMIC_RELAXED)==count&&
		__atomic_load_n(&m[1].nrpages,__ATOMIC_RELAXED)<count;
out:
	release_pages(&held);
	mempolicy_task_replace(t,saved);
	for(int nid=0;nid<2;nid++)filemap_destroy(&m[nid]);
	if(!ok)log_error("FAIL: only the pressured NUMA node loses file cache");
	else log_info("file reclaim NUMA self test done: 1 passed, 0 failed");
	return ok?0:EIO;
}

REGISTER_DRIVER_SELFTEST(file_reclaim_numa,"file-reclaim-numa","node local file reclaim",
	numa_reclaim_test,SELFTEST_EXPLICIT);
