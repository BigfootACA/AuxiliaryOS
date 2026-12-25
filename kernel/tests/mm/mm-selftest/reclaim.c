/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/tests/selftest.h>
#include "mm-selftest-private.h"
#include <kernel/mm/shmem.h>
#include <kernel/mm/filemap.h>
#include <kernel/mm/mempolicy.h>
#include <kernel/mm/writeback.h>
#include <kernel/task/cgroup.h>
#include <kernel/task/handoff.h>
#include <kernel/task/signal.h>
#include <kernel/task/sync.h>
#include <kernel/mm/user-pages.h>
#include "../../../mm/page_alloc/page-allocator-private.h"

static volatile bool reclaim_workers_started[3]={false,false,false};
static volatile bool reclaim_workers_release=false;

typedef struct protect_balance_probe{
	unsigned starts;
	unsigned ends;
}protect_balance_probe;

static int protect_balance_start(
	mm_notifier*subscription,const mm_invalidation*range
){
	protect_balance_probe*probe=subscription->private;
	(void)range;
	probe->starts++;
	return 0;
}

static void protect_balance_end(
	mm_notifier*subscription,const mm_invalidation*range
){
	protect_balance_probe*probe=subscription->private;
	(void)range;
	probe->ends++;
}

static const mm_notifier_ops protect_balance_ops={
	.start=protect_balance_start,.end=protect_balance_end,
};

static int mm_reclaim_test_worker(void*arg){
	unsigned bit=(unsigned)(uintptr_t)arg;
	__atomic_store_n(&reclaim_workers_started[bit],true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&reclaim_workers_release,__ATOMIC_ACQUIRE))
		task_block(TASK_UNINTERRUPT);
	return 0;
}

void test_shared_mm_reclaim_pin(void){
	mm_struct*mm=NULL,*held=NULL;
	task*a=NULL,*b=NULL,*c=NULL;
	uintn_t base=0x38800000;
	unsigned char in=0x6d,out=0;
	bool pending=false,c_started=false;
	int join_a,join_b,join_c;
	for(size_t i=0;i<ARRAYLEN(reclaim_workers_started);i++)
		__atomic_store_n(&reclaim_workers_started[i],false,__ATOMIC_RELEASE);
	reclaim_workers_release=false;
	if(!(mm=mm_new())||mm_map_area(
		mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0
	)!=0||mm_write_user(mm,base,&in,sizeof(in))!=0||
		!(a=task_create_kernel_ex(
		"reclaim-a",mm_reclaim_test_worker,(void*)(uintptr_t)0,
		TASK_PRIORITY_DEFAULT,false
		))||!(b=task_create_kernel_ex(
		"reclaim-b",mm_reclaim_test_worker,(void*)(uintptr_t)1,
		TASK_PRIORITY_DEFAULT,false
		))||!(c=task_create_kernel_ex(
		"reclaim-c",mm_reclaim_test_worker,(void*)(uintptr_t)2,
		TASK_PRIORITY_DEFAULT,false
		))){
		check(false,"create tasks sharing an address space for reclaim");
		goto out;
	}
	a->mm=mm_ref(mm),b->mm=mm_ref(mm),c->mm=mm_ref(mm);
	if(task_start(a)!=0||task_start(b)!=0){
		check(false,"start tasks sharing an address space for reclaim");
		goto out;
	}
	selftest_wait_while((!__atomic_load_n(&reclaim_workers_started[0],__ATOMIC_ACQUIRE)||
			!__atomic_load_n(&reclaim_workers_started[1],__ATOMIC_ACQUIRE)))task_yield();
	selftest_wait_while(!(held=task_mm_reclaim_begin(a)))task_yield();
	check(held==mm&&mm->reclaiming&&a->mm_reclaiming&&b->mm_reclaiming,"reclaim pins every task sharing one address space");
	if(held){
		c_started=task_start(c)==0;
		check(c_started&&c->mm_reclaiming&&c->reclaim_was_ready,"a new shared-mm task joins the active reclaim pin");
		task_wake(b);
		sched_lock_acquire();
		pending=b->reclaim_wake_pending&&b->state==TASK_UNINTERRUPT;
		sched_lock_release();
		check(pending,"a wake remains pending while shared reclaim is active");
		check(mm_reclaim_address_space(held,1,MM_RECLAIM_SWAP)==1,"reclaim safely evicts from a live shared address space");
		__atomic_store_n(&reclaim_workers_release,true,__ATOMIC_RELEASE);
		task_mm_reclaim_end(held);
		held=NULL;
	}
	task_wake(a);
	task_wake(b);
	join_a=task_join(a,NULL);
	join_b=task_join(b,NULL);
	if(c_started)join_c=task_join(c,NULL);
	else{
		join_c=EINVAL;
		task_free(c);
	}
	check(join_a==0&&join_b==0&&join_c==0,"shared-mm tasks resume and exit after reclaim");
	a=b=c=NULL;
	check(mm_copy_from_user(mm,&out,base,sizeof(out))==0&&out==in,"the pinned shared address space swaps back intact");
	out:
	if(held)task_mm_reclaim_end(held);
	__atomic_store_n(&reclaim_workers_release,true,__ATOMIC_RELEASE);
	if(a){
		task_wake(a);
		if(a->state!=TASK_NEW)task_join(a,NULL);
		else task_free(a);
	}
	if(b){
		task_wake(b);
		if(b->state!=TASK_NEW)task_join(b,NULL);
		else task_free(b);
	}
	if(c){
		task_wake(c);
		if(c->state!=TASK_NEW)task_join(c,NULL);
		else task_free(c);
	}
	if(mm)mm_unref(mm);
}

typedef struct sibling_reclaim{
	mm_struct*mm;
	task*sibling;
	bool refused;
	int before,after;
}sibling_reclaim;

/* Runs in the address space it asks to reclaim, as a thread allocating memory does. */
static int sibling_reclaim_worker(void*arg){
	sibling_reclaim*probe=arg;
	mm_struct*got;
	probe->before=probe->mm->refcnt;
	got=task_mm_reclaim_begin(probe->sibling);
	probe->refused=!got;
	if(got)task_mm_reclaim_end(got);
	probe->after=probe->mm->refcnt;
	/* Give back what was lost, so that a failure stays one failed check. */
	for(int lost=probe->after;lost<probe->before;lost++)mm_ref(probe->mm);
	return 0;
}

void test_sibling_mm_reclaim(void){
	sibling_reclaim probe={0};
	task*sibling=NULL,*caller=NULL;
	int joined=EINVAL;
	__atomic_store_n(&reclaim_workers_started[0],false,__ATOMIC_RELEASE);
	__atomic_store_n(&reclaim_workers_release,false,__ATOMIC_RELEASE);
	if(!(probe.mm=mm_new())||!(sibling=task_create_kernel_ex(
		"reclaim-sibling",mm_reclaim_test_worker,(void*)(uintptr_t)0,
		TASK_PRIORITY_DEFAULT,false
		))||!(caller=task_create_kernel_ex(
		"reclaim-caller",sibling_reclaim_worker,&probe,
		TASK_PRIORITY_DEFAULT,false
		))){
		check(false,"create two threads of one address space");
		goto out;
	}
	probe.sibling=sibling;
	sibling->mm=mm_ref(probe.mm),caller->mm=mm_ref(probe.mm);
	if(task_start(sibling)!=0){
		check(false,"start the thread reclaim is asked for");
		goto out;
	}
	selftest_wait_while(!__atomic_load_n(&reclaim_workers_started[0],__ATOMIC_ACQUIRE))task_yield();
	if(task_start(caller)==0){
		joined=task_join(caller,NULL);
		caller=NULL;
	}
	check(joined==0&&probe.refused,"reclaim refuses a sibling thread of the caller");
	check(joined==0&&probe.before==3&&probe.after==probe.before,
		"and leaves the references of their address space alone");
	out:
	__atomic_store_n(&reclaim_workers_release,true,__ATOMIC_RELEASE);
	if(caller)task_free(caller);
	if(sibling){
		task_wake(sibling);
		if(sibling->state!=TASK_NEW)task_join(sibling,NULL);
		else task_free(sibling);
	}
	if(probe.mm)mm_unref(probe.mm);
}

static page*find_owned_page(mm_struct*mm,uintn_t va){
	uintn_t pfn;
	for(pfn=mem_map_start_pfn;pfn<mem_map_end_pfn;pfn++){
		page*p=pfn_to_page(pfn);
		mm_struct*owner=NULL;
		uintn_t owner_va=0;
		if(page_owner_read(p,&owner,&owner_va)&&owner==mm&&owner_va==va)
			return p;
	}
	return NULL;
}

/* What a task asks of a group while another reclaims the address space with its pages. */
typedef struct group_reclaim{
	cgroup*cg;
	int(*ask)(cgroup*cg);
	bool done;
	int result;
}group_reclaim;

static int group_ask_page(cgroup*cg){
	(void)cg;
	return cgroup_memory_prepare(PAGE_SIZE);
}

static int group_ask_max(cgroup*cg){
	return cgroup_memory_set_max(cg,"0",1);
}

static int group_ask_reclaim(cgroup*cg){
	return cgroup_memory_reclaim_write(cg,"8192",4);
}

/* Whose address space group_ask_begin waits for. */
static task*group_begin_owner;

static int group_ask_begin(cgroup*cg){
	int error=0;
	mm_struct*mm=task_mm_reclaim_begin_wait(group_begin_owner,&error);
	(void)cg;
	if(!mm)return error;
	task_mm_reclaim_end(mm);
	return 0;
}

static int group_reclaim_worker(void*arg){
	group_reclaim*probe=arg;
	probe->result=probe->ask(probe->cg);
	__atomic_store_n(&probe->done,true,__ATOMIC_RELEASE);
	return 0;
}

static bool group_reclaim_settled(group_reclaim*probe,task*worker){
	bool asleep;
	sched_lock_acquire();
	asleep=worker->state==TASK_SLEEP&&!worker->oncpu;
	sched_lock_release();
	return asleep||__atomic_load_n(&probe->done,__ATOMIC_ACQUIRE);
}

/* Started in the group or outside it, and on return either done or asleep. */
static task*group_reclaim_start(group_reclaim*probe,int(*ask)(cgroup*cg),bool inside){
	cgroup_forked seen={0};
	task*worker=task_create_kernel_ex(
		"reclaim-group",group_reclaim_worker,probe,TASK_PRIORITY_DEFAULT,false
	);
	if(!worker)return NULL;
	probe->ask=ask,probe->done=false,probe->result=-1;
	if(!(worker->signals=signal_state_new())||
		(inside&&cgroup_task_fork_into(worker,probe->cg,&seen))||task_start(worker)){
		cgroup_forked_release(&seen);
		task_free(worker);
		return NULL;
	}
	if(inside)cgroup_task_started(worker,NULL,&seen);
	selftest_wait_while(!group_reclaim_settled(probe,worker))task_yield();
	return worker;
}

/* Whether it was asleep until this signal, which let it end. */
static bool group_reclaim_interrupt(group_reclaim*probe,task*worker){
	bool waited;
	if(!worker)return false;
	if((waited=!__atomic_load_n(&probe->done,__ATOMIC_ACQUIRE)))
		(void)signal_send(worker,SIGUSR1,SI_KERNEL,0);
	return task_join(worker,NULL)==0&&waited;
}

static uint64_t group_oom_events(cgroup*cg){
	char text[128],*at;
	if(cgroup_memory_text(cg,CGROUP_MEMORY_EVENTS,text,sizeof(text))||
		!(at=strstr(text,"\noom ")))return UINT64_MAX;
	return strtoull(at+5,NULL,10);
}

