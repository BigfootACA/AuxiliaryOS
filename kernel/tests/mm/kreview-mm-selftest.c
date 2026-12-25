/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kreview-mm-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/filemap.h>
#include<kernel/mm/mempolicy.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/page.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/notifier.h>
#include<kernel/task/syscall.h>
#include<kernel/task/signal.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/context.h>
#include<kernel/tests/selftest.h>

extern void mm_clone_test_set_hook(void(*hook)(mm_struct*));
extern void mm_clone_test_set_pre_publish_hook(void(*hook)(mm_struct*));
extern void shmem_test_fail_next_page(void);
extern void mm_pinned_test_set_refs(mm_pinned_region*region,unsigned refs);
extern void mm_pinned_test_set_release_hook(void(*hook)(mm_pinned_region*));
extern int mm_pinned_merge_test_locked(mm_struct*mm,mm_pinned_region*region,uintn_t base);

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static int reject_clone_notifier(mm_notifier*subscription,const mm_invalidation*range){
	(void)subscription;
	return range->event==MM_INVALIDATE_CLONE?EAGAIN:0;
}

static const mm_notifier_ops reject_clone_ops={
	.start=reject_clone_notifier,
};

static void test_task_clone_retry_error(void){
	task*current=task_current();
	mm_struct*mm=mm_new(),*old_mm=NULL;
	cpu_context fake_context={0},*old_context=NULL;
	mm_notifier notifier={
		.ops=&reject_clone_ops,
		.start=VIRT_USER_START,
		.end=VIRT_USER_END,
	};
	bool registered=false,swapped=false;
	intn_t result=-EINVAL;
	if(!check(current&&mm,"allocate an address space for task_clone EAGAIN"))goto out;
	old_mm=current->mm;
	old_context=current->trap_ctx;
	current->mm=mm;
	current->trap_ctx=&fake_context;
	swapped=true;
	if(!check(!mm_notifier_register(mm,&notifier),
		"register a notifier that rejects the clone invalidation"))goto out;
	registered=true;
	result=task_clone(0,0,0,0,0,0,0);
	check(result==-EAGAIN,
		"task_clone preserves EAGAIN from a refused production mm_clone");
out:
	if(registered)mm_notifier_unregister(&notifier);
	if(swapped){
		current->mm=old_mm;
		current->trap_ctx=old_context;
	}
	if(mm)mm_unref(mm);
}

static bool child_reads_value(mm_struct*mm,uintn_t addr,uint8_t expected){
	uint8_t byte=0;
	return !mm_copy_from_user(mm,&byte,addr,sizeof(byte))&&byte==expected;
}

static bool child_drops_stale_value(mm_struct*mm,uintn_t addr,uint8_t stale){
	uint8_t byte=stale;
	if(mm_copy_from_user(mm,&byte,addr,sizeof(byte)))return true;
	return byte!=stale;
}

static mm_struct*release_test_mm;
static bool release_close_called;
static bool release_close_locked;

static int release_file_close(file*fo){
	(void)fo;
	release_close_called=true;
	release_close_locked=release_test_mm&&spinlock_locked(&release_test_mm->lock);
	return 0;
}

static const file_operations release_file_ops={.close=release_file_close};

static void test_deferred_vma_release(void){
	mm_struct*mm=NULL;
	file*fo=NULL;
	const uintn_t base=0x31000000;
	bool mapped=false;
	release_test_mm=NULL;
	release_close_called=false;
	release_close_locked=false;
	if(!(mm=mm_new())||!(fo=file_new())){
		check(false,"create an address space and a closable backing file");
		goto out;
	}
	fo->ops=&release_file_ops;
	release_test_mm=mm;
	if(mm_map_area(mm,base,PAGE_SIZE,VM_READ,VM_SHARED,fo,0)){
		check(false,"map the closable backing file");
		goto out;
	}
	mapped=true;
	file_unref(fo);
	fo=NULL;
	check(!mm_unmap_area(mm,base,PAGE_SIZE),
		"unmap the VMA holding the last backing-file reference");
	check(release_close_called,
		"munmap releases the final VMA backing-file reference");
	check(!release_close_locked,
		"VMA teardown does not run a sleeping close callback under mm->lock");
out:
	if(fo)file_unref(fo);
	release_test_mm=NULL;
	if(mm)mm_unref(mm);
	(void)mapped;
}

static mm_struct*pinned_merge_release_mm;
static bool pinned_merge_released;
static bool pinned_merge_release_locked;

static void pinned_merge_release_hook(mm_pinned_region*region){
	pinned_merge_released=true;
	pinned_merge_release_locked=pinned_merge_release_mm&&spinlock_locked(&pinned_merge_release_mm->lock);
	/* Keep the pages alive until the test unmaps the surviving VMA. */
	mm_pinned_ref(region);
}

