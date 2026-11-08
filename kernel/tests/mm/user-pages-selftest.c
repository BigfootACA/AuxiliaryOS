/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "user-pages-test"
#include<kernel/mm/vma.h>
#include<kernel/mm/user-pages.h>
#include<kernel/mm/notifier.h>
#include<kernel/mm/page.h>
#include<kernel/mm/memory.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<mmu.h>

#define PIN_ADDRESS 0x1400000

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static uintn_t physical(mm_struct*mm,uintn_t address){
	spinlock_lock(&mm->lock);
	uint8_t level=0;
	table_desc*entry=mmu_lookup_map_in(mm->root,address,&level);
	uintn_t result=entry&&entry->valid&&level==MMU_LAST_LEVEL?ADDR_FROM_PAGE(entry->page):UINTN_MAX;
	spinlock_unlock(&mm->lock);
	return result;
}

static void cow_and_exit(void){
	mm_struct*mm=mm_new(),*child=NULL;
	mm_user_pages*pin=NULL,*readonly=NULL,*sparse=NULL;
	uint32_t word=0x12345678,read=0;
	if(!check(mm!=NULL,"create a source address space"))return;
	if(!check(!mm_map_area(mm,PIN_ADDRESS,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0),"declare ordinary anonymous RAM"))goto done;
	check(!mm_write_user(mm,PIN_ADDRESS,&word,sizeof(word)),"populate ordinary source RAM");
	child=mm_clone(mm);
	if(!check(child!=NULL,"fork source RAM before writable pinning"))goto done;
	pin=mm_user_pages_pin(mm,PIN_ADDRESS,2*PAGE_SIZE,MM_PIN_READ|MM_PIN_WRITE);
	if(!check(pin!=NULL,"pin ordinary pages after resolving writable CoW"))goto done;
	uintn_t owned=mm_user_pages_phys(pin,0);
	check(mm_user_pages_valid(pin)&&mm_user_pages_size(pin)==2*PAGE_SIZE,"a complete pin captures actual source extent and validity");
	check(owned!=physical(child,PIN_ADDRESS),"writable pin never exposes a child's private CoW frame");
	word=0x55667788;
	check(!mm_copy_to_user(mm,PIN_ADDRESS,&word,sizeof(word))&&mm_user_pages_valid(pin),"kernel writes to an already-writable pinned PTE do not fabricate CoW");
	check(*(uint32_t*)mm_phys_to_virt(owned)==word,"the pin sees writes through the source mapping");
	*(uint32_t*)mm_phys_to_virt(owned)=0xabcdef12;
	check(!mm_copy_from_user(mm,&read,PIN_ADDRESS,sizeof(read))&&read==0xabcdef12,"writes through the owned frame reach the parent");
	check(!mm_copy_from_user(child,&read,PIN_ADDRESS,sizeof(read))&&read==0x12345678,"guest-style frame writes preserve child CoW isolation");
	check(mm_migrate_user_page(mm,PIN_ADDRESS)==EAGAIN,"pinned frames cannot be migrated behind a secondary mapping");
	check(!mm_protect_area(mm,PIN_ADDRESS+PAGE_SIZE,PAGE_SIZE,0)&&!mm_user_pages_valid(pin),"protection changes synchronously invalidate an existing pin");
	check(!mm_user_pages_pin(mm,PIN_ADDRESS,2*PAGE_SIZE,MM_PIN_READ)&&errno==EFAULT,"strict pin rejects a protected source page");
	sparse=mm_user_pages_pin_sparse(mm,PIN_ADDRESS,3*PAGE_SIZE,MM_PIN_READ|MM_PIN_WRITE);
	check(
		sparse&&mm_user_pages_phys(sparse,1)==UINTN_MAX&&mm_user_pages_phys(sparse,2)==UINTN_MAX,
		"sparse regions retain protected and unmapped pages as explicit holes"
	);
	check(!mm_protect_area(mm,PIN_ADDRESS,PAGE_SIZE,VM_READ),"change source page to read-only");
	readonly=mm_user_pages_pin_sparse(mm,PIN_ADDRESS,PAGE_SIZE,MM_PIN_READ|MM_PIN_WRITE);
	check(
		readonly&&mm_user_pages_phys(readonly,0)!=UINTN_MAX&&!mm_user_pages_page_writable(readonly,0),
		"sparse writable regions retain a read-only frame without granting write access"
	);
	mm_user_pages_unref(readonly);
	readonly=NULL;
	mm_user_pages_unref(sparse);
	sparse=NULL;
	mm_unref(mm);
	check(mm->released&&!mm->root&&!mm->mapped_pages,"object-only pin references do not postpone MM page-table teardown");
	check(!mm_user_pages_valid(pin)&&page_ref_read(phys_to_page(owned))==1,"MM exit retires mapping authority while the pin alone retains its frame");
	check(*(uint32_t*)mm_phys_to_virt(owned)==0xabcdef12,"retained frame data survives source exit");
	check(!mm_user_pages_pin(mm,PIN_ADDRESS,PAGE_SIZE,MM_PIN_READ)&&errno==ESRCH,"an exited MM cannot be pinned again");
	mm=NULL;
done:
	mm_user_pages_unref(readonly);
	mm_user_pages_unref(sparse);
	mm_user_pages_unref(pin);
	mm_unref(child);
	mm_unref(mm);
}