void test_group_reclaim_wait(void){
	const uintn_t base=0x38c00000;
	group_reclaim probe={0};
	mm_struct*mm=NULL,*held=NULL;
	task*owner=NULL,*worker;
	char text[32]="";
	unsigned char in=0x6d;
	uint64_t oom;
	bool enabled,waited,removed=false;
	__atomic_store_n(&reclaim_workers_started[0],false,__ATOMIC_RELEASE);
	__atomic_store_n(&reclaim_workers_release,false,__ATOMIC_RELEASE);
	enabled=!cgroup_cpuset_text(&cgroup_root,CGROUP_CPUSET_SUBTREE,text,sizeof(text))&&
		strstr(text,"memory");
	if((!enabled&&cgroup_cpuset_set(&cgroup_root,CGROUP_CPUSET_SUBTREE,"+memory",7,NULL))||
		cgroup_mkdir(&cgroup_root,"mm-selftest",&probe.cg,NULL)||
		!(mm=mm_new())||mm_map_area(
		mm,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0
	)!=0||!(owner=task_create_kernel_ex(
		"reclaim-owner",mm_reclaim_test_worker,(void*)(uintptr_t)0,
		TASK_PRIORITY_DEFAULT,false
		))){
		check(false,"create a group and an address space for its pages");
		goto out;
	}
	owner->mm=mm_ref(mm);
	for(size_t i=0;i<2;i++)
		if(mm_write_user(mm,base+i*PAGE_SIZE,&in,sizeof(in))!=0||
			cgroup_memory_charge_page_to(
			find_owned_page(mm,base+i*PAGE_SIZE),CGROUP_MEMORY_ANON,probe.cg)){
			check(false,"charge two pages to the group");
			goto out;
		}
	if(cgroup_memory_set_max(probe.cg,"8192",4)||task_start(owner)!=0){
		check(false,"limit the group to what it has");
		goto out;
	}
	selftest_wait_while(!__atomic_load_n(&reclaim_workers_started[0],__ATOMIC_ACQUIRE))task_yield();
	selftest_wait_while(!(held=task_mm_reclaim_begin(owner)))task_yield();
	group_begin_owner=owner;
	waited=group_reclaim_interrupt(&probe,group_reclaim_start(&probe,group_ask_begin,false));
	check(waited&&probe.result==EINTR,"a wait for another reclaim says that a signal ended it");
	oom=group_oom_events(probe.cg);
	worker=group_reclaim_start(&probe,group_ask_page,true);
	waited=group_reclaim_interrupt(&probe,worker);
	check(worker&&!waited&&probe.result==ENOMEM,
		"a fault does not wait for another reclaim of its group");
	waited=group_reclaim_interrupt(&probe,group_reclaim_start(&probe,group_ask_reclaim,false));
	check(waited&&probe.result==EINTR,"a signal ends a memory.reclaim that waits for another");
	waited=group_reclaim_interrupt(&probe,group_reclaim_start(&probe,group_ask_max,false));
	check(waited&&!probe.result&&
		!cgroup_memory_text(probe.cg,CGROUP_MEMORY_MAX,text,sizeof(text))&&!strcmp(text,"0\n"),
		"a signal ends a lower memory.max that waits, and the limit stays");
	check(oom!=UINT64_MAX&&group_oom_events(probe.cg)==oom,"and none of them comes to an OOM");
	(void)cgroup_memory_set_max(probe.cg,"max",3);
	worker=group_reclaim_start(&probe,group_ask_reclaim,false);
	waited=worker&&!__atomic_load_n(&probe.done,__ATOMIC_ACQUIRE);
	removed=!cgroup_rmdir(probe.cg,NULL);
	task_mm_reclaim_end(held);
	held=NULL;
	if(worker)task_join(worker,NULL);
	check(waited&&removed&&probe.result==EAGAIN&&!mm->swapped_pages,
		"memory.reclaim ends once its group is removed, and leaves the pages");
	out:
	if(held)task_mm_reclaim_end(held);
	__atomic_store_n(&reclaim_workers_release,true,__ATOMIC_RELEASE);
	if(owner){
		task_wake(owner);
		if(owner->state!=TASK_NEW)task_join(owner,NULL);
		else task_free(owner);
	}
	if(mm)mm_unref(mm);
	if(probe.cg&&!removed)(void)cgroup_rmdir(probe.cg,NULL);
	cgroup_put(probe.cg);
	if(!enabled)(void)cgroup_cpuset_set(&cgroup_root,CGROUP_CPUSET_SUBTREE,"-memory",7,NULL);
}

/* A task running with an address space of its own, whose one page is charged to cg. */
static task*group_owner_start(cgroup*cg,unsigned slot,mm_struct**out){
	const uintn_t base=0x38c00000;
	const unsigned char in=0x6d;
	mm_struct*mm=mm_new();
	task*owner=NULL;
	__atomic_store_n(&reclaim_workers_started[slot],false,__ATOMIC_RELEASE);
	if(!mm)return NULL;
	if(mm_map_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)||
		mm_write_user(mm,base,&in,sizeof(in))||
		cgroup_memory_charge_page_to(find_owned_page(mm,base),CGROUP_MEMORY_ANON,cg)||
		!(owner=task_create_kernel_ex(
		"reclaim-owner",mm_reclaim_test_worker,(void*)(uintptr_t)slot,
		TASK_PRIORITY_DEFAULT,false
		)))goto fail;
	owner->mm=mm_ref(mm);
	if(task_start(owner))goto fail;
	selftest_wait_while(!__atomic_load_n(&reclaim_workers_started[slot],__ATOMIC_ACQUIRE))task_yield();
	*out=mm;
	return owner;
	fail:
	if(owner)task_free(owner);
	mm_unref(mm);
	return NULL;
}

/*
 * A pass asks each owner for file pages, then each again to swap, and waits
 * for one that is held: holding them in turn stops it with one page swapped.
 */
void test_group_reclaim_removed(void){
	group_reclaim probe={0};
	mm_struct*mm[2]={NULL,NULL},*held[2]={NULL,NULL};
	task*owner[2]={NULL,NULL},*worker=NULL;
	char text[32]="";
	bool enabled,taken=false,removed=false;
	__atomic_store_n(&reclaim_workers_release,false,__ATOMIC_RELEASE);
	enabled=!cgroup_cpuset_text(&cgroup_root,CGROUP_CPUSET_SUBTREE,text,sizeof(text))&&
		strstr(text,"memory");
	if((!enabled&&cgroup_cpuset_set(&cgroup_root,CGROUP_CPUSET_SUBTREE,"+memory",7,NULL))||
		cgroup_mkdir(&cgroup_root,"mm-selftest",&probe.cg,NULL)||
		!(owner[0]=group_owner_start(probe.cg,0,&mm[0]))||
		!(owner[1]=group_owner_start(probe.cg,1,&mm[1]))){
		check(false,"create a group with pages of two address spaces");
		goto out;
	}
	selftest_wait_while(!(held[1]=task_mm_reclaim_begin(owner[1])))task_yield();
	if(!(worker=group_reclaim_start(&probe,group_ask_reclaim,false))){
		check(false,"start a memory.reclaim for both pages");
		goto out;
	}
	selftest_wait_while(!(held[0]=task_mm_reclaim_begin(owner[0])))task_yield();
	task_mm_reclaim_end(held[1]);
	held[1]=NULL;
	selftest_wait_while(!group_reclaim_settled(&probe,worker))task_yield();
	selftest_wait_while(!(held[1]=task_mm_reclaim_begin(owner[1])))task_yield();
	task_mm_reclaim_end(held[0]);
	held[0]=NULL;
	selftest_wait_while(!group_reclaim_settled(&probe,worker))task_yield();
	taken=mm[0]->swapped_pages==1&&!__atomic_load_n(&probe.done,__ATOMIC_ACQUIRE);
	removed=!cgroup_rmdir(probe.cg,NULL);
	task_mm_reclaim_end(held[1]);
	held[1]=NULL;
	task_join(worker,NULL);
	check(taken&&removed&&probe.result==EAGAIN&&!mm[1]->swapped_pages,
		"a group removed after one of two pages gives EAGAIN and keeps the other");
	out:
	__atomic_store_n(&reclaim_workers_release,true,__ATOMIC_RELEASE);
	for(size_t i=0;i<2;i++){
		if(held[i])task_mm_reclaim_end(held[i]);
		if(!owner[i])continue;
		task_wake(owner[i]);
		task_join(owner[i],NULL);
		mm_unref(mm[i]);
	}
	if(probe.cg&&!removed)(void)cgroup_rmdir(probe.cg,NULL);
	cgroup_put(probe.cg);
	if(!enabled)(void)cgroup_cpuset_set(&cgroup_root,CGROUP_CPUSET_SUBTREE,"-memory",7,NULL);
}

void test_swap_reclaim(void){
	mm_struct*parent=NULL,*child=NULL;
	page*resident=NULL;
	uintn_t base=0x39000000;
	unsigned char in[32],out[32];
	size_t i,swap_before=mm_swap_used();
	bool isolated=false,returned;
	for(i=0;i<sizeof(in);i++)in[i]=(unsigned char)(0x80+i);
	if(!(parent=mm_new())||mm_map_area(
		parent,base,2*PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0
	)!=0||mm_write_user(parent,base,in,sizeof(in))!=0||
		mm_write_user(parent,base+PAGE_SIZE,in,sizeof(in))!=0){
		check(false,"create anonymous pages for swap reclaim");
		goto out;
	}
	/* Keep the evicted PFN free until its allocator state is checked. */
	if(!(resident=find_owned_page(parent,base))||
		!(isolated=test_block_isolate(resident,0))){
		check(false,"isolate the resident page for swap reclaim");
		goto out;
	}
	check(mm_reclaim_address_space(parent,1,MM_RECLAIM_SWAP)==1,"anonymous reclaim swaps one resident page");
	check(parent->mapped_pages==1&&parent->swapped_pages==1,"swap-out updates resident and swapped accounting");
	returned=test_block_returned(resident,0);
	if(!test_block_release(resident,0))returned=false;
	isolated=false;
	check(returned,"swap-out returns a physical page");
	check(mm_swap_used()==swap_before+1,"the bounded swap backend accounts its slot");
	if(!(child=mm_clone(parent))){
		check(false,"clone an address space containing a swapped page");
		goto out;
	}
	memzero(out,sizeof(out));
	check(mm_copy_from_user(child,out,base,sizeof(out))==0&&!memcmp(in,out,sizeof(in)),"a cloned swapped page restores with exact contents");
	memzero(out,sizeof(out));
	check(mm_copy_from_user(parent,out,base,sizeof(out))==0&&!memcmp(in,out,sizeof(in)),"the original swapped page restores independently");
	check(parent->swapped_pages==0&&child->swapped_pages==0,"swap-in clears per-mm accounting");
	out:
	if(isolated)(void)test_block_release(resident,0);
	if(child)mm_unref(child);
	if(parent)mm_unref(parent);
	check(mm_swap_used()==swap_before,"address-space teardown releases swap slots");
}

void test_swap_remap_and_rollback(void){
	mm_struct*mm=NULL,*filler=NULL;
	page*resident;
	uintn_t base=0x3c000000,moved=0;
	unsigned char in[32],out[32];
	size_t i,filled=0,used_before=mm_swap_used(),free_before;
	for(i=0;i<sizeof(in);i++)in[i]=(unsigned char)(0xc0+i);
	if(!(mm=mm_new())||mm_map_area(
		mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0
	)!=0||mm_map_area(
		mm,base+PAGE_SIZE,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0
	)!=0||mm_write_user(mm,base,in,sizeof(in))!=0){
		check(false,"create an anonymous page for swap remap");
		goto out;
	}
	check(mm_reclaim_address_space(mm,1,MM_RECLAIM_SWAP)==1,"swap remap starts with one evicted page");
	moved=mm_remap_area(mm,base,PAGE_SIZE,2*PAGE_SIZE,true);
	check(
		moved&&moved!=base&&mm_swap_contains(mm,moved)&&!mm_swap_contains(mm,base)&&mm->swapped_pages==1,
		"moving a VMA relocates its swap entry and accounting"
	);
	memzero(out,sizeof(out));
	check(moved&&mm_copy_from_user(mm,out,moved,sizeof(out))==0&&!memcmp(in,out,sizeof(in)),"a relocated swap entry restores exact contents");
	check(
		moved&&mm_reclaim_address_space(mm,1,MM_RECLAIM_SWAP)==1&&mm_unmap_area(mm,moved,2*PAGE_SIZE)==0&&
		mm->swapped_pages==0&&!mm_swap_contains(mm,moved),
		"unmapping an evicted VMA releases its swap entry"
	);

	/* Fill the bounded backend, then prove failed eviction changes nothing. */
	filler=mm_new();
	if(!filler||mm_write_user(mm,base+PAGE_SIZE,in,sizeof(in))!=0||!(resident=find_owned_page(mm,base+PAGE_SIZE))){
		check(false,"prepare a resident page for full-swap rollback");
		goto out;
	}
	for(i=mm_swap_used();i<mm_swap_capacity();i++){
		if(mm_swap_store(
			filler,VIRT_USER_START+filled*PAGE_SIZE,page_to_virt(resident)
		)!=0)break;
		filled++;
	}
	check(mm_swap_used()==mm_swap_capacity(),"fill the bounded swap backend");
	free_before=mm_page_free_count();
	check(
		mm_reclaim_address_space(mm,1,MM_RECLAIM_SWAP)==0&&mm->mapped_pages==1&&mm->swapped_pages==0&&
		mm_page_free_count()==free_before,
		"full swap leaves the resident mapping and accounting intact"
	);
	out:
	if(filler)mm_unref(filler);
	if(mm)mm_unref(mm);
	check(mm_swap_used()==used_before,"swap rollback test releases every slot");
}