static void test_pinned_merge_final_release(void){
	mm_struct*mm=NULL;
	mm_pinned_region*memory=NULL;
	const uintn_t base=0x31500000;
	int error;
	pinned_merge_release_mm=NULL;
	pinned_merge_released=false;
	pinned_merge_release_locked=false;
	if(!check((mm=mm_new())!=NULL&&(memory=mm_pinned_alloc(0))!=NULL,
		"create adjacent pinned regions for merge release"))goto out;
	/* Model a merge tail whose shared reference is the last one left. */
	mm_pinned_test_set_refs(memory,1);
	pinned_merge_release_mm=mm;
	mm_pinned_test_set_release_hook(pinned_merge_release_hook);
	error=mm_pinned_merge_test_locked(mm,memory,base);
	mm_pinned_test_set_release_hook(NULL);
	pinned_merge_release_mm=NULL;
	check(!error,
		"merge adjacent pinned VMAs under mm->lock");
	check(pinned_merge_released,
		"pinned merge releases the tail region reference");
	check(!pinned_merge_release_locked,
		"pinned merge defers its final region release until mm->lock is dropped");
	if(!error){
		vm_area*area;
		spinlock_lock(&mm->lock);
		area=mm_find_area_locked(mm,base);
		if(area)area->pinned=NULL;
		spinlock_unlock(&mm->lock);
	}
out:
	mm_pinned_test_set_release_hook(NULL);
	pinned_merge_release_mm=NULL;
	if(mm)mm_unref(mm);
	if(memory)mm_pinned_unref(memory);
}

static void test_shmem_kmap_first_failure(void){
	file*fo=NULL;
	shmem_kmapping*map=NULL;
	void*address=NULL;
	if(!check(!shmem_file_create("kmap-failure",PAGE_SIZE,FILE_READ|FILE_WRITE,&fo),
		"create a one-page shmem object"))return;
	shmem_test_fail_next_page();
	check(shmem_kmap(fo,0,PAGE_SIZE,false,&map,&address)==ENOMEM&&!map&&!address,
		"shmem kmap rolls back cleanly when its first page allocation fails");
	file_unref(fo);
}

static bool clone_hook_ran;
static bool clone_hook_published;

static bool registry_contains(mm_struct*target){
	mm_struct**refs=NULL;
	size_t count=0;
	bool found=false;
	if(mm_snapshot_refs(&refs,&count))return false;
	for(size_t i=0;i<count;i++){
		if(refs[i]==target)found=true;
		mm_unref(refs[i]);
	}
	free(refs);
	return found;
}

static void clone_registry_hook(mm_struct*child){
	clone_hook_ran=true;
	clone_hook_published=registry_contains(child);
}

static void test_clone_registry_publication(void){
	mm_struct*parent=NULL,*child=NULL;
	const uintn_t base=0x32000000;
	clone_hook_ran=false;
	clone_hook_published=false;
	if(!check((parent=mm_new())!=NULL,
		"create an address space with a mapping to clone"))return;
	if(!check(!mm_map_area(
		parent,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0
	),"map the address space to clone"))goto out;
	mm_clone_test_set_pre_publish_hook(clone_registry_hook);
	child=mm_clone(parent);
	mm_clone_test_set_pre_publish_hook(NULL);
	check(clone_hook_ran,
		"mm_clone reports the child before returning it");
	check(!clone_hook_published,
		"mm_clone keeps a constructing child out of the registry");
	check(child&&registry_contains(child),
		"mm_clone publishes the completed child before returning");
out:
	if(child)mm_unref(child);
	mm_unref(parent);
}

static bool shared_eof_raises_sigbus(mm_struct*mm,uintn_t address){
	task*current=task_current();
	mm_struct*saved_mm;
	signal_state*saved_signals,*test_signals;
	fault_info fi={.addr=address,.kind=FAULT_TRANSLATION,.user=true};
	bool handled,bus_signal;
	uintn_t flags;
	if(!current||!(test_signals=signal_state_new()))return false;
	spinlock_lock(&test_signals->lock);
	test_signals->blocked|=sigmask(SIGBUS);
	spinlock_unlock(&test_signals->lock);
	saved_mm=current->mm;
	saved_signals=current->signals;
	current->mm=mm_ref(mm);
	current->signals=test_signals;
	handled=mm_user_fault(&fi);
	flags=spinlock_lock_irqsave(&test_signals->lock);
	bus_signal=(test_signals->pending&sigmask(SIGBUS))&&
		test_signals->info[SIGBUS-1].si_signo==SIGBUS&&
		test_signals->info[SIGBUS-1].si_code==BUS_ADRERR&&
		test_signals->info[SIGBUS-1].fault.si_addr==address;
	spinlock_unlock_irqrestore(&test_signals->lock,flags);
	current->signals=saved_signals;
	current->mm=saved_mm;
	mm_unref(mm);
	signal_state_free(test_signals);
	return handled&&bus_signal;
}

/* Of three pages the first was written and taken away, the second only taken away. */
static void test_lock_all_protected(void){
	mm_struct*mm=NULL;
	const uintn_t base=0x32680000;
	uint8_t value=0x43,readback=0;
	if(!check((mm=mm_new())!=NULL&&!mm_map_area(mm,base,3*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)&&
		!mm_write_user(mm,base,&value,sizeof(value))&&!mm_protect_area(mm,base,2*PAGE_SIZE,0),
		"take away a written page and an untouched one"))goto out;
	check(mm_populate_user(mm,base)==EFAULT&&mm_populate_user(mm,base+PAGE_SIZE)==EFAULT,"neither is faulted in");
	check(!mm_lock_all(mm,true,false,true,false)&&mm_mapped_pages(mm)==2,"locking everything passes over them");
	check(!mm_protect_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE)&&!mm_copy_from_user(mm,&readback,base,sizeof(readback))&&
		readback==value,"what was written is still there");
out:
	if(mm)mm_unref(mm);
}

