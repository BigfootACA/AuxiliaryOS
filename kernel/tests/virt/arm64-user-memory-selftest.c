/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Execute from ordinary user RAM and revoke active secondary translations. */

#define TAG "virt-user-test"
#include<kernel/virt/user-memory.h>
#include<arch/arm64/native-virt.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/page.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/memory.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define USER_HOST_CODE 0x2400000
#define USER_HOST_DATA 0x2500000
#define USER_HOST_FILE 0x2600000
#define USER_GUEST_CODE UINT64_C(0x18000000)
#define USER_GUEST_DATA UINT64_C(0x18001000)
#define USER_GUEST_FILE UINT64_C(0x19000000)
#define USER_BUDGET 10000

extern char native_fixture_start[],native_fixture_end[],native_fixture_load[];
extern char native_fixture_store[],native_fixture_signal_loop[];

typedef struct user_fixture{
	mm_struct*mm;
	virt_vm*vm;
	virt_vcpu*vcpu;
	virt_user_memory*source;
	file*fo;
	page*guards[3];
	arm64_native_state state;
}user_fixture;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void state_at(user_fixture*f,char*entry,uint64_t target,uint64_t value){
	memzero(&f->state,sizeof(f->state));
	f->state.pc=USER_GUEST_CODE+(entry-native_fixture_start);
	f->state.pstate=ARM64_NATIVE_PSTATE_EL1H|0x3c0;
	f->state.sp_el1=USER_GUEST_DATA+PAGE_SIZE;
	f->state.sys[NATIVE_SCTLR]=UINT64_C(0x30d00800);
	f->state.sys[NATIVE_CPACR]=UINT64_C(3)<<20;
	f->state.x[0]=USER_GUEST_DATA;
	f->state.x[1]=target;
	f->state.x[2]=value;
}

static bool access_guest(user_fixture*f,char*entry,virt_exit_reason reason,uint64_t target,uint64_t value){
	state_at(f,entry,target,value);
	if(virt_vcpu_set_state(f->vcpu,&f->state,sizeof(f->state)))return false;
	virt_exit exit={0};
	int result=0;
	for(unsigned attempt=0;attempt<64;attempt++){
		result=virt_vcpu_run(f->vcpu,USER_BUDGET,&exit);
		if(result||exit.reason!=VIRT_EXIT_INTERRUPT)break;
	}
	if(result||exit.reason!=reason){
		log_error("guest memory access returned %d exit %u expected %u",result,exit.reason,reason);
		return false;
	}
	return !virt_vcpu_get_state(f->vcpu,&f->state,sizeof(f->state));
}

static int prepare(user_fixture*f){
	f->mm=mm_new();
	f->vm=virt_vm_create(arm64_native_engine_kind(),32);
	if(!f->mm||!f->vm)return errno?:ENOMEM;
	int result=mm_map_area(f->mm,USER_HOST_CODE,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0);
	if(result)return result;
	size_t length=native_fixture_end-native_fixture_start;
	if(length>PAGE_SIZE)return E2BIG;
	if((result=mm_write_user(f->mm,USER_HOST_CODE,native_fixture_start,length)))return result;
	result=mm_map_area(f->mm,USER_HOST_DATA,3*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0);
	if(result)return result;
	for(unsigned i=0;i<ARRAY_SIZE(f->guards);i++){
		uint64_t value=17+i;
		if((result=mm_write_user(f->mm,USER_HOST_DATA+i*PAGE_SIZE,&value,sizeof(value))))return result;
		f->guards[i]=alloc_pages(0);
		if(!f->guards[i])return ENOMEM;
	}
	f->source=virt_user_memory_create(f->mm,f->vm);
	if(!f->source)return errno?:ENOMEM;
	result=virt_user_memory_set_slot(f->source,0,USER_GUEST_CODE,USER_HOST_CODE,PAGE_SIZE,VIRT_MEMORY_READ|VIRT_MEMORY_EXECUTE);
	if(result)return result;
	result=virt_user_memory_set_slot(f->source,1,USER_GUEST_DATA,USER_HOST_DATA,3*PAGE_SIZE,VIRT_MEMORY_READ|VIRT_MEMORY_WRITE);
	if(result)return result;
	f->vcpu=virt_vcpu_create(f->vm,0);
	return f->vcpu?0:(errno?:ENOMEM);
}