typedef struct private_external_file{
	page*source;
	size_t size;
}private_external_file;

static int private_external_read(
	file*fo,void*buff,size_t to_read,size_t*reads,off_t*pos
){
	private_external_file*storage=fo->private;
	size_t count;
	if(!storage||!storage->source||!pos||*pos<0||(size_t)*pos>=storage->size){
		if(reads)*reads=0;
		return 0;
	}
	count=MIN(to_read,storage->size-(size_t)*pos);
	memcpy(buff,(uint8_t*)page_to_virt(storage->source)+(size_t)*pos,count);
	*pos+=(off_t)count;
	if(reads)*reads=count;
	return 0;
}

static int private_external_size(file*fo,size_t*size){
	private_external_file*storage=fo->private;
	if(!storage||!storage->source)return EINVAL;
	*size=storage->size;
	return 0;
}

static int private_external_close(file*fo){
	(void)fo;
	return 0;
}

static const file_operations private_external_ops={
	.read=private_external_read,
	.get_size=private_external_size,
	.close=private_external_close,
};

void test_private_external_file_reclaim(void){
	private_external_file storage={0};
	file*fo=NULL;
	mm_struct*mm=NULL,*pin_mm=NULL;
	mm_user_pages*pin=NULL;
	uintn_t base=0x3a200000;
	uintn_t pin_base=0x3a240000;
	uint8_t initial=0x5a,updated=0xa5,readback=0;
	uint8_t level=0;
	table_desc*entry;
	page*resident;
	storage.source=alloc_page();
	fo=file_new();
	mm=mm_new();
	if(!storage.source||!fo||!mm){
		check(false,"create a private map-less file reclaim fixture");
		goto out;
	}
	memset(page_to_virt(storage.source),0,PAGE_SIZE);
	*(uint8_t*)page_to_virt(storage.source)=initial;
	storage.size=PAGE_SIZE;
	fo->type=FILE_CHAR,fo->flags=FILE_RW,fo->ops=&private_external_ops,
		fo->private=&storage;
	check(!mm_map_area(mm,base,PAGE_SIZE,VM_READ,VM_PRIVATE,fo,0),
		"map a private file without f_mapping");
	check(!mm_copy_from_user(mm,&readback,base,sizeof(readback))&&
		readback==initial,
		"fault the map-less private file page from its read callback");
	entry=mmu_lookup_map_in(mm->root,base,&level);
	resident=entry&&entry->valid&&level==MMU_LAST_LEVEL?
		phys_to_page(ADDR_FROM_PAGE(entry->page)):NULL;
	check(resident&&page_ref_read(resident)==1&&
		!has_bit(resident->flags,PAGE_FLAG_PRIVATE_FILE_DIRTY)&&
		mm->rss_file_pages==1&&mm->rss_anon_pages==0,
		"a clean private map-less file page starts as file RSS");
	check(!mm_protect_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE),
		"mprotect grants write to a map-less private file page");
	check(resident&&has_bit(resident->flags,PAGE_FLAG_PRIVATE_FILE_DIRTY)&&
		mm->rss_file_pages==0&&mm->rss_anon_pages==1,
		"mprotect write marks a sole-owner map-less private page dirty");
	check(!mm_write_user(mm,base,&updated,sizeof(updated)),
		"write the map-less private file page without a fault");
	check(!mm_protect_area(mm,base,PAGE_SIZE,VM_READ),
		"protect the map-less private file page read-only");
	check(mm_reclaim_address_space(mm,1,MM_RECLAIM_FILE)==0,
		"reclaim retains a dirty map-less private file page");
	readback=0;
	check(!mm_copy_from_user(mm,&readback,base,sizeof(readback))&&
		readback==updated,
		"map-less private file data survives reclaim");
	pin_mm=mm_new();
	if(!pin_mm){
		check(false,"create a read-pinned map-less private file fixture");
		goto out;
	}
	check(!mm_map_area(pin_mm,pin_base,PAGE_SIZE,VM_READ,VM_PRIVATE,fo,0),
		"map a private file page for the read pin");
	readback=0;
	check(!mm_copy_from_user(pin_mm,&readback,pin_base,sizeof(readback))&&
		readback==initial,
		"fault the read-pinned map-less private file page");
	entry=mmu_lookup_map_in(pin_mm->root,pin_base,&level);
	resident=entry&&entry->valid&&level==MMU_LAST_LEVEL?
		phys_to_page(ADDR_FROM_PAGE(entry->page)):NULL;
	check(resident&&page_ref_read(resident)==1&&
		!has_bit(resident->flags,PAGE_FLAG_PRIVATE_FILE_DIRTY)&&
		pin_mm->rss_file_pages==1&&pin_mm->rss_anon_pages==0,
		"read-pinned map-less file page starts clean as file RSS");
	pin=mm_user_pages_pin(pin_mm,pin_base,PAGE_SIZE,MM_PIN_READ);
	check(pin!=NULL,"pin the map-less private file page for read");
	check(resident&&page_ref_read(resident)==2,
		"a read pin adds a second reference to the map-less file page");
	check(!mm_protect_area(pin_mm,pin_base,PAGE_SIZE,VM_READ|VM_WRITE),
		"mprotect grants write while a read pin holds the page");
	check(resident&&has_bit(resident->flags,PAGE_FLAG_PRIVATE_FILE_DIRTY)&&
		pin_mm->rss_file_pages==0&&pin_mm->rss_anon_pages==1,
		"mprotect write marks a read-pinned map-less file page dirty");
	if(pin){mm_user_pages_unref(pin);pin=NULL;}
	check(resident&&page_ref_read(resident)==1,
		"releasing the read pin leaves the mapping owning the page");
	check(!mm_write_user(pin_mm,pin_base,&updated,sizeof(updated)),
		"write the read-pinned map-less private file page");
	check(!mm_protect_area(pin_mm,pin_base,PAGE_SIZE,VM_READ),
		"protect the written read-pinned page read-only");
	check(mm_reclaim_address_space(pin_mm,1,MM_RECLAIM_FILE)==0,
		"reclaim retains the read-pinned map-less private file page");
	readback=0;
	check(!mm_copy_from_user(pin_mm,&readback,pin_base,sizeof(readback))&&
		readback==updated&&pin_mm->rss_anon_pages==1&&
		pin_mm->rss_file_pages==0,
		"read-pinned map-less private file data and RSS survive reclaim");
out:
	if(pin)mm_user_pages_unref(pin);
	if(pin_mm)mm_unref(pin_mm);
	if(mm)mm_unref(mm);
	if(fo)file_unref(fo);
	if(storage.source)free_page(storage.source);
}

void test_sole_owner_cow_write(void){
	private_external_file storage={0};
	file*fo=NULL;
	mm_struct*mm=NULL,*clone=NULL;
	uintn_t base=0x3a300000;
	uint8_t initial=0x33,updated=0xcc,readback=0;
	uint8_t level=0;
	table_desc*entry;
	page*before_page,*after_page;
	storage.source=alloc_page();
	fo=file_new();
	mm=mm_new();
	if(!storage.source||!fo||!mm){
		check(false,"create a sole-owner copy-on-write fixture");
		goto out;
	}
	memset(page_to_virt(storage.source),0,PAGE_SIZE);
	*(uint8_t*)page_to_virt(storage.source)=initial;
	storage.size=PAGE_SIZE;
	fo->type=FILE_CHAR,fo->flags=FILE_RW,fo->ops=&private_external_ops,
		fo->private=&storage;
	check(!mm_map_area(mm,base,PAGE_SIZE,VM_READ,VM_PRIVATE,fo,0),
		"map a private file without f_mapping for sole-owner write");
	check(!mm_copy_from_user(mm,&readback,base,sizeof(readback))&&
		readback==initial,
		"populate a clean private file page before cloning");
	entry=mmu_lookup_map_in(mm->root,base,&level);
	before_page=entry&&entry->valid&&level==MMU_LAST_LEVEL?
		phys_to_page(ADDR_FROM_PAGE(entry->page)):NULL;
	check(before_page&&page_ref_read(before_page)==1,
		"private file page starts with a single reference");
	clone=mm_clone(mm);
	check(clone!=NULL,"clone the private file mapping for copy-on-write");
	if(clone){
		mm_unref(clone);
		clone=NULL;
	}
	entry=mmu_lookup_map_in(mm->root,base,&level);
	before_page=entry&&entry->valid&&level==MMU_LAST_LEVEL?
		phys_to_page(ADDR_FROM_PAGE(entry->page)):NULL;
	check(before_page&&page_ref_read(before_page)==1&&
		!mmu_leaf_writable(entry)&&
		!has_bit(before_page->flags,PAGE_FLAG_PRIVATE_FILE_DIRTY),
		"after the clone is gone the private page is sole-owned and clean");
	check(!mm_protect_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE),
		"make the sole-owner copy-on-write mapping writable");
	check(before_page&&!has_bit(before_page->flags,PAGE_FLAG_PRIVATE_FILE_DIRTY)&&
		mm->rss_file_pages==1&&mm->rss_anon_pages==0,
		"write permission defers copy-on-write classification to the fault");
	check(!mm_write_user(mm,base,&updated,sizeof(updated)),
		"write the sole-owner copy-on-write page");
	entry=mmu_lookup_map_in(mm->root,base,&level);
	after_page=entry&&entry->valid&&level==MMU_LAST_LEVEL?
		phys_to_page(ADDR_FROM_PAGE(entry->page)):NULL;
	check(after_page&&after_page==before_page&&mmu_leaf_writable(entry)&&
		has_bit(after_page->flags,PAGE_FLAG_PRIVATE_FILE_DIRTY)&&
		mm->rss_anon_pages==1&&mm->rss_file_pages==0,
		"sole-owner write restores write access and moves RSS to anon");
	check(!mm_protect_area(mm,base,PAGE_SIZE,VM_READ),
		"protect the sole-owner written page read-only");
	check(mm_reclaim_address_space(mm,1,MM_RECLAIM_FILE)==0,
		"reclaim retains a sole-owner written private file page");
	readback=0;
	check(!mm_copy_from_user(mm,&readback,base,sizeof(readback))&&
		readback==updated,
		"sole-owner copy-on-write data survives reclaim");
out:
	if(clone)mm_unref(clone);
	if(mm)mm_unref(mm);
	if(fo)file_unref(fo);
	if(storage.source)free_page(storage.source);
}