static void test_shmem_shared_truncate_range(void){
	mm_struct*mm=NULL;
	file*fo=NULL;
	const uintn_t base=0x32600000;
	uint8_t first=0x41,second=0x42,readback=0;
	if(!check((mm=mm_new())!=NULL,
		"create an address space for shared truncate range"))return;
	if(!check(!shmem_file_create(
		"shared-truncate-range",2*PAGE_SIZE,FILE_READ|FILE_WRITE,&fo
	)&&!mm_map_area(mm,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0)&&
		!mm_write_user(mm,base,&first,sizeof(first))&&
		!mm_write_user(mm,base+PAGE_SIZE,&second,sizeof(second)),
		"map and populate a two-page shared file"))goto out;
	if(!check(!file_truncate(fo,PAGE_SIZE),
		"truncate the shared file at a page boundary"))goto out;
	check(mm_mapped_pages(mm)==1,
		"shared truncate keeps resident pages below the boundary mapped");
	check(!mm_copy_from_user(mm,&readback,base,sizeof(readback))&&readback==first,
		"shared mapping retains pages before the truncate boundary");
	check(shared_eof_raises_sigbus(mm,base+PAGE_SIZE),
		"shared mapping raises SIGBUS beyond the truncated EOF");
out:
	mm_unref(mm);
	if(fo)file_unref(fo);
}

static void test_tmpfs_shared_truncate_range(void){
	mm_struct*mm=NULL;
	file*fo=NULL;
	const uintn_t base=0x32640000;
	uint8_t first=0x51,second=0x52,readback=0;
	if(!check((mm=mm_new())!=NULL,
		"create an address space for shared tmpfs truncate"))return;
	if(!check(!file_open(
		NULL,&fo,"/dev/kreview-shared-truncate",FILE_RW|FILE_CREATE|FILE_EXCL
	)&&!file_truncate(fo,2*PAGE_SIZE)&&
		!mm_map_area(mm,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0)&&
		!mm_write_user(mm,base,&first,sizeof(first))&&
		!mm_write_user(mm,base+PAGE_SIZE,&second,sizeof(second)),
		"map and populate a two-page shared tmpfs file"))goto out;
	if(!check(!file_truncate(fo,PAGE_SIZE),
		"truncate the shared tmpfs file at a page boundary"))goto out;
	check(mm_mapped_pages(mm)==1,
		"shared tmpfs truncate keeps resident pages below the boundary mapped");
	check(!mm_copy_from_user(mm,&readback,base,sizeof(readback))&&readback==first,
		"shared tmpfs mapping retains pages before the truncate boundary");
	check(shared_eof_raises_sigbus(mm,base+PAGE_SIZE),
		"shared tmpfs mapping raises SIGBUS beyond the truncated EOF");
out:
	mm_unref(mm);
	if(fo){
		(void)file_remove(fo);
		file_unref(fo);
	}
}

static file*clone_publish_file;
static int clone_publish_error;
static completion clone_publish_start;
static completion clone_publish_done;
static task*clone_publish_task;
static bool clone_publish_lock_held;
static bool clone_publish_hook_ran;

static int clone_publish_worker(void*arg){
	(void)arg;
	(void)wait_for_completion(&clone_publish_start);
	clone_publish_error=file_truncate(clone_publish_file,PAGE_SIZE);
	complete(&clone_publish_done);
	return 0;
}

static void clone_publish_hook(mm_struct*child){
	int result;
	(void)child;
	clone_publish_hook_ran=true;
	if(!clone_publish_file)return;
	result=down_write_trylock(&clone_publish_file->f_mapping->invalidate_lock);
	clone_publish_lock_held=result==EBUSY;
	if(!result)up_write(&clone_publish_file->f_mapping->invalidate_lock);
	complete(&clone_publish_start);
}

static bool clone_publish_start_worker(void){
	completion_init(&clone_publish_start,"clone-publish-start");
	completion_init(&clone_publish_done,"clone-publish-done");
	clone_publish_lock_held=false;
	clone_publish_task=task_create_kernel_ex(
		"clone-publish",clone_publish_worker,NULL,TASK_PRIORITY_DEFAULT,false
	);
	return clone_publish_task&&!task_start(clone_publish_task);
}

static void clone_publish_finish_worker(void){
	int code=-1;
	if(!clone_publish_task)return;
	if(!clone_publish_hook_ran){
		complete(&clone_publish_start);
	}
	(void)wait_for_completion(&clone_publish_done);
	check(!task_join(clone_publish_task,&code)&&!code,
		"clone publish truncate worker completes");
	clone_publish_task=NULL;
}

