/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "efi-nv-test"
#include<kernel/firmware/efi-domain.h>
#include<kernel/firmware/efi-protocol.h>
#include<kernel/virt/engine.h>
#include<kernel/task/exec.h>
#include<kernel/task/task.h>
#include<kernel/task/signal.h>
#include<kernel/task/handoff.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/mm/vma.h>
#include<kernel/fs/filesystem.h>
#include"../../../utils/efi-fixtures/el1-contract.h"
#include"../../../utils/efi-fixtures/nv-fault.h"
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
	return user_task_create_format_args("efi-nv",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release_context);
}

static bool execute(efi_domain*domain,const char*path,int code){
	task*child=create(domain,path);
	if(!check(child!=NULL,"create an actual native EFI image"))return false;
	task*pin=task_get(child);
	if(task_start(child)){
		user_task_discard(child);
		task_put(pin);
		return check(false,"start the actual EFI image");
	}
	int actual=-1;
	bool success=!task_join_handoff(child,&actual)&&actual==code;
	if(!success)log_error("NV image %s exited%d exec error%d",path,actual,pin->exec_error);
	check(success,"actual EFI execution returns its expected process result");
	if(!code)check(pin->image_status_valid&&pin->image_status==EFI_SUCCESS,"native EFI retains its full success status");
	task_put(pin);
	return success;
}

static void foreign_test(void){
	efi_domain*foreign=efi_domain_create(2,EFI_EXECUTION_EL0),*offender=efi_domain_create(8,EFI_EXECUTION_EL1);
	mm_struct*source=NULL,*target=NULL;
	uintn_t address=0,request=0,handle=0;
	uint64_t canary=UINT64_C(0x1234abcd5678ef90),actual=0;
	efi_domain_info info={0};
	if(!check(foreign&&offender,"create separate ownership for a real NV foreign-memory violation"))goto done;
	if(!check(efi_domain_allocate_pages(foreign,allocate_any_pages,efi_loader_data,1,&address)==EFI_SUCCESS,"reserve foreign physical RAM"))goto done;
	source=efi_domain_mm_get(foreign);
	target=efi_domain_mm_get(offender);
	if(!check(source&&target&&!mm_copy_to_user(source,address,&canary,sizeof(canary)),"publish the foreign canary"))goto done;
	if(!check(efi_domain_allocate_pool(offender,efi_bs_data,sizeof(efi_el1_foreign),&request)==EFI_SUCCESS,"allocate owned violation parameters"))goto done;
	efi_el1_foreign parameter={.address=address};
	const efi_guid guid=EFI_EL1_FOREIGN_GUID;
	if(!check(
		!mm_copy_to_user(target,request,&parameter,sizeof(parameter))&&efi_protocol_install(offender,&handle,&guid,request,true)==EFI_SUCCESS,
		"publish the forbidden physical address without granting backing"
	))goto done;
	execute(offender,"/efi/nv-foreign.efi",128+SIGSEGV);
	check(
		!mm_copy_from_user(source,&actual,address,sizeof(actual))&&actual==canary&&
		!efi_domain_query(foreign,&info)&&info.state==EFI_DOMAIN_LIVE,
		"NV and MMU-off never grant another Runtime's physical memory"
	);
done:
	mm_unref(source);
	mm_unref(target);
	if(offender)(void)efi_domain_terminate(offender);
	if(foreign){
		if(address)(void)efi_domain_free_pages(foreign,address,1);
		(void)efi_domain_destroy(foreign);
	}
	efi_domain_unref(offender);
	efi_domain_unref(foreign);
}

static int efi_nv_selftest(void){
	virt_engine_info engine;
	unsigned required=VIRT_ENGINE_ARM64_NV_EL2|VIRT_ENGINE_ARM64_NV_TRANSLATION_READS;
	if(virt_engine_query(VIRT_ENGINE_AUTO,&engine)||(engine.features&required)!=required)return ENODEV;
	file*fixture=NULL;
	if(file_open(NULL,&fixture,"/efi/nv-fault.efi",FILE_ROX))return ENODEV;
	file_unref(fixture);
	passed=failed=0;
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL1);
	if(!domain)return errno?:ENOMEM;
	const char*paths[]={
		"/efi/HelloWorld.efi","/efi/probe.efi","/efi/runtime.efi","/efi/callback.efi",
		"/efi/nv-fault.efi","/efi/el2-context.efi",
	};
	for(unsigned index=0;index<ARRAY_SIZE(paths);index++)if(!execute(domain,paths[index],0))goto done;
	task*held=create(domain,"/efi/nv-spin.efi");
	if(!check(held!=NULL,"create an actual NV sibling with masked guest IRQs"))goto done;
	if(task_start(held)){
		user_task_discard(held);
		check(false,"start the NV sibling");
		goto done;
	}
	uint64_t deadline=timer_read_milliseconds()+2000;
	bool ready=false;
	const efi_guid guid=EFI_EL1_READY_GUID;
	do{
		uintn_t address=0;
		efi_el1_ready observation={0};
		if(efi_protocol_first(domain,&guid,&address)==EFI_SUCCESS){
			mm_struct*mm=efi_domain_mm_get(domain);
			ready=mm&&!mm_copy_from_user(mm,&observation,address,sizeof(observation))&&
				observation.current_el==NV_FAULT_LEVEL&&(observation.daif&EFI_EL1_DAIF_MASK)==EFI_EL1_DAIF_MASK;
			mm_unref(mm);
		}
		if(ready)break;
		task_msleep(1);
	}while(timer_read_milliseconds()<deadline);
	check(ready,"hardware NV reports EL2 while the sibling keeps all guest DAIF masks set");
	execute(domain,"/efi/nv-readonly.efi",128+SIGSEGV);
	int code=-1;
	check(!task_join_handoff(held,&code)&&code==128+SIGKILL,"a real Stage2 fault cancels the IRQ-masked NV sibling");
	efi_domain_info info={0};
	check(!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD,"the fault retires its complete EFI Runtime");
	foreign_test();
	efi_domain*invalid=efi_domain_create(8,EFI_EXECUTION_EL1);
	if(check(invalid!=NULL,"create a separate NV invalid-vector owner")){
		execute(invalid,"/efi/nv-vector.efi",128+SIGSEGV);
		check(!efi_domain_query(invalid,&info)&&info.state==EFI_DOMAIN_DEAD,"an absent virtual EL2 vector terminates only its owner");
		(void)efi_domain_terminate(invalid);
		efi_domain_unref(invalid);
	}
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
	log_info("EFI native EL2 self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_nv,"efi-nv","actual native EFI virtual EL2 banks and isolation",efi_nv_selftest,SELFTEST_ALLOW_ENODEV);