void test_file_reclaim(void){
	mm_struct*mm=NULL,*clone=NULL;
	file*fo=NULL;
	uintn_t base=0x3a000000;
	unsigned char before[32],after[32];
	unsigned char dirty;
	int r;

	if (file_open(NULL, &fo, "/usr/bin/esysmgr", FILE_READ) != 0) {
		check(false, "open a private file mapping for reclaim");
		goto out;
	}
	mm = mm_new();
	if (!mm) {
		check(false, "create a private file mapping for reclaim");
		goto out;
	}
	r = mm_map_area(mm, base, PAGE_SIZE, VM_READ, VM_PRIVATE, fo, 0);
	if (!r)
		r = mm_copy_from_user(mm, before, base, sizeof(before));
	if (r != 0) {
		check(false, "create a writable private file mapping for reclaim");
		goto out;
	}
	check(mm_reclaim_address_space(mm, 1, MM_RECLAIM_FILE) == 1,
	      "reclaim drops a clean private file page");
	check(mm->mapped_pages == 0, "file reclaim updates resident accounting");
	check(mm->hiwater_rss >= 1,
		"file reclaim retains RSS high-water after page retirement");
	memzero(after, sizeof(after));
	r = mm_copy_from_user(mm, after, base, sizeof(after));
	check(r == 0 && !memcmp(before, after, sizeof(before)),
	      "clean private file data refaults intact");
	check(!mm_lock_area(mm, base, PAGE_SIZE, true, true), "lock the file page");
	check(mm_reclaim_address_space(mm, 1, MM_RECLAIM_FILE) == 0,
	      "reclaim skips an mlocked mapping");
	check(!mm_lock_area(mm, base, PAGE_SIZE, false, false), "unlock the page");
	check(mm_reclaim_address_space(mm, 1, MM_RECLAIM_FILE) == 1,
		"reclaim drops the unlocked clean file page");
	memzero(after, sizeof(after));
	r = mm_copy_from_user(mm, after, base, sizeof(after));
	check(r == 0 && !memcmp(before, after, sizeof(before)),
		"unlocked clean private file data refaults intact");
	{
		protect_balance_probe probe={0};
		mm_notifier notifier={
			.ops=&protect_balance_ops,.private=&probe,
			.start=base,.end=base+PAGE_SIZE,
		};
		clone=mm_clone(mm);
		check(clone!=NULL,
			"share a resident private file page before mprotect");
		if(clone){
			uint8_t level=0;
			table_desc*entry=mmu_lookup_map_in(mm->root,base,&level);
			page*before_page=entry&&entry->valid&&level==MMU_LAST_LEVEL?
				phys_to_page(ADDR_FROM_PAGE(entry->page)):NULL;
			check(before_page&&page_ref_read(before_page)>1,
				"private file page stays shared before mprotect");
			int notify_error=mm_notifier_register(mm,&notifier);
			check(!notify_error,"register a private-file protection observer");
			if(!notify_error){
				int protect_error=mm_protect_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE);
				entry=mmu_lookup_map_in(mm->root,base,&level);
				page*after_page=entry&&entry->valid&&level==MMU_LAST_LEVEL?
					phys_to_page(ADDR_FROM_PAGE(entry->page)):NULL;
				check(!protect_error&&probe.starts==1&&probe.ends==1&&
					after_page&&after_page==before_page&&page_ref_read(after_page)>1,
					"private-file mprotect balances invalidation and keeps the page shared");
				mm_notifier_unregister(&notifier);
			}
		}
		if(clone){mm_unref(clone);clone=NULL;}
	}
	dirty = before[0] ^ 0xff;
	check(!mm_protect_area(mm, base, PAGE_SIZE, VM_READ | VM_WRITE),
	      "enable writes to the private file page");
	check(!mm_write_user(mm, base, &dirty, sizeof(dirty)),
	      "write the private file page");
	check(!mm_protect_area(mm, base, PAGE_SIZE, VM_READ),
	      "protect the private file page read-only");
	check(mm_reclaim_address_space(mm, 1, MM_RECLAIM_FILE) == 0,
	      "reclaim retains a dirty private page");
	after[0] = 0;
	r = mm_copy_from_user(mm, after, base, sizeof(dirty));
	check(r == 0 && after[0] == dirty, "private file data survives reclaim");
	out:
	if(fo)file_unref(fo);
	if(mm)mm_unref(mm);
}

void test_shared_file_mapping(void){
	mm_struct*mm=NULL;
	file*fo=NULL,*writer=NULL;
	uintn_t base=0x3a100000;
	unsigned char initial=0x2a,updated=0x7c,tail=0x91,replaced=0x34,
		grown=0xa6,readback=0;
	if(file_open(
		NULL,&fo,"/dev/mm-shared-map-test",FILE_RW|FILE_CREATE|FILE_EXCL
	)!=0||file_truncate(fo,PAGE_SIZE+1)!=0||
		file_write(fo,&initial,sizeof(initial),NULL)!=0||!(mm=mm_new())||
		file_open(NULL,&writer,"/dev/mm-shared-map-test",FILE_RW)!=0||
		mm_map_area(mm,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0)!=0){
		check(false,"create a shared file mapping");
		goto out;
	}
	check(mm_copy_to_user(mm,base,&updated,sizeof(updated))==0,"write through a shared file mapping");
	check(file_pread(fo,0,&readback,sizeof(readback))==0&&readback==updated,"a shared mapped write reaches the backing file without a copy");
	check(
		mm_copy_to_user(mm,base+PAGE_SIZE,&tail,sizeof(tail))==0&&file_pread(fo,PAGE_SIZE,&readback,sizeof(readback))==0&&readback==tail,
		"a shared mapping aliases its partial final file page"
	);
	check(!file_pwrite(writer,0,&replaced,sizeof(replaced)),
		"an external tmpfs write retires the mapped folio");
	readback=0;
	check(!mm_copy_from_user(mm,&readback,base,sizeof(readback))&&readback==replaced,
		"a shared mapping refaults bytes written through another handle");
	check(!file_truncate(fo,2*PAGE_SIZE)&&
		!file_pwrite(writer,PAGE_SIZE+100,&grown,sizeof(grown)),
		"extend and write the shared mapping's second page");
	check(!file_truncate(fo,PAGE_SIZE+1),
		"truncate the shared mapping back to a partial final page");
	check(!mm_unmap_area(mm,base,2*PAGE_SIZE)&&
		!mm_map_area(mm,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0),
		"remap the shared range after the partial truncate");
	readback=0xff;
	check(!mm_copy_from_user(mm,&readback,base+PAGE_SIZE+1,sizeof(readback))&&!readback,
		"a direct shared fault zeroes the partial-page tail after truncate");
	check(!file_truncate(fo,2*PAGE_SIZE)&&
		!file_pwrite(writer,PAGE_SIZE+2,&grown,sizeof(grown))&&
		!mm_unmap_area(mm,base,2*PAGE_SIZE)&&
		!mm_map_area(mm,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0),
		"an external write grows the direct shared mapping");
	readback=0;
	check(!mm_copy_from_user(mm,&readback,base+PAGE_SIZE+2,sizeof(readback))&&readback==grown,
		"a regrown direct mapping refaults new bytes instead of stale folios");
	out:
	if(mm)mm_unref(mm);
	if(writer)file_unref(writer);
	if(fo){
		(void)file_remove(fo);
		file_unref(fo);
	}
}

struct managed_file_fixture{
	struct address_space mapping;
	uint8_t value;
};

static int managed_file_read_folio(struct address_space*m,folio*f){
	struct managed_file_fixture*fixture=m?m->private:NULL;
	if(!fixture||!f)return EINVAL;
	memset(page_to_virt(f),fixture->value,PAGE_SIZE);
	return 0;
}

static const struct address_space_operations managed_file_aops={
	.read_folio=managed_file_read_folio,
};

void test_managed_file_mapping(void){
	struct managed_file_fixture fixture={.value=0x5d};
	file*fo=NULL;
	mm_struct*mm=NULL;
	uintn_t base=0x3a380000;
	unsigned char readback=0;
	filemap_init(&fixture.mapping,&managed_file_aops,PAGE_SIZE);
	fixture.mapping.private=&fixture;
	fo=file_new();
	if(fo){
		fo->flags=FILE_READ;
		fo->f_mapping=&fixture.mapping;
	}
	if(!fo||!(mm=mm_new())||mm_map_area(mm,base,PAGE_SIZE,VM_READ,
		VM_PRIVATE,fo,0)!=0){
		check(false,"create a managed page-cache file mapping");
		goto out;
	}
	check(!mm_copy_from_user(mm,&readback,base,sizeof(readback))&&
		readback==fixture.value,
		"a private VMA faults through the managed file-map path");
	check(!mm_unmap_area(mm,base,PAGE_SIZE)&&
		!mm_map_area(mm,base,PAGE_SIZE,VM_READ,VM_PRIVATE,fo,0)&&
		!mm_copy_from_user(mm,&readback,base,sizeof(readback)),
		"a second private VMA faults through the managed file-map path");
	check(!filemap_truncate(&fixture.mapping,0)&&
		mm_copy_from_user(mm,&readback,base,sizeof(readback))!=0,
		"managed reverse-map invalidation removes a truncated PTE");
	out:
	if(mm)mm_unref(mm);
	if(fo)file_unref(fo);
	filemap_destroy(&fixture.mapping);
}

void test_readonly_shared_managed_file(void){
	struct managed_file_fixture fixture={.value=0x4d};
	mm_struct*mm=NULL;
	file*fo=NULL;
	uintn_t base=0x3a3a0000;
	filemap_init(&fixture.mapping,&managed_file_aops,PAGE_SIZE);
	fixture.mapping.private=&fixture;
	fo=file_new();
	if(fo){
		fo->flags=FILE_READ;
		fo->f_mapping=&fixture.mapping;
	}
	if(!fo||!(mm=mm_new())||mm_map_area(mm,base,PAGE_SIZE,VM_READ,VM_SHARED,
		fo,0)!=0){
		check(false,"create a read-only shared managed file mapping");
		goto out;
	}
	check(!mm_unmap_area(mm,base,PAGE_SIZE)&&
		!mm_map_area(mm,base,PAGE_SIZE,VM_READ,VM_SHARED,fo,0)&&
		!mm_populate_area(mm,base,PAGE_SIZE),
		"mlock populates an unfaulted read-only shared file page");
	out:
	if(mm)mm_unref(mm);
	if(fo)file_unref(fo);
	filemap_destroy(&fixture.mapping);
}

struct direct_write_race{
	file*writer;
	mm_struct*mm;
	uintn_t address;
	uint8_t value;
	completion*fault_started;
	int write_result;
	int fault_result;
	volatile bool fault_done;
};

static int direct_write_worker(void*arg){
	struct direct_write_race*r=arg;
	r->write_result=file_pwrite(r->writer,PAGE_SIZE+1,&r->value,1);
	return r->write_result;
}

static int direct_fault_worker(void*arg){
	struct direct_write_race*r=arg;
	task*current=task_current();
	bool attached=false;
	if(r->fault_started)complete(r->fault_started);
	if(!current){
		r->fault_result=EFAULT;
		return r->fault_result;
	}
	mm_test_attach(current,mm_ref(r->mm));
	attached=true;
	fault_info fi={.addr=r->address+PAGE_SIZE+1,
		.kind=FAULT_TRANSLATION,.user=true};
	r->fault_result=mm_user_fault(&fi)?0:EFAULT;
	if(!r->fault_result)
		r->fault_result=mm_copy_from_user(r->mm,&r->value,
			r->address+PAGE_SIZE+1,1);
	if(attached){
		mm_test_attach(current,NULL);
		mm_unref(r->mm);
	}
	r->fault_done=true;
	return r->fault_result;
}