static void test_clone_publish_window_truncate(void){
	mm_struct*parent=NULL,*child=NULL;
	file*fo=NULL;
	const uintn_t base=0x36000000;
	uint8_t first=0x89,second=0x9a;
	clone_publish_file=NULL;
	clone_publish_error=0;
	clone_publish_lock_held=false;
	clone_publish_hook_ran=false;
	if(!check((parent=mm_new())!=NULL,
		"create a parent address space for the clone publish window"))return;
	if(!check(!shmem_file_create(
		"clone-publish-window",2*PAGE_SIZE,FILE_READ|FILE_WRITE,&fo
	)&&!mm_map_area(parent,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0)&&
		!mm_write_user(parent,base,&first,sizeof(first))&&
		!mm_write_user(parent,base+PAGE_SIZE,&second,sizeof(second)),
		"populate a shared file for the clone publish window"))goto out;
	clone_publish_file=fo;
	if(!check(clone_publish_start_worker(),
		"start the shared clone publish truncate worker"))goto out;
	mm_clone_test_set_pre_publish_hook(clone_publish_hook);
	child=mm_clone(parent);
	mm_clone_test_set_pre_publish_hook(NULL);
	clone_publish_finish_worker();
	clone_publish_file=NULL;
	check(clone_publish_lock_held,
		"keep backing invalidation locked until the child is published");
	check(!clone_publish_error,
		"truncate the shared file after clone publication succeeds");
	check(child&&child_reads_value(child,base,first),
		"published child reads data below the truncate boundary");
	check(child&&child_drops_stale_value(child,base+PAGE_SIZE,second),
		"published child does not read a page truncated before publication");
out:
	mm_clone_test_set_pre_publish_hook(NULL);
	clone_publish_file=NULL;
	if(clone_publish_task)task_free(clone_publish_task);
	clone_publish_task=NULL;
	if(child)mm_unref(child);
	if(parent)mm_unref(parent);
	if(fo)file_unref(fo);
}

static void test_clone_publish_private_window_truncate(void){
	mm_struct*parent=NULL,*child=NULL;
	file*fo=NULL;
	const uintn_t base=0x36100000;
	uint8_t first=0x78,second=0x9a;
	size_t mapped;
	clone_publish_file=NULL;
	clone_publish_error=0;
	clone_publish_lock_held=false;
	clone_publish_hook_ran=false;
	if(!check((parent=mm_new())!=NULL,
		"create a parent address space for the private clone publish window"))return;
	if(!check(!shmem_file_create(
		"clone-publish-private-window",2*PAGE_SIZE,FILE_READ|FILE_WRITE,&fo
	)&&!mm_map_area(parent,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE,fo,0)&&
		!mm_write_user(parent,base,&first,sizeof(first))&&
		!mm_write_user(parent,base+PAGE_SIZE,&second,sizeof(second)),
		"populate a private file for the clone publish window"))goto out;
	clone_publish_file=fo;
	if(!check(clone_publish_start_worker(),
		"start the private clone publish truncate worker"))goto out;
	mm_clone_test_set_pre_publish_hook(clone_publish_hook);
	child=mm_clone(parent);
	mm_clone_test_set_pre_publish_hook(NULL);
	clone_publish_finish_worker();
	clone_publish_file=NULL;
	check(clone_publish_lock_held,
		"keep private backing invalidation locked until the child is published");
	check(!clone_publish_error,
		"truncate the private file after clone publication succeeds");
	mapped=child?mm_mapped_pages(child):0;
	check(child&&mapped==1,
		"private clone publication retains only the page below the truncate boundary");
	check(child&&child_reads_value(child,base,first),
		"published private child reads data below the truncate boundary");
	check(child&&child_drops_stale_value(child,base+PAGE_SIZE,second),
		"published private child does not read a page truncated before publication");
out:
	mm_clone_test_set_pre_publish_hook(NULL);
	clone_publish_file=NULL;
	if(clone_publish_task)task_free(clone_publish_task);
	clone_publish_task=NULL;
	if(child)mm_unref(child);
	if(parent)mm_unref(parent);
	if(fo)file_unref(fo);
}

static file*clone_truncate_file;
static size_t clone_truncate_size;
static bool clone_truncate_regrow;
static bool clone_truncate_second;
static size_t clone_truncate_second_size;
static int clone_truncate_error;

static void clone_truncate_hook(mm_struct*child){
	(void)child;
	clone_hook_ran=true;
	if(!clone_truncate_file)return;
	clone_truncate_error=file_truncate(clone_truncate_file,clone_truncate_size);
	if(!clone_truncate_error&&clone_truncate_regrow)
		clone_truncate_error=file_truncate(clone_truncate_file,PAGE_SIZE);
	if(!clone_truncate_error&&clone_truncate_second)
		clone_truncate_error=file_truncate(clone_truncate_file,clone_truncate_second_size);
}

static void test_clone_truncate_race(void){
	mm_struct*parent=NULL,*child=NULL;
	file*fo=NULL;
	const uintn_t base=0x32500000;
	uint8_t byte=0x5a;
	clone_hook_ran=false;
	clone_truncate_size=0;
	clone_truncate_regrow=false;
	clone_truncate_error=0;
	clone_truncate_file=NULL;
	if(!check((parent=mm_new())!=NULL,
		"create a parent address space for clone truncate"))return;
	if(!check(!shmem_file_create("clone-truncate",PAGE_SIZE,FILE_READ|FILE_WRITE,&fo)&&
		!mm_map_area(parent,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0)&&
		!mm_write_user(parent,base,&byte,sizeof(byte)),
		"map and populate a shared file for clone truncate"))goto out;
	clone_truncate_file=fo;
	mm_clone_test_set_hook(clone_truncate_hook);
	child=mm_clone(parent);
	mm_clone_test_set_hook(NULL);
	clone_truncate_file=NULL;
	check(clone_hook_ran&&!clone_truncate_error,
		"truncate the shared file while mm_clone is finishing");
	check(child&&child_drops_stale_value(child,base,byte),
		"clone child does not retain data cut off past the new EOF");
out:
	clone_truncate_file=NULL;
	if(child)mm_unref(child);
	mm_unref(parent);
	if(fo)file_unref(fo);
}

