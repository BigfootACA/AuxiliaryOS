/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../uefi/execution/arm64/el1-private.h"
#undef TAG
#define TAG "efi-el1-test"
#include<kernel/firmware/efi-domain.h>
#include<kernel/firmware/efi-memory-attribute.h>
#include<kernel/task/task.h>
#include<kernel/task/exec.h>
#include<kernel/task/handoff.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/task/signal.h>
#include<kernel/firmware/efi-protocol.h>
#include<kernel/mm/vma.h>
#include<kernel/fs/filesystem.h>
#include"../../../utils/efi-fixtures/el1-contract.h"
#include<errno.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void release_context(void*context){
	efi_domain_unref(context);
}

static task*create(efi_domain*domain,const char*path){
	char*argv[]={(char*)path,NULL};
	return user_task_create_format_args("efi-el1",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release_context);
}

static bool execute(efi_domain*domain,const char*path,int code,efi_status status){
	task*child=create(domain,path);
	if(!check(child!=NULL,"create a real EFI image in the EL1 Runtime"))return false;
	task*pin=task_get(child);
	if(task_start(child)){
		user_task_discard(child);
		task_put(pin);
		return check(false,"start the real EL1 image");
	}
	int actual=-1;
	bool success=!task_join_handoff(child,&actual)&&actual==code;
	if(!success)log_error("EL1 image %s exited %d exec error%d",path,actual,pin->exec_error);
	check(success,"EL1 image exits with its expected process result");
	if(!code)check(pin->image_status_valid&&pin->image_status==status,"common services preserve the full EFI result");
	task_put(pin);
	return success;
}

/* A rebuild that only adds entries leaves the guest VM admitted; one that
 * changes a live entry (here a memory type) holds it out and retires its
 * translations before any vCPU can use the old mapping again. */
static void retire_on_live_change(efi_domain*domain){
	efi_el1_domain*el1=efi_el1_domain_find(domain);
	if(!check(el1&&el1->vm,"the EL1 Runtime runs its firmware in a guest VM"))return;
	uintn_t page=0;
	if(!check(efi_domain_allocate_pages(domain,allocate_any_pages,efi_bs_data,1,&page)==EFI_SUCCESS,
		"allocate a page for the firmware"))return;
	check(!efi_domain_sync_translation(domain)&&!virt_identity_memory_refresh(el1->memory)&&!virt_vm_memory_revoked(el1->vm),
		"the new page is mapped and the guest is admitted again");
	check(!efi_domain_sync_translation(domain)&&!virt_vm_memory_revoked(el1->vm),"a rebuild with no live change keeps the guest admitted");
	check(efi_domain_set_memory_cache(domain,page,PAGE_SIZE,EFI_MEMORY_UC)==EFI_SUCCESS&&!efi_domain_sync_translation(domain)&&
		virt_vm_memory_revoked(el1->vm),"retyping a live page retires the guest's translations");
	(void)efi_domain_set_memory_cache(domain,page,PAGE_SIZE,EFI_MEMORY_WB);
	(void)efi_domain_free_pages(domain,page,1);
}

static void foreign_access(void){
	efi_domain*foreign=efi_domain_create(2,EFI_EXECUTION_EL0),*offender=efi_domain_create(8,EFI_EXECUTION_EL1);
	mm_struct*foreign_mm=NULL,*offender_mm=NULL;
	uintn_t address=0,parameter=0,handle=0;
	uint64_t canary=UINT64_C(0x12345678fedcba98),actual=0;
	efi_domain_info info={0};
	if(!check(foreign&&offender,"create separate Runtime ownership for a cross-VM physical access"))goto done;
	if(!check(efi_domain_allocate_pages(foreign,allocate_any_pages,efi_loader_data,1,&address)==EFI_SUCCESS,"reserve foreign RAM"))goto done;
	foreign_mm=efi_domain_mm_get(foreign);
	offender_mm=efi_domain_mm_get(offender);
	if(!check(foreign_mm&&offender_mm&&!mm_copy_to_user(foreign_mm,address,&canary,sizeof(canary)),"publish a foreign-memory canary"))goto done;
	if(!check(
		efi_domain_allocate_pool(offender,efi_bs_data,sizeof(efi_el1_foreign),&parameter)==EFI_SUCCESS,
		"allocate an owned request containing only the forbidden physical address"
	))goto done;
	efi_el1_foreign request={.address=address};
	const efi_guid guid=EFI_EL1_FOREIGN_GUID;
	if(!check(
		!mm_copy_to_user(offender_mm,parameter,&request,sizeof(request))&&
		efi_protocol_install(offender,&handle,&guid,parameter,true)==EFI_SUCCESS,
		"publish the cross-Runtime test parameters through an owned protocol"
	))goto done;
	execute(offender,"/efi/el1-foreign-fault.efi",128+SIGSEGV,0);
	check(
		!mm_copy_from_user(foreign_mm,&actual,address,sizeof(actual))&&actual==canary&&
		!efi_domain_query(foreign,&info)&&info.state==EFI_DOMAIN_LIVE,
		"MMU-off Stage2 denial preserves the other Runtime and its real physical memory"
	);
	check(!efi_domain_query(offender,&info)&&info.state==EFI_DOMAIN_DEAD,"the physical access fault retires only its issuing Runtime");
done:
	mm_unref(foreign_mm);
	mm_unref(offender_mm);
	if(offender)(void)efi_domain_terminate(offender);
	if(foreign){
		if(address)(void)efi_domain_free_pages(foreign,address,1);
		(void)efi_domain_destroy(foreign);
	}
	efi_domain_unref(offender);
	efi_domain_unref(foreign);
}