typedef struct notify_probe{
	mm_notifier subscription;
	unsigned starts;
	unsigned ends;
	unsigned depth;
	bool saw_writable;
	bool saw_readonly;
	bool fail;
}notify_probe;

static int probe_start(mm_notifier*subscription,const mm_invalidation*range){
	notify_probe*probe=subscription->private;
	probe->starts++;
	if(probe->fail)return EBUSY;
	probe->depth++;
	uint8_t level=0;
	table_desc*entry=mmu_lookup_map_in(range->mm->root,PIN_ADDRESS,&level);
	probe->saw_writable=entry&&entry->valid&&mmu_leaf_writable(entry);
	return 0;
}

static void probe_end(mm_notifier*subscription,const mm_invalidation*range){
	notify_probe*probe=subscription->private;
	probe->ends++;
	probe->depth--;
	uint8_t level=0;
	table_desc*entry=mmu_lookup_map_in(range->mm->root,PIN_ADDRESS,&level);
	probe->saw_readonly=entry&&entry->valid&&!mmu_leaf_writable(entry);
}

static const mm_notifier_ops probe_ops={.start=probe_start,.end=probe_end};

static void notifier_test(void){
	mm_struct*mm=mm_new();
	notify_probe good={0},bad={.fail=true};
	uint32_t read=0,word=17;
	unsigned char resident=0;
	if(!check(mm!=NULL,"create notifier source"))return;
	check(!mm_map_area(mm,PIN_ADDRESS,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0),"prepare notifier mapping");
	check(!mm_write_user(mm,PIN_ADDRESS,&word,sizeof(word)),"back notifier test mapping");
	bad.subscription=(mm_notifier){.ops=&probe_ops,.private=&bad,.start=PIN_ADDRESS,.end=PIN_ADDRESS+PAGE_SIZE};
	good.subscription=(mm_notifier){.ops=&probe_ops,.private=&good,.start=PIN_ADDRESS,.end=PIN_ADDRESS+PAGE_SIZE};
	check(!mm_notifier_register(mm,&bad.subscription)&&!mm_notifier_register(mm,&good.subscription),"register independent source-MM observers");
	check(mm_protect_area(mm,PIN_ADDRESS,PAGE_SIZE,VM_READ)==EBUSY,"a failed invalidation aborts the source PTE mutation");
	check(
		good.starts==1&&good.ends==1&&!good.depth&&good.saw_writable&&!good.saw_readonly,
		"earlier successful callbacks are balanced on a later callback failure"
	);
	check(
		mm_unmap_area(mm,PIN_ADDRESS,PAGE_SIZE)==EBUSY,
		"a failed invalidation aborts unmap before changing the mapping"
	);
	check(
		good.starts==2&&good.ends==2&&!good.depth&&good.saw_writable&&
		!good.saw_readonly,
		"earlier callbacks are balanced when an unmap observer rejects"
	);
	check(
		!mm_mincore_pages(mm,PIN_ADDRESS,PAGE_SIZE,&resident)&&resident==1&&
		!mm_copy_from_user(mm,&read,PIN_ADDRESS,sizeof(read))&&read==word,
		"a rejected unmap preserves its VMA, PTE and contents"
	);
	mm_notifier_unregister(&bad.subscription);
	check(
		!mm_protect_area(mm,PIN_ADDRESS,PAGE_SIZE,VM_READ),
		"protection mutation succeeds after removing the rejecting observer"
	);
	check(
		good.starts==3&&good.ends==3&&!good.depth&&good.saw_writable&&
		good.saw_readonly,
		"start and end bracket the PTE permission change"
	);
	check(
		!mm_unmap_area(mm,PIN_ADDRESS,PAGE_SIZE),
		"unmap succeeds after removing the rejecting observer"
	);
	check(
		mm_mincore_pages(mm,PIN_ADDRESS,PAGE_SIZE,&resident)==ENOMEM&&
		mm_copy_from_user(mm,&read,PIN_ADDRESS,sizeof(read))==EFAULT,
		"a successful unmap removes its VMA and PTE"
	);
	check(
		good.starts==4&&good.ends==4&&!good.depth,
		"successful unmap completes its notifier callbacks"
	);
	mm_notifier_unregister(&good.subscription);
	mm_unref(mm);
}