static void test_clone_truncate_regrow(void){
	mm_struct*parent=NULL,*child=NULL;
	file*fo=NULL;
	const uintn_t base=0x32700000;
	uint8_t byte=0x6b;
	clone_hook_ran=false;
	clone_truncate_size=0;
	clone_truncate_regrow=true;
	clone_truncate_error=0;
	clone_truncate_file=NULL;
	if(!check((parent=mm_new())!=NULL,
		"create a parent address space for clone regrow"))return;
	if(!check(!shmem_file_create("clone-regrow",PAGE_SIZE,FILE_READ|FILE_WRITE,&fo)&&
		!mm_map_area(parent,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0)&&
		!mm_write_user(parent,base,&byte,sizeof(byte)),
		"map and populate a shared file for clone regrow"))goto out;
	clone_truncate_file=fo;
	mm_clone_test_set_hook(clone_truncate_hook);
	child=mm_clone(parent);
	mm_clone_test_set_hook(NULL);
	clone_truncate_file=NULL;
	check(clone_hook_ran&&!clone_truncate_error,
		"shrink and regrow the shared file while mm_clone is finishing");
	check(child&&child_drops_stale_value(child,base,byte),
		"clone child does not retain pre-truncate data after file regrowth");
out:
	clone_truncate_file=NULL;
	if(child)mm_unref(child);
	mm_unref(parent);
	if(fo)file_unref(fo);
}

static void test_clone_private_file_inheritance(void){
	mm_struct*parent=NULL,*child=NULL;
	file*fo=NULL;
	const uintn_t base=0x32800000;
	uint8_t byte=0x7c,readback=0;
	if(!check((parent=mm_new())!=NULL,
		"create a parent address space for private file inheritance"))return;
	if(!check(!shmem_file_create("clone-private",2*PAGE_SIZE,FILE_READ|FILE_WRITE,&fo)&&
		!mm_map_area(parent,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE,fo,0)&&
		!mm_write_user(parent,base+PAGE_SIZE,&byte,sizeof(byte)),
		"populate a private file page before clone"))goto out;
	child=mm_clone(parent);
	check(child!=NULL,
		"clone a private file page without a concurrent truncate");
	if(!child)goto out;
	check(
		!mm_copy_from_user(child,&readback,base+PAGE_SIZE,sizeof(readback))&&
		readback==byte,
		"clone preserves private written file data"
	);
out:
	if(child)mm_unref(child);
	mm_unref(parent);
	if(fo)file_unref(fo);
}

static void test_clone_private_file_truncate(void){
	mm_struct*parent=NULL,*child=NULL;
	file*fo=NULL;
	const uintn_t base=0x32900000;
	uint8_t byte=0x8d;
	clone_hook_ran=false;
	clone_truncate_size=0;
	clone_truncate_regrow=false;
	clone_truncate_error=0;
	clone_truncate_file=NULL;
	if(!check((parent=mm_new())!=NULL,
		"create a parent address space for private file truncate"))return;
	if(!check(!shmem_file_create("clone-private-truncate",2*PAGE_SIZE,FILE_READ|FILE_WRITE,&fo)&&
		!mm_map_area(parent,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE,fo,0)&&
		!mm_write_user(parent,base+PAGE_SIZE,&byte,sizeof(byte)),
		"populate a private file page before truncate"))goto out;
	clone_truncate_file=fo;
	mm_clone_test_set_hook(clone_truncate_hook);
	child=mm_clone(parent);
	mm_clone_test_set_hook(NULL);
	clone_truncate_file=NULL;
	check(clone_hook_ran&&!clone_truncate_error,
		"shrink the private file while mm_clone is finishing");
	check(child&&child_drops_stale_value(child,base+PAGE_SIZE,byte),
		"clone child does not retain private data invalidated by the truncate");
out:
	clone_truncate_file=NULL;
	if(child)mm_unref(child);
	mm_unref(parent);
	if(fo)file_unref(fo);
}

static void test_clone_private_file_partial_truncate(void){
	mm_struct*parent=NULL,*child=NULL;
	file*fo=NULL;
	const uintn_t base=0x32b00000;
	uint8_t first=0x11,second=0x22;
	clone_hook_ran=false;
	clone_truncate_size=PAGE_SIZE;
	clone_truncate_regrow=false;
	clone_truncate_error=0;
	clone_truncate_file=NULL;
	if(!check((parent=mm_new())!=NULL,
		"create a parent address space for private partial truncate"))return;
	if(!check(!shmem_file_create(
		"clone-private-partial",2*PAGE_SIZE,FILE_READ|FILE_WRITE,&fo
	)&&!mm_map_area(parent,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE,fo,0)&&
		!mm_write_user(parent,base,&first,sizeof(first))&&
		!mm_write_user(parent,base+PAGE_SIZE,&second,sizeof(second)),
		"populate two private file pages before partial truncate"))goto out;
	clone_truncate_file=fo;
	mm_clone_test_set_hook(clone_truncate_hook);
	child=mm_clone(parent);
	mm_clone_test_set_hook(NULL);
	clone_truncate_file=NULL;
	check(clone_hook_ran&&!clone_truncate_error,
		"shrink one private file page while mm_clone is finishing");
	check(child&&child_reads_value(child,base,first),
		"clone preserves private data below the shrink boundary");
	check(child&&child_drops_stale_value(child,base+PAGE_SIZE,second),
		"clone drops private data past the shrink boundary");
out:
	clone_truncate_file=NULL;
	if(child)mm_unref(child);
	mm_unref(parent);
	if(fo)file_unref(fo);
}