static int efi_el1_selftest(void){
	passed=failed=0;
	file*fixture=NULL;
	if(file_open(NULL,&fixture,"/efi/el1-bridge.efi",FILE_ROX))return ENODEV;
	file_unref(fixture);
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL1);
	if(!domain)return errno==ENOTSUP?ENODEV:(errno?:ENOMEM);
	efi_domain_info info={0};
	check(!efi_domain_query(domain,&info)&&info.execution==EFI_EXECUTION_EL1,"explicit EL1 execution selects a real engine");
	efi_domain*automatic=efi_domain_create(2,EFI_EXECUTION_AUTO),*el0=efi_domain_create(2,EFI_EXECUTION_EL0);
	check(automatic&&!efi_domain_query(automatic,&info)&&info.execution==EFI_EXECUTION_EL1,"available virtualization selects EL1 automatically");
	check(el0&&!efi_domain_query(el0,&info)&&info.execution==EFI_EXECUTION_EL0,"explicit EL0 remains available alongside EL1");
	if(automatic)(void)efi_domain_destroy(automatic);
	if(el0)(void)efi_domain_destroy(el0);
	efi_domain_unref(automatic);
	efi_domain_unref(el0);
	if(!execute(domain,"/efi/el1-bridge.efi",0,EFI_SUCCESS))goto done;
	if(!execute(domain,"/efi/HelloWorld.efi",0,EFI_SUCCESS))goto done;
	if(!execute(domain,"/efi/probe.efi",0,EFI_SUCCESS))goto done;
	if(!execute(domain,"/efi/runtime.efi",0,EFI_SUCCESS))goto done;
	if(!execute(domain,"/efi/callback.efi",0,EFI_SUCCESS))goto done;
	retire_on_live_change(domain);
	task*held=create(domain,"/efi/el1-spin.efi");
	if(!check(held!=NULL,"create an IRQ-masked EL1 execution"))goto done;
	if(task_start(held)){
		user_task_discard(held);
		check(false,"start the IRQ-masked EL1 execution");
		goto done;
	}
	bool ready=false;
	const efi_guid ready_guid=EFI_EL1_READY_GUID;
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when ready",__FILE__,__LINE__);
		do{
			uintn_t address=0;
			efi_el1_ready state={0};
			if(efi_protocol_first(domain,&ready_guid,&address)==EFI_SUCCESS){
				mm_struct*mm=efi_domain_mm_get(domain);
				ready=mm&&!mm_copy_from_user(mm,&state,address,sizeof(state))&&state.current_el==EFI_EL1_CURRENT_EL;
				ready=ready&&(state.daif&EFI_EL1_DAIF_MASK)==EFI_EL1_DAIF_MASK;
				mm_unref(mm);
			}
			if(ready)break;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	check(ready,"the sibling executed at EL1 and published readiness with all DAIF masks set");
	execute(domain,"/efi/el1-readonly-fault.efi",128+SIGSEGV,0);
	int code=-1;
	check(!task_join_handoff(held,&code)&&code==128+SIGKILL,"an EL1 fault interrupts even an IRQ-masked sibling");
	check(!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD,"an unauthorized write destroys only its EFI Runtime");
	foreign_access();
	efi_domain*invalid=efi_domain_create(8,EFI_EXECUTION_EL1);
	if(check(invalid!=NULL,"create an EL1 Runtime for an unavailable-vector fault")){
		execute(invalid,"/efi/el1-vector-fault.efi",128+SIGSEGV,0);
		check(!efi_domain_query(invalid,&info)&&info.state==EFI_DOMAIN_DEAD,"an unmapped EL1 exception vector terminates its Runtime");
		(void)efi_domain_terminate(invalid);
		efi_domain_unref(invalid);
	}
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
	log_info("EFI EL1 self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_el1,"efi-el1","actual EFI EL1 service and isolation self test",efi_el1_selftest,SELFTEST_ALLOW_ENODEV);