static void direct_write_publication_case(file*fo,file*writer,uintn_t base){
	struct direct_write_race race={.writer=writer,.value=0xa7};
	completion entered=completion_initiator("direct-write-entered");
	completion release=completion_initiator("direct-write-release");
	completion fault_started=completion_initiator("direct-fault-started");
	task*write_task=NULL,*fault_task=NULL;
	int write_code=-1,fault_code=-1,join_error=0;
	bool released=false;
	race.address=base;
	race.mm=mm_new();
	race.fault_started=&fault_started;
	if(!race.mm||file_truncate(fo,2*PAGE_SIZE)||
		mm_map_area(race.mm,base,2*PAGE_SIZE,VM_READ,VM_SHARED,fo,0)!=0){
		check(false,"create a direct write publication mapping");
		goto out;
	}
	filemap_test_set_write_hooks(&entered,&release);
	write_task=task_create_kernel_ex("direct-write",direct_write_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(!write_task||task_start(write_task)!=0){
		check(false,"start a direct write publication worker");
		goto out;
	}
	if(selftest_completion_wait(&entered,"direct write reaches publication",
		__FILE__,__LINE__)){
		check(false,"wait for direct write publication");
		goto out;
	}
	fault_task=task_create_kernel_ex("direct-fault",direct_fault_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(!fault_task||task_start(fault_task)!=0){
		check(false,"start a direct fault publication worker");
		goto out;
	}
	if(selftest_completion_wait(&fault_started,"direct fault starts",
		__FILE__,__LINE__)){
		check(false,"wait for direct fault start");
		goto out;
	}
	for(unsigned i=0;i<1024&&!race.fault_done;i++)task_yield();
	check(!race.fault_done,"a direct fault waits for atomic write publication");
	complete(&release);
	released=true;
	filemap_test_set_write_hooks(NULL,NULL);
	if(write_task){
		join_error|=task_join(write_task,&write_code);
		write_task=NULL;
	}
	if(fault_task){
		join_error|=task_join(fault_task,&fault_code);
		fault_task=NULL;
	}
	log_info("direct publication results write=%d fault=%d done=%d join=%d",
		write_code,fault_code,race.fault_done,join_error);
	check(!join_error&&!write_code&&!fault_code&&race.value==0xa7,
		"a direct fault sees bytes after atomic write publication");
out:
	filemap_test_set_write_hooks(NULL,NULL);
	if(!released)complete(&release);
	if(write_task){
		if(write_task->state!=TASK_NEW)(void)task_join(write_task,NULL);
		else task_free(write_task);
	}
	if(fault_task){
		if(fault_task->state!=TASK_NEW)(void)task_join(fault_task,NULL);
		else task_free(fault_task);
	}
	if(race.mm)mm_unref(race.mm);
}

void test_direct_write_publication_race(void){
	file*tmpfs=NULL,*tmpfs_writer=NULL,*shmem=NULL,*shmem_writer=NULL;
	if(file_open(NULL,&tmpfs,"/tmp/mm-write-race-test",
		FILE_RW|FILE_CREATE|FILE_EXCL)==0&&
		file_open(NULL,&tmpfs_writer,"/tmp/mm-write-race-test",FILE_RW)==0)
		direct_write_publication_case(tmpfs,tmpfs_writer,0x3a3c0000);
	else check(false,"open the tmpfs direct-write race fixture");
	if(shmem_file_create("mm-write-race",PAGE_SIZE,FILE_RW,&shmem)==0){
		shmem_writer=file_ref(shmem);
		direct_write_publication_case(shmem,shmem_writer,0x3a3e0000);
	}else check(false,"open the shmem direct-write race fixture");
	if(shmem_writer)file_unref(shmem_writer);
	if(shmem)file_unref(shmem);
	if(tmpfs_writer)file_unref(tmpfs_writer);
	if(tmpfs){
		(void)file_remove(tmpfs);
		file_unref(tmpfs);
	}
}

void test_tmpfs_write_from_mapping(void){
	filesystem*fs=NULL;
	file*root=NULL,*a=NULL,*b=NULL;
	file*uncached=NULL;
	mm_struct*mm=NULL;
	struct iov_iter iter;
	uintn_t first=0x3a400000,second=0x3a420000,private=0x3a440000,
		uncached_address=0x3a460000;
	uint8_t seed=0x5a;
	int r;
	fs=filesystem_new();
	root=file_new();
	if(!fs||!root){
		check(false,"allocate tmpfs write-source fixtures");
		goto out;
	}
	root->fs=filesystem_ref(fs);
	root->type=FILE_FOLDER;
	root->flags=FILE_READ;
	fs->anonymous=true;
	fs->drv=fs_driver_lookup("tmpfs");
	if(!fs->drv){
		check(false,"find the tmpfs write-source driver");
		goto out;
	}
	if((r=fs->drv->fs_mount(fs,root))!=0){
		log_error("tmpfs write-source mount failed: %d",r);
		check(false,"mount tmpfs write-source fixtures");
		goto out;
	}
	if((r=file_create(root,&a,"a",FILE_RW,0600))!=0){
		log_error("tmpfs write-source file A failed: %d",r);
		check(false,"create tmpfs write-source file A");
		goto out;
	}
	if((r=file_create(root,&b,"b",FILE_RW,0600))!=0){
		log_error("tmpfs write-source file B failed: %d",r);
		check(false,"create tmpfs write-source file B");
		goto out;
	}
	if((r=file_truncate(a,PAGE_SIZE))!=0||(r=file_truncate(b,PAGE_SIZE))!=0||
		(r=file_pwrite(a,0,&seed,sizeof(seed)))!=0||
		(r=file_pwrite(b,0,&seed,sizeof(seed)))!=0){
		log_error("tmpfs write-source truncate failed: %d",r);
		check(false,"truncate tmpfs write-source fixtures");
		goto out;
	}
	if(!(mm=mm_new())||
		(r=mm_map_area(mm,first,PAGE_SIZE,VM_READ,VM_SHARED,a,0))!=0||
		(r=mm_map_area(mm,second,PAGE_SIZE,VM_READ,VM_SHARED,b,0))!=0||
		(r=mm_map_area(mm,private,PAGE_SIZE,VM_READ,VM_PRIVATE,a,0))!=0||
		(r=mm_fault_in_user(mm,first,false))!=0||
		(r=mm_fault_in_user(mm,second,false))!=0||
		(r=mm_fault_in_user(mm,private,false))!=0){
		log_error("tmpfs write-source mapping failed: %d",r);
		check(false,"map tmpfs write-source fixtures");
		goto out;
	}
	iov_iter_ubuf(&iter,ITER_SOURCE,(void*)first,1);iter.mm=mm;
	r=file_write_iter(a,&iter,NULL);
	check(!r,"write a tmpfs file from its own shared mapping");
	iov_iter_ubuf(&iter,ITER_SOURCE,(void*)second,1);iter.mm=mm;
	r=file_write_iter(a,&iter,NULL);
	check(!r,"write tmpfs file A from file B's shared mapping");
	iov_iter_ubuf(&iter,ITER_SOURCE,(void*)first,1);iter.mm=mm;
	r=file_write_iter(b,&iter,NULL);
	check(!r,"write tmpfs file B from file A's shared mapping");
	iov_iter_ubuf(&iter,ITER_SOURCE,(void*)private,1);iter.mm=mm;
	r=file_write_iter(a,&iter,NULL);
	check(!r,"write tmpfs file A from its private mapping");
	if(shmem_file_create_uncached("mm-write-source-uncached",PAGE_SIZE,
		FILE_READ|FILE_WRITE,&uncached)!=0||
		file_pwrite(uncached,0,&seed,sizeof(seed))!=0||
		mm_map_area(mm,uncached_address,PAGE_SIZE,VM_READ,VM_SHARED,
			uncached,0)!=0||mm_fault_in_user(mm,uncached_address,false)!=0){
		check(false,"create an uncached shmem write source");
	}else{
		iov_iter_ubuf(&iter,ITER_SOURCE,(void*)uncached_address,1);iter.mm=mm;
		r=file_write_iter(a,&iter,NULL);
		check(!r,"write tmpfs from an uncached shmem mapping");
	}
out:
	if(mm)mm_unref(mm);
	if(a){
		file_unref(a);
	}
	if(b){
		file_unref(b);
	}
	if(uncached)file_unref(uncached);
	if(root){
		file_unref(root);
	}
	if(fs)filesystem_unref(fs);
}

static bool match_exact_file_mapping(const file*fo,const void*data){
	return fo==data;
}

static uintn_t mm_test_pte_phys(mm_struct*mm,uintn_t address){
	uintn_t result=UINTN_MAX;
	uint8_t level=0;
	table_desc*entry;
	spinlock_lock(&mm->lock);
	entry=mmu_lookup_map_in(mm->root,round_down(address,PAGE_SIZE),&level);
	if(entry&&entry->valid&&level==MMU_LAST_LEVEL&&mmu_leaf_user(entry))
		result=ADDR_FROM_PAGE(entry->page);
	spinlock_unlock(&mm->lock);
	return result;
}

static unsigned invalidation_starts,invalidation_ends;

static int failing_invalidation_start(
	mm_notifier*subscription,const mm_invalidation*range
){
	(void)subscription,(void)range;
	invalidation_starts++;
	return EAGAIN;
}

static void failing_invalidation_end(
	mm_notifier*subscription,const mm_invalidation*range
){
	(void)subscription,(void)range;
	invalidation_ends++;
}

static const mm_notifier_ops failing_invalidation_ops={
	.start=failing_invalidation_start,
	.end=failing_invalidation_end,
};

void test_file_mapping_invalidation(void){
	mm_struct*mm=NULL;
	file*fo=NULL;
	page*mapped=NULL;
	page*shared_page=NULL;
	file*shared=NULL;
	uintptr_t source=0;
	uintptr_t shared_source=0;
	mm_notifier notifier={0};
	uintn_t base=0x3a200000;
	unsigned char value=0x5a,readback=0;
	bool matches=false;
	if(file_open(
		NULL,&fo,"/dev/mm-map-invalidate-test",FILE_RW|FILE_CREATE|FILE_EXCL
	)!=0||file_truncate(fo,PAGE_SIZE)!=0||
		file_write(fo,&value,sizeof(value),NULL)!=0||!(mm=mm_new())||
		mm_map_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0)!=0||
		mm_copy_from_user(mm,&readback,base,sizeof(readback))!=0){
		check(false,"create a shared mapping for invalidation");
		goto out;
	}
	check(
		mm->mapped_pages==1&&mm_invalidate_file_mappings(match_exact_file_mapping,fo)==1&&mm->mapped_pages==0,
		"file mapping invalidation drops matching resident PTEs"
	);
	readback=0;
	check(
		mm_copy_from_user(mm,&readback,base,sizeof(readback))==0&&readback==value&&mm->mapped_pages==1,
		"an invalidated shared mapping refaults from current storage"
	);
	uintn_t resident=mm_test_pte_phys(mm,base);
	unsigned mapped_count=mm->mapped_pages;
	readback=0;
	check(
		mm_copy_from_user(mm,&readback,base,sizeof(readback))==0&&
			readback==value&&mm->mapped_pages==mapped_count&&
			mm_test_pte_phys(mm,base)==resident,
		"a second shared kernel access preserves its resident PTE"
	);
	notifier=(mm_notifier){
		.ops=&failing_invalidation_ops,
		.start=base,
		.end=base+PAGE_SIZE,
	};
	invalidation_starts=invalidation_ends=0;
	check(mm_notifier_register(mm,&notifier)==0,
		"register a rejecting file invalidation observer");
	check(
		mm_invalidate_file_mappings(match_exact_file_mapping,fo)==1&&
		mm->mapped_pages==0&&invalidation_starts==1&&invalidation_ends==0,
		"a rejected observer notification cannot leave a stale file PTE"
	);
	readback=0;
	check(
		mm_copy_from_user(mm,&readback,base,sizeof(readback))==0&&
		readback==value&&mm->mapped_pages==1,
		"a rejected observer invalidation permits a shared mapping to refault"
	);
	check(
		!file_truncate(fo,0)&&mm->mapped_pages==0,
		"a rejected truncate observer cannot leave a stale file PTE"
	);
	check(!file_truncate(fo,PAGE_SIZE),
		"regrow the file after the rejected truncate invalidation");
	check(!file_pwrite(fo,0,&value,sizeof(value)),
		"reseed the regrown file page for reference testing");
	mm_notifier_unregister(&notifier);
	check(
		mm_invalidate_file_mappings(match_exact_file_mapping,fo)==1&&mm->mapped_pages==0,
		"a second invalidation releases the refaulted page"
	);
	{
		uintn_t private_base=0x3a240000;
		unsigned char private_value=0x7c,private_read=0;
		check(
			mm_map_area(mm,private_base,PAGE_SIZE,VM_READ|VM_WRITE,
				VM_PRIVATE,fo,0)==0&&
				mm_copy_to_user(mm,private_base,&private_value,1)==0,
			"dirty a private file mapping before an unrelated remount"
		);
		file_mapping_invalidate_mount(fo->fs,fo->mount_id,0,0);
		check(
			mm_copy_from_user(mm,&private_read,private_base,1)==0&&
			private_read==private_value,
			"an unrelated remount preserves dirty private file data"
		);
		(void)mm_unmap_area(mm,private_base,PAGE_SIZE);
	}
	int map_error=file_map_ref(fo,&source,0,PAGE_SIZE,FILE_READ,&mapped);
	if(!map_error&&source){
		uintn_t phys=mm_virt_to_phys((uintn_t)source);
		matches=phys!=UINTN_MAX&&mapped&&page_to_phys(mapped)==phys;
	}
	check(
		!map_error&&matches&&page_ref_read(mapped)>1,
		"file mapping pins a backing page before releasing the filesystem lock"
	);
	if(mapped){
		check(
			!file_truncate(fo,0)&&page_ref_read(mapped)==1&&
				!(mapped->flags&PAGE_FLAG_FREE),
			"a mapping page stays alive while truncate retires the file reference"
		);
		if(page_ref_dec(mapped)==0)free_page(mapped);
	}
	if(shmem_file_create("mm-map-reference",PAGE_SIZE,FILE_RW,&shared)!=0){
		check(false,"create a shared-memory mapping reference fixture");
	}else{
		int shared_error=file_map_ref(
			shared,&shared_source,0,PAGE_SIZE,FILE_READ,&shared_page
		);
		check(
			!shared_error&&shared_page&&
				mm_virt_to_phys(shared_source)==page_to_phys(shared_page)&&
				page_ref_read(shared_page)==2,
			"shared-memory mapping pins its page under the object lock"
		);
		if(shared_page){
			check(
				!file_truncate(shared,0)&&page_ref_read(shared_page)==1,
				"shared-memory truncate preserves a held mapping page"
			);
			if(page_ref_dec(shared_page)==0)free_page(shared_page);
		}
	}
	if(shared)file_unref(shared);
	out:
	if(mm)mm_unref(mm);
	if(fo){
		(void)file_remove(fo);
		file_unref(fo);
	}
}

struct file_mapping_fork_race{
	mm_struct*parent;
	mm_struct*child;
	file*fo;
};

static int file_mapping_fork_worker(void*arg){
	struct file_mapping_fork_race*r=arg;
	r->child=mm_clone(r->parent);
	return r->child?0:ENOMEM;
}

static int file_mapping_truncate_worker(void*arg){
	struct file_mapping_fork_race*r=arg;
	return file_truncate(r->fo,0);
}

void test_file_mapping_fork_invalidation(void){
	mm_struct*parent=NULL,*child=NULL;
	file*fo=NULL;
	task*worker=NULL;
	task*truncate_worker=NULL;
	completion entered=completion_initiator("filemap-fork-mapping");
	completion release=completion_initiator("filemap-fork-release");
	struct file_mapping_fork_race race={0};
	uintn_t base=0x3a280000;
	unsigned char value=0x6b,readback=0;
	int worker_code=-1,join_error=0;
	bool released=false;
	if(file_open(NULL,&fo,"/dev/mm-map-fork-test",FILE_RW|FILE_CREATE|FILE_EXCL)!=0||
		file_truncate(fo,PAGE_SIZE)!=0||file_write(fo,&value,1,NULL)!=0||
		!(parent=mm_new())||mm_map_area(parent,base,PAGE_SIZE,VM_READ,
		VM_PRIVATE,fo,0)!=0||mm_copy_from_user(parent,&readback,base,1)!=0||
		readback!=value){
		check(false,"create a managed file mapping for fork invalidation");
		goto out;
	}
	race.parent=parent;
	race.fo=fo;
	mm_clone_test_set_mapping_hooks(&entered,&release);
	worker=task_create_kernel_ex("filemap-fork",file_mapping_fork_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(worker&&task_start(worker)==0){
		if(selftest_completion_wait(&entered,"fork reaches mapping lock",
			__FILE__,__LINE__)){
			check(false,"wait for fork mapping lock");
		}else{
			truncate_worker=task_create_kernel_ex("filemap-fork-truncate",
				file_mapping_truncate_worker,&race,TASK_PRIORITY_DEFAULT,false);
			if(truncate_worker&&task_start(truncate_worker)==0){
				bool waiting=false;
				for(unsigned i=0;i<128&&!waiting;i++){
					waiting=(truncate_worker->state==TASK_SLEEP||
						truncate_worker->state==TASK_UNINTERRUPT)&&
						!truncate_worker->oncpu;
					if(!waiting)task_yield();
				}
				check(waiting,"truncate waits for fork's shared invalidate_lock");
			}else check(false,"start the fork truncate worker");
		}
	}else check(false,"start the file mapping fork worker");
	complete(&release);
	released=true;
	mm_clone_test_set_mapping_hooks(NULL,NULL);
	if(worker){
		join_error=task_join(worker,&worker_code);
		worker=NULL;
	}
	if(truncate_worker){
		int truncate_code=-1;
		join_error|=task_join(truncate_worker,&truncate_code);
		truncate_worker=NULL;
		check(!truncate_code,"truncate completes after the fork copy point");
	}
	check(!join_error&&!worker_code&&race.child,"fork completes after mapping invalidation");
	child=race.child;
	if(child){
		readback=0;
		check(mm_copy_from_user(child,&readback,base,1)!=0,
			"a forked file mapping cannot read a page truncated before publication");
	}
out:
	mm_clone_test_set_mapping_hooks(NULL,NULL);
	if(!released)complete(&release);
	if(worker){
		if(worker->state!=TASK_NEW)(void)task_join(worker,NULL);
		else task_free(worker);
	}
	if(truncate_worker){
		if(truncate_worker->state!=TASK_NEW)(void)task_join(truncate_worker,NULL);
		else task_free(truncate_worker);
	}
	if(child)mm_unref(child);
	if(parent)mm_unref(parent);
	if(fo){
		(void)file_remove(fo);
		file_unref(fo);
	}
}

typedef struct fault_fixture_state{
	uintn_t mapped_address;
	size_t reads;
}fault_fixture_state_type;

static fault_fixture_state_type fault_fixture_state;

typedef struct fault_fixture_data{
	uint8_t value;
	completion*entered;
	completion*release;
}fault_fixture_data;

static int fault_fixture_read(file*fo,void*buffer,size_t length,size_t*reads,off_t*pos){
	fault_fixture_data*data=fo->private;
	int r;
	memset(buffer,data?data->value:0xa5,length);
	if(data&&data->entered){
		complete(data->entered);
		if((r=selftest_completion_wait(data->release,"private fault read release",__FILE__,__LINE__)))return r;
	}else task_msleep(20);
	*reads=length;
	if(pos)*pos+=length;
	fault_fixture_state.reads++;
	return 0;
}

static const file_operations fault_fixture_ops={.read=fault_fixture_read};

typedef struct mapping_policy_result{
	int code;
	const char*failure;
}mapping_policy_result;

typedef struct mapping_policy_fixture{
	mm_struct*mm;
	file*unsupported;
	file*shared;
	mapping_policy_result result;
}mapping_policy_fixture;

static int mapping_policy_worker(void*arg){
	mapping_policy_fixture*fixture=arg;
	mapping_policy_result*result=&fixture->result;
	mm_struct*mm=fixture->mm;
	task*current=task_current();
	int fd,r=-1;
	result->code=0;
	result->failure=NULL;
	if(!current)return ENOMEM;
	if(!(current->files=fdtable_new())){
		result->failure="allocate the real task fd table";
		return ENOMEM;
	}
	mm_test_attach(current,mm_ref(mm));
	if((fd=fd_install(file_ref(fixture->unsupported),0,0))<0){
		result->code=-fd;
		result->failure="install the unsupported fixture descriptor";
		goto out;
	}
	r=syscall_dispatch(SYS_mmap,0,PAGE_SIZE,PROT_READ|PROT_WRITE,
		MAP_SHARED|MAP_FIXED,fd,0);
	if(r!=-ENODEV){
		result->failure="shared writable mmap is refused without fs_map";
		goto out;
	}
	r=syscall_dispatch(SYS_mmap,0x3a100000,PAGE_SIZE,PROT_READ,
		MAP_SHARED|MAP_FIXED,fd,0);
	if(r!=0x3a100000){
		result->failure="read-only shared mappings remain available";
		goto out;
	}
	r=syscall_dispatch(SYS_mprotect,0x3a100000,PAGE_SIZE,
		PROT_READ|PROT_WRITE,0,0,0);
	if(r!=-EACCES){
		result->failure="mprotect cannot grant write without fs_map";
		goto out;
	}
	r=syscall_dispatch(SYS_munmap,0x3a100000,PAGE_SIZE,0,0,0,0);
	if(r!=0){
		result->failure="unmap the read-only shared fixture";
		goto out;
	}
	r=syscall_dispatch(SYS_mmap,0x3a200000,PAGE_SIZE,PROT_READ,
		MAP_PRIVATE|MAP_FIXED,fd,0);
	if(r!=0x3a200000){
		result->failure="private file mapping remains available";
		goto out;
	}
	r=syscall_dispatch(SYS_munmap,0x3a200000,PAGE_SIZE,0,0,0,0);
	if(r!=0){
		result->failure="unmap the private file fixture";
		goto out;
	}
	r=fd_close(fd);
	fd=-1;
	if(r!=0){
		result->failure="close the unsupported fixture";
		goto out;
	}
	if((fd=fd_install(file_ref(fixture->shared),0,0))<0){
		result->code=-fd;
		result->failure="install the supported fixture descriptor";
		goto out;
	}
	r=syscall_dispatch(SYS_mmap,0x3a000000,PAGE_SIZE,PROT_READ|PROT_WRITE,
		MAP_SHARED|MAP_FIXED,fd,0);
	if(r!=0x3a000000){
		result->failure="a mapped filesystem supports shared writable mmap";
		goto out;
	}
	r=syscall_dispatch(SYS_munmap,0x3a000000,PAGE_SIZE,0,0,0,0);
	if(r!=0){
		result->failure="unmap the supported shared fixture";
		goto out;
	}
	r=fd_close(fd);
	fd=-1;
	if(r!=0)result->failure="close the supported fixture";
out:
	if(fd>=0)(void)fd_close(fd);
	if(result->failure&&!result->code)result->code=r;
	return 0;
}

static int fault_fixture_worker(void*arg){
	mapping_policy_fixture*fixture=arg;
	mapping_policy_result*result=&fixture->result;
	mm_struct*mm=fixture->mm;
	task*current=task_current();
	if(!current)return EINVAL;
	mm_test_attach(current,mm_ref(mm));
	fault_info fi={.addr=0x3a300000,.kind=FAULT_TRANSLATION,.user=true};
	int r=mm_user_fault(&fi)?0:EIO;
	mm_test_attach(current,NULL);
	mm_unref(mm);
	result->code=r;
	if(r)result->failure="slow file fault completes without sleeping under mm->lock";
	return r;
}

typedef struct fault_recovery_fixture{
	mm_struct*mm;
	file*slow;
	file*slow_change;
	file*swap_file;
	const char*failure;
	bool force_retries;
	bool lock_after_fault;
	bool handled;
}fault_recovery_fixture;

static int fault_recovery_worker(void*arg){
	fault_recovery_fixture*fixture=arg;
	task*current=task_current();
	fault_info fi={.addr=fault_fixture_state.mapped_address,
		.kind=FAULT_TRANSLATION,.user=true};
	int r=0;
	if(!current)return EINVAL;
	mm_test_attach(current,mm_ref(fixture->mm));
	if(fixture->force_retries)mm_user_fault_test_force_retries(true);
	fixture->handled=mm_user_fault(&fi);
	mm_user_fault_test_force_retries(false);
	fixture->lock_after_fault=spinlock_locked(&fixture->mm->lock)!=0;
	if(!fixture->handled||fixture->lock_after_fault)r=EIO;
	mm_test_attach(current,NULL);
	mm_unref(fixture->mm);
	return r;
}

weak_func void mm_user_fault_test_force_retries(bool enable){
	(void)enable;
}

void test_private_file_fault_recovery(void){
	mm_struct*mm=NULL;
	filesystem*fs=NULL;
	file*root=NULL,*slow=NULL,*slow_change=NULL,*swap_file=NULL;
	fault_recovery_fixture fixture={0};
	task*worker=NULL;
	uintn_t base=0x3c000000,swap_base=0x3c100000;
	unsigned char in=0x7c,out=0,changed=0x2b;
	completion read_entered=completion_initiator("private-read-entered");
	completion read_release=completion_initiator("private-read-release");
	fault_fixture_data slow_data={.value=in,.entered=&read_entered,
		.release=&read_release},change_data={.value=changed},swap_data={.value=in};
	int map_error,join_error,worker_code,swap_error;
	fault_fixture_state=(fault_fixture_state_type){0};
	fs=filesystem_new();
	root=file_new();
	if(!fs||!root){
		check(false,"allocate private fault recovery filesystem");
		goto out;
	}
	root->fs=filesystem_ref(fs);
	root->type=FILE_FOLDER;
	root->flags=FILE_READ;
	fs->anonymous=true;
	fs->drv=fs_driver_lookup("tmpfs");
	if(!fs->drv||fs->drv->fs_mount(fs,root)!=0){
		check(false,"mount private fault recovery fixtures");
		goto out;
	}
	slow=file_new();
	slow_change=file_new();
	swap_file=file_new();
	if(!slow||!slow_change||!swap_file){
		check(false,"allocate private fault recovery files");
		goto out;
	}
	slow->ops=&fault_fixture_ops;
	slow->private=&slow_data;
	slow->flags=FILE_READ;
	slow_change->ops=&fault_fixture_ops;
	slow_change->private=&change_data;
	slow_change->flags=FILE_READ;
	swap_file->ops=&fault_fixture_ops;
	swap_file->private=&swap_data;
	swap_file->flags=FILE_RW;
	mm=mm_new();
	if(!mm){
		check(false,"allocate private fault recovery address space");
		goto out;
	}
	fault_fixture_state.mapped_address=base;
	map_error=mm_map_area(mm,base,PAGE_SIZE,VM_READ,VM_PRIVATE,slow,0);
	check(!map_error,"map the slow private fault fixture");
	if(map_error)goto out;
	fixture=(fault_recovery_fixture){.mm=mm,.slow=slow,
		.slow_change=slow_change,.swap_file=swap_file};
	worker=task_create_kernel_ex("fault-recovery",fault_recovery_worker,
		&fixture,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)!=0){
		check(false,"start the slow private fault");
		goto out;
	}
	/* Keep the original read in flight until the replacement is installed. */
	if(selftest_completion_wait(&read_entered,"original private read enters",__FILE__,__LINE__)){
		check(false,"wait for the original private read");
		goto out;
	}
	check(mm_unmap_area(mm,base,PAGE_SIZE)==0,
		"replace a VMA while its private fault read is in flight");
	check(mm_map_area(mm,base,PAGE_SIZE,VM_READ,VM_PRIVATE,slow_change,0)==0,
		"install the replacement private mapping");
	complete_all(&read_release);
	join_error=task_join(worker,&worker_code);
	worker=NULL;
	check(join_error==0&&worker_code==0&&!fixture.failure,
		"revalidate a private file read before publication");
	check(fault_fixture_state.reads==2,
		"discard the stale private read and retry the replacement mapping");
	out=0;
	check(mm_copy_from_user(mm,&out,base,sizeof(out))==0&&out==changed,
		"the replacement mapping faults from its own file");

	fixture=(fault_recovery_fixture){.mm=mm,.force_retries=true};
	worker=task_create_kernel_ex("fault-retry",fault_recovery_worker,
		&fixture,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)!=0){
		check(false,"force a private fault retry budget exhaustion");
		goto out;
	}
	join_error=task_join(worker,&worker_code);
	worker=NULL;
	check(join_error==0&&worker_code==0&&!fixture.lock_after_fault&&fixture.handled,
		"exhaust fault retries without leaving mm->lock held");

	if(!swap_file)goto out;
	check(mm_unmap_area(mm,base,PAGE_SIZE)==0,
		"release the stale fault page before swap recovery");
	map_error=mm_map_area(mm,swap_base,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE,swap_file,0);
	if(!map_error)map_error=mm_write_user(mm,swap_base,&changed,sizeof(changed));
	if(!map_error)swap_error=mm_reclaim_address_space(mm,1,MM_RECLAIM_SWAP);
	else swap_error=map_error;
	check(map_error==0&&swap_error==1&&mm_swap_contains(mm,swap_base),
		"swap a dirty private file page for fault recovery");
	out=0;
	check(mm_copy_from_user(mm,&out,swap_base,sizeof(out))==0&&out==changed,
		"a swapped private file page restores dirty contents");
out:
	complete_all(&read_release);
	if(worker){
		if(worker->state!=TASK_NEW)(void)task_join(worker,NULL);
		else task_free(worker);
	}
	if(mm)mm_unref(mm);
	if(slow)file_unref(slow);
	if(slow_change)file_unref(slow_change);
	if(swap_file)file_unref(swap_file);
	if(root){
		if(root->fs)(void)writeback_global_sync_scope(root->fs);
		file_unref(root);
	}
	if(fs)filesystem_unref(fs);
}