static void test_clone_private_file_grow(void){
	mm_struct*parent=NULL,*child=NULL;
	file*fo=NULL;
	const uintn_t base=0x32c00000;
	uint8_t first=0x33,second=0x44;
	clone_hook_ran=false;
	clone_truncate_size=3*PAGE_SIZE;
	clone_truncate_regrow=false;
	clone_truncate_error=0;
	clone_truncate_file=NULL;
	if(!check((parent=mm_new())!=NULL,
		"create a parent address space for private file grow"))return;
	if(!check(!shmem_file_create("clone-private-grow",2*PAGE_SIZE,FILE_READ|FILE_WRITE,&fo)&&
		!mm_map_area(parent,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE,fo,0)&&
		!mm_write_user(parent,base,&first,sizeof(first))&&
		!mm_write_user(parent,base+PAGE_SIZE,&second,sizeof(second)),
		"populate two private file pages before grow"))goto out;
	clone_truncate_file=fo;
	mm_clone_test_set_hook(clone_truncate_hook);
	child=mm_clone(parent);
	mm_clone_test_set_hook(NULL);
	clone_truncate_file=NULL;
	check(clone_hook_ran&&!clone_truncate_error,
		"grow the private file while mm_clone is finishing");
	check(child&&child_reads_value(child,base,first)&&
		child_reads_value(child,base+PAGE_SIZE,second),
		"a growing truncate preserves inherited private data");
out:
	clone_truncate_file=NULL;
	if(child)mm_unref(child);
	mm_unref(parent);
	if(fo)file_unref(fo);
}

static void test_clone_tmpfs_truncate(void){
	mm_struct*parent=NULL,*child=NULL;
	file*fo=NULL;
	const uintn_t base=0x32a00000;
	uint8_t byte=0x9e;
	clone_hook_ran=false;
	clone_truncate_size=0;
	clone_truncate_regrow=false;
	clone_truncate_error=0;
	clone_truncate_file=NULL;
	if(!check((parent=mm_new())!=NULL,
		"create a parent address space for tmpfs truncate"))return;
	if(!check(!file_open(
		NULL,&fo,"/dev/kreview-clone-tmpfs",FILE_RW|FILE_CREATE|FILE_EXCL
	)&&!file_truncate(fo,PAGE_SIZE)&&
		!mm_map_area(parent,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0)&&
		!mm_write_user(parent,base,&byte,sizeof(byte)),
		"map and populate a shared tmpfs file for clone truncate"))goto out;
	clone_truncate_file=fo;
	mm_clone_test_set_hook(clone_truncate_hook);
	child=mm_clone(parent);
	mm_clone_test_set_hook(NULL);
	clone_truncate_file=NULL;
	check(clone_hook_ran&&!clone_truncate_error,
		"truncate the tmpfs file while mm_clone is finishing");
	check(child&&child_drops_stale_value(child,base,byte),
		"clone child does not retain tmpfs data invalidated by truncate");
out:
	clone_truncate_file=NULL;
	if(child)mm_unref(child);
	mm_unref(parent);
	if(fo){
		(void)file_remove(fo);
		file_unref(fo);
	}
}

static void test_clone_private_file_double_truncate(void){
	mm_struct*parent=NULL,*child=NULL;
	file*fo=NULL;
	const uintn_t base=0x32d00000;
	uint8_t first=0x10,second=0x20,third=0x30;
	clone_hook_ran=false;
	clone_truncate_size=2*PAGE_SIZE;
	clone_truncate_regrow=false;
	clone_truncate_second=true;
	clone_truncate_second_size=PAGE_SIZE;
	clone_truncate_error=0;
	clone_truncate_file=NULL;
	if(!check((parent=mm_new())!=NULL,
		"create a parent address space for double private truncate"))return;
	if(!check(!shmem_file_create(
		"clone-private-double",3*PAGE_SIZE,FILE_READ|FILE_WRITE,&fo
	)&&!mm_map_area(parent,base,3*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE,fo,0)&&
		!mm_write_user(parent,base,&first,sizeof(first))&&
		!mm_write_user(parent,base+PAGE_SIZE,&second,sizeof(second))&&
		!mm_write_user(parent,base+2*PAGE_SIZE,&third,sizeof(third)),
		"populate three private file pages before double truncate"))goto out;
	clone_truncate_file=fo;
	mm_clone_test_set_hook(clone_truncate_hook);
	child=mm_clone(parent);
	mm_clone_test_set_hook(NULL);
	clone_truncate_file=NULL;
	clone_truncate_second=false;
	check(clone_hook_ran&&!clone_truncate_error,
		"shrink a private file twice while mm_clone is finishing");
	check(child&&child_reads_value(child,base,first),
		"multiple private shrinks preserve data below the minimum boundary");
	check(child&&child_drops_stale_value(child,base+PAGE_SIZE,second)&&
		child_drops_stale_value(child,base+2*PAGE_SIZE,third),
		"multiple private shrinks drop data past the final boundary");
out:
	clone_truncate_file=NULL;
	clone_truncate_second=false;
	if(child)mm_unref(child);
	mm_unref(parent);
	if(fo)file_unref(fo);
}

