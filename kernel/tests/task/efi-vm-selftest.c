/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "efi-vm-test"
#include<kernel/firmware/efi-domain.h>
#include<kernel/task/task.h>
#include<kernel/task/exec.h>
#include<kernel/task/handoff.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/pinned.h>
#include<kernel/virt/engine.h>
#include<kernel/firmware/efi-protocol.h>
#include<kernel/mm/vma.h>
#include"../../../utils/efi-fixtures/el1-contract.h"
#include<errno.h>
#include<string.h>

static unsigned passed,failed;
static void check(bool success,const char*description){
	if(success)passed++;
	else{failed++;log_error("FAIL: %s",description);}
}
static void release_context(void*context){efi_domain_unref(context);}

static void run(const char*path,int expected,uint64_t timeout){
	efi_domain*domain=efi_domain_create_handoff(10,EFI_EXECUTION_EL1,EFI_HANDOFF_VM,timeout);
	check(domain!=NULL,"create an isolated EFI VM");
	if(!domain)return;
	mm_pinned_region*host=NULL;
	uint64_t canary=UINT64_C(0x4259574d5f484f53);
	if(strstr(path,"foreign")){
		host=mm_pinned_alloc(0);
		check(host!=NULL,"reserve a real forbidden host frame");
		if(host){
			*(uint64_t*)mm_pinned_data(host)=canary;
			uintn_t address=0,handle=0;
			efi_status status=efi_domain_allocate_pool(domain,efi_bs_data,sizeof(efi_el1_foreign),&address);
			mm_struct*mm=efi_domain_mm_get(domain);
			efi_el1_foreign parameter={.address=mm_pinned_phys(host)};
			const efi_guid guid=EFI_EL1_FOREIGN_GUID;
			check(status==EFI_SUCCESS&&mm&&!mm_copy_to_user(mm,address,&parameter,sizeof(parameter))&&
				efi_protocol_install(domain,&handle,&guid,address,true)==EFI_SUCCESS,"publish only the host physical address");
			mm_unref(mm);
		}
	}
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args("efi-vm",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release_context);
	check(child!=NULL,"load actual EFI VM EBS fixture");
	if(child){
		task*pin=task_get(child);
		int code=-1,error=task_start(child);
		if(error)user_task_discard(child);
		else error=task_join_handoff(child,&code);
		check(!error&&code==expected,"VM exit or timeout returns without retiring the host");
		efi_status expected_status=!expected?EFI_SUCCESS:strstr(path,"foreign")?EFI_ACCESS_DENIED:EFI_TIMEOUT;
		check(pin->image_status_valid&&pin->image_status==expected_status,"VM exit reports the precise guest failure or shutdown");
		task_put(pin);
	}
	efi_domain_terminate(domain);
	efi_domain_unref(domain);
	if(host)check(*(uint64_t*)mm_pinned_data(host)==canary,"guest write to a host frame was denied by Stage-2");
	mm_pinned_unref(host);
}

static int selftest(void){
	virt_engine_info engine;
	uint64_t before=timer_read_milliseconds();
	efi_domain*domain=efi_domain_create_handoff(10,EFI_EXECUTION_AUTO,EFI_HANDOFF_VM,0);
	if(virt_engine_query(VIRT_ENGINE_AUTO,&engine)){
		check(!domain&&errno==ENOTSUP,"VM handoff is explicitly unsupported without an owned EL2 engine");
		check(timer_read_milliseconds()>=before,"host timer survives unsupported VM creation");
		log_info("EFI VM handoff unsupported: no owned EL2 engine");
		goto done;
	}
	check(domain!=NULL,"create VM with the selected engine");
	if(!domain)goto done;
	log_info("EFI VM handoff uses virt engine %u",engine.kind);
	efi_domain_info info;
	check(!efi_domain_query(domain,&info)&&info.handoff==EFI_HANDOFF_VM&&info.execution==EFI_EXECUTION_EL1,
		"VM execution and handoff are independent domain properties");
	mm_pinned_region*host=mm_pinned_alloc(0);
	check(host!=NULL,"reserve a host-only canary");
	efi_memory_descriptor map[16];
	size_t count=ARRAY_SIZE(map);
	uintn_t key;
	bool private=efi_domain_get_memory_map(domain,map,&count,&key)==EFI_SUCCESS;
	for(size_t i=0;private&&i<count;i++){
		uint64_t start=map[i].physical_start.uintn,end=start+map[i].pages*PAGE_SIZE;
		private=start>=info.physical_start&&end<=info.physical_start+info.pages*PAGE_SIZE;
		if(host)private&=mm_pinned_phys(host)<start||mm_pinned_phys(host)>=end;
	}
	check(private&&count==1,"VM memory map contains only its own reserved RAM");
	uintn_t forbidden=host?mm_pinned_phys(host):0;
	check(host&&efi_domain_allocate_pages(domain,allocate_address,efi_bs_data,1,&forbidden)!=EFI_SUCCESS,
		"AllocateAddress cannot claim a host-owned frame");
	mm_pinned_unref(host);
	uintn_t image=0;
	check(efi_domain_allocate_image(domain,efi_loader_code,4,&image)==EFI_SUCCESS&&
		efi_domain_protect_owned(domain,image,1,efi_loader_code,VM_READ|VM_EXEC)==EFI_SUCCESS&&
		efi_domain_protect_owned(domain,image+PAGE_SIZE,3,efi_loader_code,VM_READ|VM_WRITE)==EFI_SUCCESS,
		"load an EFI image with different section protections");
	count=ARRAY_SIZE(map);
	bool covered=false;
	if(efi_domain_get_memory_map(domain,map,&count,&key)==EFI_SUCCESS)for(size_t i=0;i<count;i++){
		if(map[i].physical_start.uintn==image&&map[i].pages==4&&map[i].type==efi_loader_code)covered=true;
	}
	check(covered,"VM GetMemoryMap keeps code and BSS in one loaded-image allocation");
	efi_domain_terminate(domain);
	efi_domain_unref(domain);
	run("/efi/vm-exit.efi",0,1000);
	run("/efi/vm-attributes.efi",0,1000);
	run("/efi/vm-spin.efi",1,100);
	run("/efi/vm-foreign.efi",1,1000);
	run("/efi/vm-exit.efi",0,1000);
	check(timer_read_milliseconds()>=before,"host timer remains live after guest teardown and recreation");
done:
	log_info("EFI VM self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_vm,"efi-vm","EFI VM handoff and host preservation",selftest,SELFTEST_ALLOW_ENODEV);