static void remap_test(void){
	mm_struct*mm=mm_new();
	mm_user_pages*pin=NULL;
	if(!check(mm!=NULL,"create remap source"))return;
	check(!mm_map_area(mm,PIN_ADDRESS,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0),"declare movable source RAM");
	check(!mm_map_area(mm,PIN_ADDRESS+2*PAGE_SIZE,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0),"force growth to move rather than overwrite a neighbor");
	uint32_t value=0xaabbccdd,read=0;
	check(!mm_write_user(mm,PIN_ADDRESS+PAGE_SIZE,&value,sizeof(value)),"populate the movable second page");
	pin=mm_user_pages_pin(mm,PIN_ADDRESS,2*PAGE_SIZE,MM_PIN_READ|MM_PIN_WRITE);
	if(!check(pin!=NULL,"retain old source frame ownership across mremap"))goto done;
	uintn_t target=mm_remap_area(mm,PIN_ADDRESS,2*PAGE_SIZE,3*PAGE_SIZE,true);
	check(target&&target!=PIN_ADDRESS&&!mm_user_pages_valid(pin),"mremap retires old source leases before moving mappings");
	if(target){
		check(!mm_copy_from_user(mm,&read,target+PAGE_SIZE,sizeof(read))&&read==value,"locked remap preserves the actual page data");
		check(mm_copy_from_user(mm,&read,PIN_ADDRESS,sizeof(read))==EFAULT,"remap removes the source VA");
		check(page_ref_read(phys_to_page(mm_user_pages_phys(pin,1)))>=2,"new PTE and retired pin each retain the moved physical page");
		check(!mm_protect_area(mm,target+PAGE_SIZE,PAGE_SIZE,VM_READ),"split the moved mapping by protection");
		check(mm_remap_area(mm,target,2*PAGE_SIZE,PAGE_SIZE,false)==target,"shrink across protection-split VMAs in place");
		check(!mm_find_area(mm,target+PAGE_SIZE)&&mm_find_area(mm,target+2*PAGE_SIZE),"shrink removes only its specified tail range");
	}
done:
	mm_unref(mm);
	mm_user_pages_unref(pin);
}