struct getdents_race_fixture{
	int fd;
	int result;
	file*replacement;
};

static struct getdents_race_fixture*getdents_race_active;

static void getdents_race_replace_fd(int fd){
	struct getdents_race_fixture*fixture=getdents_race_active;
	if(!fixture||fd!=fixture->fd)return;
	fixture->result=fd_install_at(
		fd,file_ref(fixture->replacement),FD_LISTABLE
	);
}

void test_getdents_fd_race(void){
	task*current=task_current();
	filesystem*fs=NULL;
	file*root=NULL,*target=NULL,*replacement=NULL,*entry=NULL;
	mm_struct*mm=NULL,*saved_mm=NULL;
	fd_table*test_files=NULL,*saved_files=NULL;
	struct getdents_race_fixture fixture={.fd=-1,.result=-1};
	uintn_t buffer=0x3f300000;
	uid_t saved_euid=0;
	uint64_t saved_caps=0;
	int result=-1,fd=-1;
	bool files_attached=false,mm_attached=false,cred_changed=false;
	unsigned char data[16];
	bool zero=true;
	if(!current){
		check(false,"getdents race test has a current task");
		goto out;
	}
	fs=filesystem_new();
	root=file_new();
	if(!fs||!root){
		check(false,"allocate a getdents race filesystem");
		goto out;
	}
	root->fs=filesystem_ref(fs);
	root->type=FILE_FOLDER;
	root->flags=FILE_READ;
	fs->anonymous=true;
	fs->drv=fs_driver_lookup("tmpfs");
	if(!fs->drv||fs->drv->fs_mount(fs,root)!=0||
		file_mkdir(root,&target,"unreadable",0700)!=0||
		file_mkdir(root,&replacement,"listable",0700)!=0||
		file_create(target,&entry,"secret",FILE_RW,0600)!=0){
		check(false,"create directories for the getdents descriptor race");
		goto out;
	}
	if(!(test_files=fdtable_new())||!(mm=mm_new())||mm_map_area(
		mm,buffer,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0
	)!=0){
		check(false,"allocate the getdents race task resources");
		goto out;
	}
	saved_files=current->files;
	saved_mm=current->mm;
	saved_euid=current->euid;
	saved_caps=current->cap_effective;
	current->files=test_files;
	files_attached=true;
	mm_test_attach(current,mm_ref(mm));
	mm_attached=true;
	current->euid=1000,current->cap_effective=0;
	cred_changed=true;
	fd=fd_install(file_ref(target),0,0);
	fixture.fd=fd;
	fixture.replacement=replacement;
	getdents_race_active=&fixture;
	mm_getdents_test_set_hook(getdents_race_replace_fd);
	result=fd<0?fd:(int)syscall_dispatch(
		SYS_getdents64,(uintn_t)fd,buffer,PAGE_SIZE,0,0,0
	);
	mm_getdents_test_set_hook(NULL);
	getdents_race_active=NULL;
	check(fixture.result==fd,"replace the directory fd after file lookup");
	check(result==-EACCES,
		"getdents permission comes from the descriptor used for file lookup");
	if(mm_copy_from_user(mm,data,buffer,sizeof(data))==0){
		for(size_t i=0;i<sizeof(data);i++)if(data[i])zero=false;
	}else zero=false;
	check(zero,"the rejected lookup writes no directory entry");
out:
	mm_getdents_test_set_hook(NULL);
	getdents_race_active=NULL;
	if(cred_changed)current->euid=saved_euid,current->cap_effective=saved_caps;
	if(files_attached)current->files=saved_files;
	if(mm_attached){
		mm_test_attach(current,saved_mm);
		mm_unref(mm);
	}
	if(test_files)fdtable_unref(test_files);
	if(entry)file_unref(entry);
	if(target)file_unref(target);
	if(replacement)file_unref(replacement);
	if(root){
		if(root->fs)(void)writeback_global_sync_scope(root->fs);
		file_unref(root);
	}
	if(fs)filesystem_unref(fs);
	if(mm)mm_unref(mm);
}