static file*clone_split_file;
static uintn_t clone_split_base;
static bool clone_split_ok;
static int clone_split_error;

static void clone_split_hook(mm_struct*child){
	vm_area*head,*tail;
	if(mm_protect_area(child,clone_split_base+PAGE_SIZE,PAGE_SIZE,VM_READ)){
		clone_split_error=EIO;
		return;
	}
	spinlock_lock(&child->lock);
	head=mm_find_area_locked(child,clone_split_base);
	tail=mm_find_area_locked(child,clone_split_base+PAGE_SIZE);
	clone_split_ok=head&&tail&&head->start!=tail->start;
	spinlock_unlock(&child->lock);
	clone_split_error=file_truncate(clone_split_file,PAGE_SIZE);
}

static void test_clone_split_generation(void){
	mm_struct*parent=NULL,*child=NULL;
	file*fo=NULL;
	const uintn_t base=0x32e00000;
	uint8_t byte=0x55;
	clone_split_file=NULL;
	clone_split_base=base;
	clone_split_ok=false;
	clone_split_error=0;
	if(!check((parent=mm_new())!=NULL,
		"create a parent address space for clone split"))return;
	if(!check(!shmem_file_create("clone-split",2*PAGE_SIZE,FILE_READ|FILE_WRITE,&fo)&&
		!file_truncate(fo,PAGE_SIZE)&&!file_truncate(fo,2*PAGE_SIZE)&&
		!mm_map_area(parent,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0)&&
		!mm_write_user(parent,base+PAGE_SIZE,&byte,sizeof(byte)),
		"map and populate a shared file for clone split"))goto out;
	clone_split_file=fo;
	mm_clone_test_set_hook(clone_split_hook);
	child=mm_clone(parent);
	mm_clone_test_set_hook(NULL);
	clone_split_file=NULL;
	check(clone_split_ok,
		"split clone tails remain distinct before a backing truncate");
	check(!clone_split_error,
		"truncate the split clone backing before publication");
	check(child&&child_drops_stale_value(child,base+PAGE_SIZE,byte),
		"split clone tails drop data invalidated by the truncate");
out:
	clone_split_file=NULL;
	if(child)mm_unref(child);
	mm_unref(parent);
	if(fo)file_unref(fo);
}

static void test_clone_private_historical_shrink(void){
	mm_struct*parent=NULL,*child=NULL;
	file*fo=NULL;
	const uintn_t base=0x32f00000;
	uint8_t first=0x61,second=0x62;
	clone_hook_ran=false;
	clone_truncate_size=2*PAGE_SIZE;
	clone_truncate_regrow=false;
	clone_truncate_second=false;
	clone_truncate_error=0;
	clone_truncate_file=NULL;
	if(!check((parent=mm_new())!=NULL,
		"create a parent address space for historical shrink"))return;
	if(!check(!shmem_file_create(
		"clone-private-historical",3*PAGE_SIZE,FILE_READ|FILE_WRITE,&fo
	)&&!file_truncate(fo,0)&&!file_truncate(fo,3*PAGE_SIZE)&&
		!mm_map_area(parent,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE,fo,0)&&
		!mm_write_user(parent,base,&first,sizeof(first))&&
		!mm_write_user(parent,base+PAGE_SIZE,&second,sizeof(second)),
		"prepare private data after an older shrink and regrow"))goto out;
	clone_truncate_file=fo;
	mm_clone_test_set_hook(clone_truncate_hook);
	child=mm_clone(parent);
	mm_clone_test_set_hook(NULL);
	clone_truncate_file=NULL;
	check(clone_hook_ran&&!clone_truncate_error,
		"shrink to two pages while cloning after historical regrowth");
	check(child&&child_reads_value(child,base,first)&&
		child_reads_value(child,base+PAGE_SIZE,second),
		"historical shrink preserves private data below the new EOF");
out:
	clone_truncate_file=NULL;
	if(child)mm_unref(child);
	mm_unref(parent);
	if(fo)file_unref(fo);
}

static uintn_t mempolicy_fault_address;
static mm_struct*mempolicy_fault_mm;
static bool mempolicy_hook_ran;
static int mempolicy_hook_error;

static void mempolicy_unlock_hook(mm_struct*mm,uintn_t address){
	mempolicy_hook_ran=true;
	if(mm!=mempolicy_fault_mm||address!=mempolicy_fault_address)return;
	mempolicy_hook_error=mm_unmap_area(mm,address,PAGE_SIZE);
}

static void test_page_nid_after_unlock(void){
	mm_struct*mm=mm_new();
	const uintn_t base=0x33000000;
	unsigned nid=NUMA_NO_NODE;
	uint8_t byte=0x5a;
	int error;
	if(!check(mm!=NULL,"create an address space for mm_page_nid"))return;
	if(!check(!mm_map_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)&&
		!mm_write_user(mm,base,&byte,sizeof(byte)),"populate a page for mm_page_nid")){
		mm_unref(mm);
		return;
	}
	mempolicy_fault_address=base;
	mempolicy_fault_mm=mm;
	mempolicy_hook_ran=false;
	mempolicy_hook_error=0;
	mm_mempolicy_test_set_unlock_hook(mempolicy_unlock_hook);
	error=mm_page_nid(mm,base,&nid,false);
	mm_mempolicy_test_set_unlock_hook(NULL);
	check(mempolicy_hook_ran&&!mempolicy_hook_error,
		"mm_page_nid unlocks before the mapping is removed");
	check(!error&&nid<NUMA_MAX_NODES,
		"mm_page_nid keeps the node copied while holding mm->lock");
	mm_unref(mm);
}