static void batched_pin_test(void){
	mm_struct*mm=mm_new(),*child=NULL;
	mm_user_pages*pin=NULL;
	if(!check(mm!=NULL,"create a source exceeding one construction batch"))return;
	check(!mm_map_area(mm,PIN_ADDRESS,96*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0),"declare a multi-batch private source");
	uint32_t value=0x31527183,read=0;
	check(!mm_write_user(mm,PIN_ADDRESS+64*PAGE_SIZE,&value,sizeof(value)),"populate data in the second batch");
	child=mm_clone(mm);
	if(!check(child!=NULL,"fork before multi-batch writable CoW pinning"))goto done;
	pin=mm_user_pages_pin(mm,PIN_ADDRESS,96*PAGE_SIZE,MM_PIN_READ|MM_PIN_WRITE);
	if(!check(pin&&mm_user_pages_valid(pin)&&mm_user_pages_size(pin)==96*PAGE_SIZE,"construction yields and resumes with a complete valid pin"))goto done;
	uintn_t frame=mm_user_pages_phys(pin,64);
	check(frame!=UINTN_MAX&&*(uint32_t*)mm_phys_to_virt(frame)==value,"second-batch storage survives CoW and construction rescheduling");
	*(uint32_t*)mm_phys_to_virt(frame)=0xabcdef01;
	check(!mm_copy_from_user(child,&read,PIN_ADDRESS+64*PAGE_SIZE,sizeof(read))&&read==value,"multi-batch pin writes remain private from the forked child");
	check(
		!mm_protect_area(mm,PIN_ADDRESS+65*PAGE_SIZE,PAGE_SIZE,0)&&!mm_user_pages_valid(pin),
		"a later second-batch PTE change invalidates the complete snapshot"
	);
done:
	mm_user_pages_unref(pin);
	mm_unref(child);
	mm_unref(mm);
}

static void file_test(void){
	file*fo=NULL;
	mm_struct*mm=mm_new();
	mm_user_pages*old=NULL,*fresh=NULL;
	if(!check(mm!=NULL,"create shared-file source MM"))return;
	if(!check(!file_open(NULL,&fo,"/tmp/user-pages-ram",FILE_CREATE|FILE_RW|FILE_EXCL),"create ordinary tmpfs RAM backing"))goto done;
	check(!file_truncate(fo,2*PAGE_SIZE),"size shared-file RAM");
	check(!mm_map_area(mm,PIN_ADDRESS,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0),"map an ordinary shared file");
	old=mm_user_pages_pin(mm,PIN_ADDRESS,2*PAGE_SIZE,MM_PIN_READ|MM_PIN_WRITE);
	if(!check(old!=NULL,"pin actual shared-file pages"))goto done;
	uintn_t original=mm_user_pages_phys(old,0);
	*(uint32_t*)mm_phys_to_virt(original)=0x778899aa;
	uint32_t read=0;
	check(!file_pread(fo,0,&read,sizeof(read))&&read==0x778899aa,"frame writes update the real shared file");
	check(!file_truncate(fo,0)&&!mm_user_pages_valid(old),"file truncation revokes shared mapping pins");
	check(!mm->mapped_pages&&page_ref_read(phys_to_page(original))==1,"truncate retires PTEs and drops only the file's ownership reference");
	check(!mm_user_pages_pin(mm,PIN_ADDRESS,PAGE_SIZE,MM_PIN_READ)&&errno==EFAULT,"strict pin observes file EOF after truncation");
	check(!file_truncate(fo,2*PAGE_SIZE),"regrow the truncated file");
	fresh=mm_user_pages_pin(mm,PIN_ADDRESS,2*PAGE_SIZE,MM_PIN_READ|MM_PIN_WRITE);
	if(!check(fresh!=NULL,"fault new shared storage after regrowth"))goto done;
	uintn_t next=mm_user_pages_phys(fresh,0);
	check(next!=original&&!*(uint32_t*)mm_phys_to_virt(next),"regrowth uses fresh zeroed storage while old pins remain owned");
	*(uint32_t*)mm_phys_to_virt(next)=0x10203040;
	mm_unref(mm);
	mm=NULL;
	check(!file_remove(fo),"unlink shared RAM after source exit");
	file_unref(fo);
	fo=NULL;
	check(page_ref_read(phys_to_page(next))==1&&*(uint32_t*)mm_phys_to_virt(next)==0x10203040,"node destruction preserves pages retained solely by a user pin");
done:
	mm_unref(mm);
	if(fo){
		(void)file_remove(fo);
		file_unref(fo);
	}
	mm_user_pages_unref(fresh);
	mm_user_pages_unref(old);
}

static int user_pages_selftest(void){
	passed=failed=0;
	cow_and_exit();
	notifier_test();
	remap_test();
	batched_pin_test();
	file_test();
	log_info("user page pin self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(user_pages,"user-pages","user RAM pins and paired MM invalidation",user_pages_selftest,SELFTEST_DEFAULT);