void test_shared_write_map_policy(void){
	mm_struct*mm=NULL;
	filesystem*fs=NULL;
	file*root=NULL,*shared=NULL,*unsupported=file_new(),*fault=file_new();
	mapping_policy_fixture policy={0};
	task*worker=NULL;
	int map_error,join_error,worker_code;
	if(!unsupported||!fault){
		check(false,"allocate mapping policy fixtures");
		goto out;
	}
	fs=filesystem_new();
	root=file_new();
	if(!fs||!root){
		check(false,"allocate the mapped fixture");
		goto out;
	}
	fault->ops=&fault_fixture_ops;
	fault->flags=FILE_READ;
	root->fs=filesystem_ref(fs);
	root->type=FILE_FOLDER;
	root->flags=FILE_READ;
	fs->anonymous=true;
	fs->drv=fs_driver_lookup("tmpfs");
	if(!fs->drv||fs->drv->fs_mount(fs,root)!=0){
		check(false,"mount the mapping policy fixture");
		goto out;
	}
	unsupported->ops=&fault_fixture_ops;
	unsupported->flags=FILE_RW;
	unsupported->type=FILE_CHAR;
	unsupported->fs=filesystem_ref(fs);
	fs->fs_readonly=true;
	{
		uintptr_t device_address=0;
		check(file_map(unsupported,&device_address,0,PAGE_SIZE,FILE_WRITE)==ENOTSUP,
			"read-only policy does not reject character-device mappings");
	}
	fs->fs_readonly=false;
	if(file_create(root,&shared,"supported-map",FILE_RW,0600)!=0||
		file_truncate(shared,PAGE_SIZE)!=0){
		check(false,"create the mapping policy fixtures");
		goto out;
	}
	mm=mm_new();
	if(!mm){
		check(false,"allocate the fault address space");
		goto out;
	}
	policy=(mapping_policy_fixture){.mm=mm,.unsupported=unsupported,
		.shared=shared};
	map_error=mm_map_area(mm,0x3a300000,PAGE_SIZE,VM_READ,VM_PRIVATE,fault,0);
	check(!map_error,"map the slow file fixture");
	worker=task_create_kernel_ex("map-policy",mapping_policy_worker,&policy,
		TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)!=0){
		check(false,"run mapping policy checks as a real task");
		goto out;
	}
	join_error=task_join(worker,&worker_code);
	worker=NULL;
	policy.result.code=worker_code;
	if(join_error==0&&worker_code==0&&!policy.result.failure)
		check(true,"mapping policy checks use real mmap and mprotect");
	else{
		log_error("map-policy fixture: join %d code %d %s",
			join_error,worker_code,policy.result.failure?:"no detail");
		check(false,policy.result.failure?:
			"mapping policy checks use real mmap and mprotect");
	}
	worker=task_create_kernel_ex("fault-map",fault_fixture_worker,&policy,
		TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)!=0){
		check(false,"run a file fault as a real task");
		goto out;
	}
	policy.result.failure=NULL;
	join_error=task_join(worker,&worker_code);
	worker=NULL;
	policy.result.code=worker_code;
	if(join_error==0&&worker_code==0&&!policy.result.failure)
		check(true,"slow file fault completes without sleeping under mm->lock");
	else{
		log_error("fault-map fixture: join %d code %d %s",
			join_error,worker_code,policy.result.failure?:"no detail");
		check(false,policy.result.failure?:
			"slow file fault completes without sleeping under mm->lock");
	}
out:
	if(worker){
		if(task_start(worker)==0)(void)task_join(worker,NULL);
		else task_free(worker);
	}
	if(mm)mm_unref(mm);
	if(shared)file_unref(shared);
	if(unsupported)file_unref(unsupported);
	if(root){
		if(root->fs)(void)writeback_global_sync_scope(root->fs);
		file_unref(root);
	}
	if(fs)filesystem_unref(fs);
	if(fault)file_unref(fault);
}