static void test_get_mempolicy_after_unlock(void){
	task*current=task_current();
	mm_struct*mm=NULL,*saved=NULL;
	const uintn_t target=0x34000000,output=0x34001000;
	uint8_t byte=0x5a;
	int value=-1,readback=-1;
	intn_t result,missing_result;
	bool attached=false;
	if(!check(current!=NULL,"find the task for get_mempolicy"))return;
	if(!check((mm=mm_new())!=NULL,"create an address space for get_mempolicy"))return;
	if(!check(!mm_map_area(mm,target,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)&&
		!mm_map_area(mm,output,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)&&
		!mm_write_user(mm,target,&byte,sizeof(byte))&&
		!mm_write_user(mm,output,&value,sizeof(value)),
		"prepare target and result pages for get_mempolicy"))goto out;
	saved=current->mm;
	current->mm=mm_ref(mm);
	attached=true;
	mempolicy_fault_address=target;
	mempolicy_fault_mm=mm;
	mempolicy_hook_ran=false;
	mempolicy_hook_error=0;
	mm_mempolicy_test_set_unlock_hook(mempolicy_unlock_hook);
	result=syscall_dispatch(
		SYS_get_mempolicy,output,0,0,target,MPOL_F_ADDR|MPOL_F_NODE,0
	);
	mm_mempolicy_test_set_unlock_hook(NULL);
	missing_result=syscall_dispatch(
		SYS_get_mempolicy,output,0,0,target,MPOL_F_ADDR|MPOL_F_NODE,0
	);
	current->mm=saved;
	mm_unref(mm);
	attached=false;
	check(mempolicy_hook_ran&&!mempolicy_hook_error,
		"get_mempolicy unlocks before the target mapping is removed");
	check(result>=0,
		"get_mempolicy returns the copied node after mm->lock is dropped");
	check(!mm_copy_from_user(mm,&readback,output,sizeof(readback))&&readback>=0,
		"get_mempolicy writes a valid node to the result page");
	check(missing_result==-EFAULT,
		"get_mempolicy preserves EFAULT for an unmapped address");
out:
	if(attached){
		current->mm=saved;
		mm_unref(mm);
	}
	mm_unref(mm);
}

static void test_get_mempolicy_error_release(void){
	task*current=task_current();
	mm_struct*mm=NULL,*saved=NULL;
	mempolicy_t*policy=mempolicy_create(MPOL_LOCAL,0,NULL);
	file*fo=NULL;
	const uintn_t base=0x35000000,target=base+PAGE_SIZE;
	unsigned before;
	intn_t result;
	bool attached=false;
	if(!check(current!=NULL&&policy!=NULL,
		"create a task and policy for get_mempolicy cleanup"))goto out;
	if(!check((mm=mm_new())!=NULL&&
		!shmem_file_create("get-mempolicy-eof",PAGE_SIZE,FILE_READ|FILE_WRITE,&fo)&&
		!mm_map_area(mm,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0)&&
		!mempolicy_bind_vma(mm,target,PAGE_SIZE,policy),
		"map a shared file past EOF and bind a VMA policy"))goto out;
	file_unref(fo);
	fo=NULL;
	saved=current->mm;
	current->mm=mm_ref(mm);
	attached=true;
	before=policy->refs;
	result=syscall_dispatch(
		SYS_get_mempolicy,0,0,0,target,MPOL_F_ADDR|MPOL_F_NODE,0
	);
	current->mm=saved;
	mm_unref(mm);
	attached=false;
	check(result==-EFAULT,
		"get_mempolicy rejects a page-node lookup past shared-file EOF");
	check(policy->refs==before,
		"get_mempolicy releases its VMA policy after a page-node error");
out:
	if(attached){
		current->mm=saved;
		mm_unref(mm);
	}
	if(fo)file_unref(fo);
	mempolicy_put(policy);
	mm_unref(mm);
}

static int kreview_mm_selftest(void){
	passed=failed=0;
	log_info("=== kreview mm regression self test start ===");
	test_task_clone_retry_error();
	test_deferred_vma_release();
	test_pinned_merge_final_release();
	test_shmem_kmap_first_failure();
	test_clone_publish_window_truncate();
	test_clone_publish_private_window_truncate();
	test_clone_registry_publication();
	test_clone_truncate_race();
	test_clone_truncate_regrow();
	test_lock_all_protected();
	test_shmem_shared_truncate_range();
	test_tmpfs_shared_truncate_range();
	test_clone_private_file_inheritance();
	test_clone_private_file_truncate();
	test_clone_private_file_partial_truncate();
	test_clone_private_file_grow();
	test_clone_tmpfs_truncate();
	test_clone_private_file_double_truncate();
	test_clone_split_generation();
	test_clone_private_historical_shrink();
	test_page_nid_after_unlock();
	test_get_mempolicy_after_unlock();
	test_get_mempolicy_error_release();
	log_info("=== kreview mm regression self test done: %u passed, %u failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(kreview_mm,"kreview-mm","Kernel review mm regressions",kreview_mm_selftest,SELFTEST_DEFAULT);
