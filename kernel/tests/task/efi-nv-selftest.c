/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "efi-nv-test"
#include<kernel/firmware/efi-domain.h>
#include<reference/current_el.h>
#include<kernel/firmware/efi-memory-attribute.h>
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
#include<kernel/mm/memory.h>
#include<kernel/fs/filesystem.h>
#include<kernel/soc/cpu.h>
#include"../../uefi/execution/arm64/el1-private.h"
#include"../../../utils/efi-fixtures/el1-contract.h"
#include"../../../utils/efi-fixtures/nv-fault.h"
#include<errno.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

/* A memory type change on the EL2 tables is in force when the sync returns;
 * a host at EL2 also retires the EL2 regime's TLB entries for it. */
static void el2_retype(efi_domain*domain){
	uintn_t page=0;
	if(!check(efi_domain_allocate_pages(domain,allocate_any_pages,efi_bs_data,1,&page)==EFI_SUCCESS,"allocate a page under the EL2 tables"))return;
	efi_arm64_cpu_state*state;
	uint64_t before=0,after=0,descriptor=0;
	if(check(!efi_arm64_cpu_begin_level(domain,ARM64_STAGE1_EL2,&state),"map it in the EL2 tables")){
		before=state->el2_tlb_flushes;
		efi_arm64_cpu_end(state);
	}
	/* The NV guest walks the EL2 tables as EL1&0 under its VMID: a live
	 * change must retire that VMID's translations before it runs again. */
	efi_el1_domain*el1=efi_el1_domain_find(domain);
	bool republished=el1&&el1->vm&&!virt_identity_memory_refresh(el1->memory)&&!virt_vm_memory_revoked(el1->vm);
	check(efi_domain_set_memory_cache(domain,page,PAGE_SIZE,EFI_MEMORY_UC)==EFI_SUCCESS&&!efi_domain_sync_translation(domain)&&
		efi_arm64_cpu_peek_leaf(domain,ARM64_STAGE1_EL2,page,&descriptor)&&((descriptor>>2)&7U)==1,
		"a memory type change is in the live EL2 tables when the sync returns");
	check(republished&&virt_vm_memory_revoked(el1->vm),"and the NV guest's VMID translations are retired for it");
	if(!efi_arm64_cpu_begin_level(domain,ARM64_STAGE1_EL2,&state)){
		after=state->el2_tlb_flushes;
		efi_arm64_cpu_end(state);
	}
	bool el2=arm_read_current_el().EL==2;
	log_debug("EL2 table retype: host at EL%u, %llu EL2 TLB invalidations",(unsigned)arm_read_current_el().EL,(unsigned long long)(after-before));
	check(!el2||after>before,"a host at EL2 invalidates the EL2 TLBs for the live change");
	(void)efi_domain_set_memory_cache(domain,page,PAGE_SIZE,EFI_MEMORY_WB);
	(void)efi_domain_free_pages(domain,page,1);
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

static void vector_policy_test(efi_execution*image,task*owner,cpu_context_aarch64*frame){
	efi_domain*domain=image->domain;
	uintn_t vector=0,mutable=0;
	efi_memory_region*region=NULL;
	uint64_t original=0;
	mm_struct*mm=NULL;
	if(!check(
		efi_domain_allocate_owned(domain,efi_loader_code,1,VM_READ|VM_EXEC,&vector)==EFI_SUCCESS,
		"allocate a complete RX vector page for the native restore grant"
	))goto done;
	image->arm64_cpu.el2_registers[ARM64_EMULATED_VBAR]=vector;
	if(!check(!efi_el1_export(image,owner,frame,true),"export a vector using the immutable firmware S1 tables"))goto done;
	check(
		image->el1->translation_lease&&image->el1->restore_vbar,
		"only a full RX walk through immutable table backing grants entry-vector restoration"
	);
	efi_el1_release_lease(image->el1);
	check(!image->el1->restore_vbar,"the vector grant is revoked together with each completed native lease");
	el2_retype(domain);
	efi_arm64_cpu_state*state;
	if(!check(!efi_arm64_cpu_begin_level(domain,ARM64_STAGE1_EL2,&state),"inspect the actual immutable vector path"))goto done;
	check(
		!efi_arm64_cpu_vector_restore_allowed_locked(state,vector+1)&&!efi_arm64_cpu_vector_restore_allowed_locked(state,0),
		"misaligned and absent vectors cannot obtain a restore grant"
	);
	original=state->translation.registers[ARM64_STAGE1_TTBR0];
	efi_arm64_cpu_end(state);
	if(!check(
		efi_domain_allocate_owned(domain,efi_loader_data,1,VM_READ|VM_WRITE,&mutable)==EFI_SUCCESS,
		"allocate a separate guest-owned root clone"
	))goto done;
	mm=efi_domain_mm_get(domain);
	if(!check(mm&&!mm_copy_to_user(mm,mutable,(void*)mm_phys_to_virt(original),PAGE_SIZE),"clone the valid root without changing its leaves"))goto done;
	if(!check(
		!efi_arm64_cpu_write_level_frame(domain,ARM64_STAGE1_EL2,NULL,ARM64_STAGE1_TTBR0,mutable),
		"install the valid guest-controlled S1 root through the ordinary MMU path"
	))goto done;
	if(!check(!efi_el1_export(image,owner,frame,true),"export the still-executable vector under a mutable root"))goto done;
	check(!image->el1->restore_vbar,"valid guest-owned table contents never substitute for immutable table ownership");
	efi_el1_release_lease(image->el1);
	check(
		!efi_arm64_cpu_probe_level(image,ARM64_STAGE1_EL2,vector,2048,VM_READ|VM_EXEC),
		"the ordinary vector check still accepts valid guest-controlled mappings"
	);
	if(!check(
		!efi_arm64_cpu_write_level_frame(domain,ARM64_STAGE1_EL2,NULL,ARM64_STAGE1_TTBR0,original),
		"restore the host-owned root before testing protection invalidation"
	))goto done;
	if(!check(
		efi_domain_protect_owned(domain,vector,1,efi_loader_code,VM_READ)==EFI_SUCCESS,
		"revoke vector execute access through the actual ownership API"
	))goto done;
	if(!check(!efi_el1_export(image,owner,frame,true),"export after vector permission revocation"))goto done;
	check(!image->el1->restore_vbar,"RX authorization is repeated after permission changes and refuses NX vectors");
	efi_el1_release_lease(image->el1);
	if(!check(efi_domain_free_owned(domain,vector,1)==EFI_SUCCESS,"release the original vector allocation"))goto done;
	vector=0;
	if(!check(!efi_el1_export(image,owner,frame,true),"export after the vector allocation was freed"))goto done;
	uint64_t freed_vector=image->arm64_cpu.el2_registers[ARM64_EMULATED_VBAR];
	check(
		image->el1->restore_vbar&&!efi_arm64_cpu_probe_level(image,ARM64_STAGE1_EL2,freed_vector,2048,VM_READ|VM_EXEC),
		"returning pages to private conventional RAM reevaluates its restored RWX access instead of retaining stale NX"
	);
	efi_el1_release_lease(image->el1);
	if(!check(
		efi_domain_allocate_region(domain,efi_loader_code,PAGE_SIZE,VM_READ|VM_EXEC,&region)==EFI_SUCCESS,
		"allocate an independently revocable vector mapping"
	))goto done;
	image->arm64_cpu.el2_registers[ARM64_EMULATED_VBAR]=mm_pinned_phys(region->memory);
	if(!check(!efi_el1_export(image,owner,frame,true),"export the independently mapped RX vector"))goto done;
	check(image->el1->restore_vbar,"the complete object-owned vector is authorized before revocation");
	efi_el1_release_lease(image->el1);
	if(!check(efi_domain_release_region(domain,region)==EFI_SUCCESS,"remove the vector's actual physical mapping"))goto done;
	region=NULL;
	if(!check(!efi_el1_export(image,owner,frame,true),"export after removing the actual vector mapping"))goto done;
	check(!image->el1->restore_vbar,"mapping revocation prevents a stale vector grant at the next native entry");
done:
	efi_el1_release_lease(image->el1);
	image->arm64_cpu.el2_registers[ARM64_EMULATED_VBAR]=0;
	if(original)(void)efi_arm64_cpu_write_level_frame(domain,ARM64_STAGE1_EL2,NULL,ARM64_STAGE1_TTBR0,original);
	if(mutable)(void)efi_domain_free_owned(domain,mutable,1);
	if(vector)(void)efi_domain_free_owned(domain,vector,1);
	if(region)(void)efi_domain_release_region(domain,region);
	mm_unref(mm);
}

static void lower_policy_test(efi_execution*image,task*owner,cpu_context_aarch64*frame){
	efi_el1_thread*thread=image->el1;
	efi_domain*domain=image->domain;
	efi_memory_region*root_region=NULL;
	uint64_t original=0,mair=0;
	thread->lower_assistance=true;
	if(!check(!efi_el1_export(image,owner,frame,true),"export both banks before the first lower control write"))goto done;
	check(
		thread->translation_lease&&thread->lower_translation_lease&&!thread->lower_unchanged_writes,
		"a lower read snapshot cannot skip its pending-state or mandatory notification requirements"
	);
	efi_el1_release_lease(thread);
	if(!check(
		!efi_arm64_cpu_read(domain,ARM64_STAGE1_MAIR,&mair)&&!efi_arm64_cpu_read(domain,ARM64_STAGE1_TTBR0,&original)&&
		!efi_arm64_cpu_write(domain,ARM64_STAGE1_MAIR,mair),"publish a normal lower write after the shared warning"
	))goto done;
	if(!check(!efi_el1_export(image,owner,frame,true),"export a notified lower bank with authorized roots"))goto done;
	check(thread->lower_unchanged_writes&&thread->lower.mair==mair,"only the retained lower lease authorizes identical shared writes");
	efi_el1_release_lease(thread);
	check(!thread->lower_translation_lease&&!thread->lower_unchanged_writes,"returning a native entry revokes the entire lower grant");
	if(!check(
		efi_domain_allocate_region(domain,efi_loader_data,PAGE_SIZE,VM_READ|VM_WRITE,&root_region)==EFI_SUCCESS,
		"allocate independently revocable lower table backing"
	))goto done;
	uint64_t temporary=mm_pinned_phys(root_region->memory);
	if(!check(!efi_arm64_cpu_write(domain,ARM64_STAGE1_TTBR0,temporary),"install an owned inactive lower root through normal validation"))goto done;
	if(!check(!efi_el1_export(image,owner,frame,true),"export the still-authorized temporary lower root"))goto done;
	check(thread->lower_unchanged_writes&&thread->lower.ttbr0==temporary,"current root ownership permits the leased identical write");
	efi_el1_release_lease(thread);
	if(!check(efi_domain_release_region(domain,root_region)==EFI_SUCCESS,"revoke the actual temporary physical root mapping"))goto done;
	root_region=NULL;
	if(!check(!efi_el1_export(image,owner,frame,true),"capture an inactive lower bank after its root was revoked"))goto done;
	check(
		thread->lower_translation_lease&&thread->lower.ttbr0==temporary&&!thread->lower_unchanged_writes,
		"revoked roots preserve read semantics but cannot borrow a prior write authorization"
	);
done:
	efi_el1_release_lease(thread);
	if(original)(void)efi_arm64_cpu_write(domain,ARM64_STAGE1_TTBR0,original);
	if(root_region)(void)efi_domain_release_region(domain,root_region);
}

static bool export_policy_test(efi_domain*domain){
	efi_execution*image=zalloc(sizeof(*image));
	cpu_context_aarch64*frame=zalloc(sizeof(*frame));
	bool valid=false;
	if(!check(image&&frame,"allocate an actual native EFI export fixture"))goto done;
	image->domain=domain;
	if(!check(
		!efi_arm64_cpu_prepare(domain)&&!efi_arm64_cpu_bind(image)&&!efi_arm64_cpu_thread_init(image)&&!efi_el1_bind(image),
		"bind real per-thread state to the fresh virtual EL2 Runtime"
	))goto done;
	task*owner=cpu_get_current()->task;
	if(!check(!efi_el1_export(image,owner,frame,true),"export the initial leased native EL2 bank"))goto done;
	check(image->el1->translation_lease&&!image->el1->unchanged_writes,
		"initial native execution retains its lease without skipping the first MMU warning");
	efi_el1_release_lease(image->el1);
	check(!image->el1->translation_lease&&!image->el1->unchanged_writes,"releasing the lease clears write eligibility");
	uint64_t control;
	if(!check(!efi_arm64_cpu_read_level(domain,ARM64_STAGE1_EL2,ARM64_STAGE1_SCTLR,&control),"read canonical Runtime SCTLR"))goto done;
	if(!check(!efi_arm64_cpu_write_level_frame(domain,ARM64_STAGE1_EL2,NULL,ARM64_STAGE1_SCTLR,control),
		"the first actual canonical write follows the normal synchronous warning path"))goto done;
	if(!check(!efi_el1_export(image,owner,frame,true),"export state after the normal write returned"))goto done;
	check(image->el1->translation_lease&&image->el1->unchanged_writes,
		"post-warning native export enables unchanged writes only with the retained shared lease");
	efi_el1_release_lease(image->el1);
	check(!image->el1->translation_lease&&!image->el1->unchanged_writes,"completed native runs revoke their per-run write permission");
	vector_policy_test(image,owner,frame);
	lower_policy_test(image,owner,frame);
	valid=true;
done:
	if(image)efi_el1_release(image);
	free(frame);
	free(image);
	return valid;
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
	if(!export_policy_test(domain))goto done;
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
	bool ready=false;
	const efi_guid guid=EFI_EL1_READY_GUID;
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when ready",__FILE__,__LINE__);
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
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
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