static void permissions_and_cow(user_fixture*f){
	virt_memory_view*view=virt_vm_memory(f->vm);
	uintn_t first=0,second=0;
	check(!virt_memory_translate(view,USER_GUEST_DATA,8,VIRT_MEMORY_READ,&first),"ordinary anonymous RAM supplies real guest backing");
	check(!virt_memory_translate(view,USER_GUEST_DATA+PAGE_SIZE,8,VIRT_MEMORY_READ,&second),"the next host page is independently translated");
	check(second!=first+PAGE_SIZE,"one guest slot really contains scattered physical pages");
	virt_memory_view_unref(view);
	check(access_guest(f,native_fixture_load,VIRT_EXIT_HVC,USER_GUEST_DATA+PAGE_SIZE,0)&&f->state.x[2]==18,"real EL1 load crosses to the next scattered page");
	uint64_t value=41,read=0;
	check(!mm_copy_to_user(f->mm,USER_HOST_DATA+8,&value,sizeof(value)),"write source RAM through the host mapping");
	check(access_guest(f,native_fixture_load,VIRT_EXIT_HVC,USER_GUEST_DATA+8,0)&&f->state.x[2]==41,"guest observes ordinary host RAM writes");
	check(!mm_protect_area(f->mm,USER_HOST_DATA,PAGE_SIZE,VM_READ),"host mprotect revokes active mapping authority");
	virt_exit exit={0};
	check(virt_vcpu_run(f->vcpu,USER_BUDGET,&exit)==EAGAIN,"guest cannot reenter the retired root before refresh");
	check(!virt_user_memory_refresh(f->source),"refresh captures read-only host RAM without inventing writable access");
	check(access_guest(f,native_fixture_load,VIRT_EXIT_HVC,USER_GUEST_DATA+8,0)&&f->state.x[2]==41,"guest can still read host read-only RAM");
	check(access_guest(f,native_fixture_store,VIRT_EXIT_FAULT,USER_GUEST_DATA+8,99),"guest cannot write through a host read-only frame");
	check(
		!mm_protect_area(f->mm,USER_HOST_DATA,PAGE_SIZE,VM_READ|VM_WRITE)&&!virt_user_memory_refresh(f->source),
		"restore host write rights with a fresh secondary root"
	);
	check(access_guest(f,native_fixture_store,VIRT_EXIT_HVC,USER_GUEST_DATA+8,53),"guest writes an ordinary user frame");
	check(!mm_copy_from_user(f->mm,&read,USER_HOST_DATA+8,sizeof(read))&&read==53,"host observes the actual guest store");
	mm_struct*child=mm_clone(f->mm);
	if(check(child!=NULL,"fork ordinary source mappings while the VM retains pins")){
		check(!virt_user_memory_refresh(f->source),"writable repin resolves parent CoW before rebuilding Stage-2");
		check(access_guest(f,native_fixture_store,VIRT_EXIT_HVC,USER_GUEST_DATA+8,67),"guest resumes on the parent's private CoW copy");
		check(!mm_copy_from_user(child,&read,USER_HOST_DATA+8,sizeof(read))&&read==53,"child data stays private from subsequent guest writes");
		mm_unref(child);
	}
}

static void file_backing(user_fixture*f){
	uint64_t value=79,read=0;
	if(!check(!file_open(NULL,&f->fo,"/tmp/virt-user-file",FILE_CREATE|FILE_RW|FILE_EXCL),"create shared-file VMM RAM"))return;
	check(!file_truncate(f->fo,PAGE_SIZE)&&!file_pwrite(f->fo,0,&value,sizeof(value)),"initialize ordinary file RAM");
	check(!mm_map_area(f->mm,USER_HOST_FILE,PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,f->fo,0),"map the file in the source MM");
	check(
		!virt_user_memory_set_slot(f->source,2,USER_GUEST_FILE,USER_HOST_FILE,PAGE_SIZE,VIRT_MEMORY_READ|VIRT_MEMORY_WRITE),
		"install normal file-backed guest RAM"
	);
	check(access_guest(f,native_fixture_load,VIRT_EXIT_HVC,USER_GUEST_FILE,0)&&f->state.x[2]==79,"EL1 reads actual shared-file storage");
	check(access_guest(f,native_fixture_store,VIRT_EXIT_HVC,USER_GUEST_FILE,83),"EL1 modifies shared-file RAM");
	check(!file_pread(f->fo,0,&read,sizeof(read))&&read==83,"file descriptor reads the guest's actual write");
	check(!file_truncate(f->fo,0)&&virt_vm_memory_revoked(f->vm),"truncate synchronously retires the guest's file mapping");
	check(!virt_user_memory_refresh(f->source),"file EOF becomes an explicit source-memory hole");
	check(access_guest(f,native_fixture_load,VIRT_EXIT_MMIO,USER_GUEST_FILE,0),"guest access to truncated RAM cannot reach an old file page");
	check(!file_truncate(f->fo,PAGE_SIZE)&&!virt_user_memory_refresh(f->source),"regrowth faults fresh shared storage");
	check(access_guest(f,native_fixture_load,VIRT_EXIT_HVC,USER_GUEST_FILE,0)&&!f->state.x[2],"guest reads zeroed regrown file storage");
}

typedef struct active_run{
	virt_vcpu*vcpu;
	virt_exit exit;
}active_run;

static int run_active(void*argument){
	active_run*run=argument;
	return virt_vcpu_run(run->vcpu,USER_BUDGET,&run->exit);
}