void test_memory_compaction(void){
	mm_struct*mm=NULL;
	page*old,*new,*block;
	bool isolated = false;
	uintn_t base=0x3b000000;
	unsigned char in[32],out[32];
	size_t i,free_before,free_after;
	for(i=0;i<sizeof(in);i++)in[i]=(unsigned char)(0x30+i);
	if(!(mm=mm_new())||mm_map_area(
		mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0
	)!=0||mm_write_user(mm,base,in,sizeof(in))!=0||
		!(old=find_owned_page(mm,base))){
		check(false,"create a movable user page for compaction");
		goto out;
	}
	/* Keep the released PFN unavailable until its refcount is checked. */
	if (!mm_page_compact_range_candidate(page_to_pfn(old), 1)) {
		check(false, "isolate the source page for migration");
		goto out;
	}
	isolated = true;
	check(mm_migrate_user_page(mm,base)==0,"compaction migrates an exclusive user page");
	new=find_owned_page(mm,base);
	memzero(out,sizeof(out));
	check(new&&new!=old&&page_ref_read(old)==0,"migration replaces and releases the old physical page");
	mm_page_compact_abort();
	isolated = false;
	check(mm_copy_from_user(mm,out,base,sizeof(out))==0&&!memcmp(in,out,sizeof(in)),"migrated user data remains exact");
	free_before=mm_page_free_count();
	check(mm_migrate_user_page(mm,base+PAGE_SIZE)==EAGAIN&&mm_page_free_count()==free_before,"failed migration rolls its replacement page back");
	free_before=mm_page_free_count();
	block=mm_compact_alloc(1,MM_ALLOC_RECLAIM);
	free_after=mm_page_free_count();
	check(block&&page_to_pfn(block)%2==0,"high-order compaction returns an aligned contiguous block");
	if(block)free_pages(block,1);
	check(!block||mm_page_free_count()>=free_after+2,"freeing the compacted block returns both pages");
	check(free_before>=free_after,"compaction allocation consumes only its requested pages");
	out:
	if (isolated)
		mm_page_compact_abort();
	if(mm)mm_unref(mm);
}

struct migration_fault_fixture{
	wait_queue wait;
	spinlock lock;
	mm_struct*mm;
	uintn_t address;
	bool protected;
	bool resume;
	bool fault_handled;
	bool fault_done;
	int migration_result;
};

static struct migration_fault_fixture*migration_fault_active;

static void migration_fault_pause(void){
	struct migration_fault_fixture*fixture=migration_fault_active;
	uintn_t flags=spinlock_lock_irqsave(&fixture->lock);
	fixture->protected=true;
	(void)wait_queue_wake_all(&fixture->wait);
	while(!fixture->resume)
		(void)sched_handoff_wait(&fixture->wait,&fixture->lock,&flags,0);
	spinlock_unlock_irqrestore(&fixture->lock,flags);
}

static int migration_fault_move_worker(void*arg){
	struct migration_fault_fixture*fixture=arg;
	fixture->migration_result=mm_migrate_user_page(fixture->mm,fixture->address);
	return fixture->migration_result;
}

static int migration_fault_write_worker(void*arg){
	struct migration_fault_fixture*fixture=arg;
	task*current=task_current();
	fault_info info={
		.addr=fixture->address,.kind=FAULT_PERMISSION,.user=true,.write=true,
	};
	if(!current)return EINVAL;
	mm_test_attach(current,mm_ref(fixture->mm));
	fixture->fault_handled=mm_user_fault(&info);
	mm_test_attach(current,NULL);
	mm_unref(fixture->mm);
	__atomic_store_n(&fixture->fault_done,true,__ATOMIC_RELEASE);
	return 0;
}

void test_migration_write_fault(void){
	struct migration_fault_fixture fixture={
		.wait=wait_queue_initiator("migration-fault-test"),
		.lock=spinlock_initiator,
		.address=0x3b100000,
		.migration_result=EINPROGRESS,
	};
	task*migrator=NULL,*writer=NULL;
	bool migrate_started=false,write_started=false,write_waiting=false;
	bool fault_done=false;
	bool migrate_protected=false;
	int migration_join=EINVAL,write_join=EINVAL,migration_code=-1,write_code=-1;
	unsigned char value=0x6d;
	uint64_t deadline;
	fixture.mm=mm_new();
	if(!fixture.mm||mm_map_area(
		fixture.mm,fixture.address,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0
	)!=0||mm_copy_to_user(fixture.mm,fixture.address,&value,sizeof(value))!=0){
		check(false,"create a populated writable page for concurrent migration");
		goto out;
	}
	check(true,"create a populated writable page for concurrent migration");
	migrator=task_create_kernel_ex(
		"migration-move",migration_fault_move_worker,&fixture,
		TASK_PRIORITY_DEFAULT,false
	);
	writer=task_create_kernel_ex(
		"migration-write",migration_fault_write_worker,&fixture,
		TASK_PRIORITY_DEFAULT,false
	);
	if(!migrator||!writer){
		check(false,"create migration and fault workers");
		goto out;
	}
	check(true,"create migration and fault workers");
	migration_fault_active=&fixture;
	mm_migration_test_set_hook(migration_fault_pause);
	migrate_started=task_start(migrator)==0;
	check(migrate_started,"start the page migration worker");
	if(!migrate_started)goto out;
	deadline=timer_read_milliseconds()+1000;
	while(timer_read_milliseconds()<deadline){
		uintn_t flags=spinlock_lock_irqsave(&fixture.lock);
		migrate_protected=fixture.protected;
		spinlock_unlock_irqrestore(&fixture.lock,flags);
		if(migrate_protected)break;
		task_yield();
	}
	check(migrate_protected,"pause migration after write-protecting the page");
	if(!migrate_protected)goto out;
	write_started=task_start(writer)==0;
	check(write_started,"start a write fault during page migration");
	if(!write_started)goto out;
	deadline=timer_read_milliseconds()+1000;
	while(timer_read_milliseconds()<deadline){
		sched_lock_acquire();
		write_waiting=(writer->state==TASK_SLEEP||
			writer->state==TASK_UNINTERRUPT)&&!writer->oncpu;
		sched_lock_release();
		fault_done=__atomic_load_n(&fixture.fault_done,__ATOMIC_ACQUIRE);
		if(write_waiting||fault_done)break;
		task_yield();
	}
	check(write_waiting,"the permission fault waits for active page migration");
out:
	if(migrate_started){
		uintn_t flags=spinlock_lock_irqsave(&fixture.lock);
		fixture.resume=true;
		(void)wait_queue_wake_all(&fixture.wait);
		spinlock_unlock_irqrestore(&fixture.lock,flags);
		migration_join=task_join(migrator,&migration_code);
	}
	if(write_started)write_join=task_join(writer,&write_code);
	mm_migration_test_set_hook(NULL);
	migration_fault_active=NULL;
	if(migrate_started&&write_started){
		check(migration_join==0&&!migration_code&&write_join==0&&!write_code,
			"migration and the concurrent write fault complete successfully");
		check(fixture.migration_result==0&&fixture.fault_handled,
			"a write fault retries successfully after page migration");
	}
	if(migrator&&!migrate_started)task_free(migrator);
	if(writer&&!write_started)task_free(writer);
	if(fixture.mm)mm_unref(fixture.mm);
}

void test_buddy_merge(void){
	page*big;
	mm_zone*zone;
	uintn_t flags,start,end;
	bool merged=false;
	/*
	 * Split a block in two, free both halves, and check that a request for
	 * the original size can be satisfied again. That only works if the two
	 * buddies were actually coalesced.
	 */
	if(!(big=alloc_pages(4))){
		check(false,"alloc a block to split");
		return;
	}
	zone=mm_zone_for_page(big);
	if(!zone){
		free_pages(big,4);
		check(false,"allocated block belongs to a memory zone");
		return;
	}
	start=page_to_pfn(big);
	end=start+(UL(1)<<4);
	flags=spinlock_lock_irqsave(&page_lock);
	if(compact_active){
		spinlock_unlock_irqrestore(&page_lock,flags);
		free_pages(big,4);
		check(false,"allocator test reservation is idle");
		return;
	}
	compact_start_pfn=start;
	compact_end_pfn=end;
	compact_active=true;
	spinlock_lock(&refcount_lock);
	for(size_t i=0;i<(UL(1)<<4);i++){
		big[i].flags=0;
		big[i].refcount=0;
		big[i].order=0;
	}
	for(size_t i=0;i<2;i++){
		page*half=big+(i*(UL(1)<<3));
		half->flags=PAGE_FLAG_HEAD;
		half->refcount=1;
		half->order=3;
	}
	spinlock_unlock(&refcount_lock);
	spinlock_unlock_irqrestore(&page_lock,flags);
	free_pages(big,3);
	free_pages(big+(UL(1)<<3),3);
	flags=spinlock_lock_irqsave(&page_lock);
	spinlock_lock(&zone->lock);
	for(unsigned order=4;order<MAX_ORDER&&!merged;order++)
		for(list*l=zone->free_area[order].head;l;l=list_next(l)){
			page*p=container_of(l,page,node);
			uintn_t block_start=page_to_pfn(p);
			if(block_start<=start&&end<=block_start+(UL(1)<<order)){
				merged=true;
				break;
			}
		}
	spinlock_unlock(&zone->lock);
	compact_active=false;
	compact_start_pfn=0;
	compact_end_pfn=0;
	spinlock_unlock_irqrestore(&page_lock,flags);
	check(merged,"freed buddies merge back into their original block");
}

void test_slab(void){
	size_t i,size;
	void*obj[64];
	bool distinct=true,kept=true;
	// objects from one cache must never overlap
	for(i=0;i<ARRAYLEN(obj);i++){
		obj[i]=mm_mem_alloc(48);
		if(!obj[i]){
			check(false,"slab allocation");
			return;
		}
		memset(obj[i],(int)i,48);
	}
	for(i=0;i<ARRAYLEN(obj);i++)
		for(size_t j=i+1;j<ARRAYLEN(obj);j++)
			if(obj[i]==obj[j])distinct=false;
	check(distinct,"slab objects are distinct");
	// and writing one must not disturb another
	for(i=0;i<ARRAYLEN(obj);i++)
		if(*(unsigned char*)obj[i]!=(unsigned char)i)kept=false;
	check(kept,"slab objects do not overlap");
	for(i=0;i<ARRAYLEN(obj);i++)mm_mem_free(obj[i]);
	// every size class has to round trip
	for(size=1;size<=4096;size*=2){
		void*p=mm_mem_alloc(size);
		if(!p){
			check(false,"allocate a size class");
			continue;
		}
		memset(p,0xC3,size);
		mm_mem_free(p);
	}
	check(true,"every size class allocates, writes and frees");
}

void test_small_slab_capacity(void){
	void*obj[PAGE_SLAB_BITMAP_WORDS*64]={0};
	kmem_cache*c;
	page*p=NULL;
	size_t i,n=0;
	bool full=false,tracked=true;
	/*
	 * A one-byte cache can fit more objects than its bitmap can track. Its
	 * capacity must clamp to the bitmap and represent every live allocation.
	 */
	c=kmem_cache_create("mm-small-slab",1,0);
	if(!c){
		check(false,"create a bitmap-limited slab cache");
		return;
	}
	for(i=0;i<ARRAYLEN(obj);i++){
		if(!(obj[i]=kmem_cache_alloc(c)))break;
		*(unsigned char*)obj[i]=(unsigned char)i;
		n++;
	}
	if(n==ARRAYLEN(obj)){
		p=virt_to_page(obj[0]);
		full=p&&p->cache==c&&p->objects==ARRAYLEN(obj)&&
			p->inuse==ARRAYLEN(obj)&&!p->freelist;
		for(i=0;i<n&&p;i++)if(virt_to_page(obj[i])!=p)full=false;
		if(p)for(size_t word=0;word<PAGE_SLAB_BITMAP_WORDS;word++)
			if(p->slab_bitmap[word]!=UINT64_MAX)tracked=false;
	}
	for(i=0;i<n;i++)kmem_cache_free(c,obj[i]);
	check(
		n==ARRAYLEN(obj)&&full&&tracked,
		"the bitmap-limited slab tracks all objects and allocation bits"
	);
}

void test_page_align(void){
	void*p;
	size_t align;
	// alignments a slab cannot promise have to come from whole pages
	for(align=PAGE_SIZE;align<=SIZE_64KB;align<<=1){
		if(!(p=mm_mem_alloc_align(align,align))){
			check(false,"page aligned allocation");
			continue;
		}
		check(((uintn_t)p%align)==0,"large alignment is honoured exactly");
		memset(p,0x11,align);
		mm_mem_free(p);
	}
	if((p=mm_mem_alloc_pages(3))){
		check(((uintn_t)p%PAGE_SIZE)==0,"mm_mem_alloc_pages is page aligned");
		memset(p,0x22,3*PAGE_SIZE);
		mm_mem_free(p);
	}else check(false,"mm_mem_alloc_pages");
}