static void active_invalidation(user_fixture*f){
	virt_memory_view*retained=virt_vm_memory(f->vm);
	uintn_t owned=0;
	if(!check(!virt_memory_translate(retained,USER_GUEST_DATA,8,VIRT_MEMORY_READ,&owned),"retain the old owned data page for concurrent invalidation"))goto done;
	uint64_t zero=0;
	check(!mm_copy_to_user(f->mm,USER_HOST_DATA,&zero,sizeof(zero)),"clear guest entry signal");
	void*signal=(void*)mm_phys_to_virt(owned);
	cache_wb_inv_data(signal,PAGE_SIZE);
	state_at(f,native_fixture_signal_loop,0,0x31415926);
	check(!virt_vcpu_set_state(f->vcpu,&f->state,sizeof(f->state)),"prepare a real interrupt-masked running guest");
	active_run run={.vcpu=f->vcpu};
	task*child=task_create_kernel_ex("virt-user-active",run_active,&run,TASK_PRIORITY_DEFAULT,false);
	if(child&&task_start(child))task_free(child),child=NULL;
	if(!check(child!=NULL,"start guest execution on another host task"))goto done;
	bool entered=false;
	uint64_t start=timer_read_milliseconds();
	while(timer_read_milliseconds()-start<100){
		cache_inv_data(signal,PAGE_SIZE);
		if(*(uint64_t*)signal==0x31415926){
			entered=true;
			break;
		}
	}
	check(entered,"real EL1 execution reached its masked loop");
	check(!mm_unmap_area(f->mm,USER_HOST_DATA,PAGE_SIZE),"munmap revokes secondary translations without waiting under the MM spinlock");
	int result=-1;
	check(!task_join(child,&result)&&!result,"active guest returns after source invalidation");
	check(run.exit.memory_invalidated,"active exit reports source authority was revoked");
	check(!virt_user_memory_refresh(f->source),"refresh can represent a partially unmapped host region");
	check(access_guest(f,native_fixture_load,VIRT_EXIT_MMIO,USER_GUEST_DATA,0),"an unmapped source page remains inaccessible to the guest");
	check(access_guest(f,native_fixture_load,VIRT_EXIT_HVC,USER_GUEST_DATA+PAGE_SIZE,0)&&f->state.x[2]==18,"other pages in the same scatter slot remain usable");
	check(!mm_map_area(f->mm,USER_HOST_DATA,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0),"replace the old host VA with a different allocation");
	uint64_t value=97;
	check(!mm_write_user(f->mm,USER_HOST_DATA,&value,sizeof(value))&&!virt_user_memory_refresh(f->source),"refresh follows replacement source storage");
	check(access_guest(f,native_fixture_load,VIRT_EXIT_HVC,USER_GUEST_DATA,0)&&f->state.x[2]==97,"existing vCPU uses the replacement host allocation");
	check(page_ref_read(phys_to_page(owned))>0&&*(uint64_t*)signal==0x31415926,"retired snapshots retain old frames without exposing them as current RAM");
done:
	virt_memory_view_unref(retained);
}

static int user_memory_selftest(void){
	virt_engine_info info;
	int result=virt_engine_query(arm64_native_engine_kind(),&info);
	if(result==ENOTSUP||result==ENODEV)return ENOTSUP;
	if(result)return result;
	passed=failed=0;
	user_fixture*f=zalloc(sizeof(*f));
	if(!f)return ENOMEM;
	result=prepare(f);
	if(check(!result,"construct a VM from ordinary source mappings")){
		check(virt_user_memory_matches_mm(f->source,f->mm),"source owner identity matches the creating MM");
		permissions_and_cow(f);
		file_backing(f);
		active_invalidation(f);
		mm_struct*exited=f->mm;
		mm_unref(f->mm);
		f->mm=NULL;
		check(!exited->root&&exited->released,"source exit destroys its page tables despite live guest pins");
		check(!virt_user_memory_matches_mm(f->source,exited)&&virt_user_memory_refresh(f->source)==ESRCH,"exited source cannot regain mapping authority");
		virt_exit exit={0};
		check(virt_vcpu_run(f->vcpu,USER_BUDGET,&exit)==EAGAIN,"guest cannot enter after source-MM teardown");
	}
	virt_user_memory_unref(f->source);
	virt_vcpu_unref(f->vcpu);
	virt_vm_unref(f->vm);
	mm_unref(f->mm);
	if(f->fo){
		(void)file_remove(f->fo);
		file_unref(f->fo);
	}
	for(unsigned i=0;i<ARRAY_SIZE(f->guards);i++)free_page(f->guards[i]);
	free(f);
	log_info("virt user memory self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_user_memory,"virt-user-memory","ordinary VMM RAM and active MM invalidation",user_memory_selftest,SELFTEST_ALLOW_ENOTSUP);
