// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "efi-vm-ram-test"
#include<kernel/firmware/efi-domain.h>
#include<kernel/mm/page.h>
#include<kernel/task/exec.h>
#include<kernel/task/handoff.h>
#include<kernel/task/task.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<errno.h>

static unsigned int passed,failed;

static void check(bool ok,const char*description){
	if(ok)passed++;
	else{failed++;log_error("FAIL: %s",description);}
}

static void release_domain(void*context){efi_domain_unref(context);}

static bool boot_and_return(efi_domain*domain){
	char*argv[]={"/efi/vm-exit.efi",NULL};
	task*child=user_task_create_format_args("efi-vm-ram",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release_domain);
	if(!child)return false;
	task*pin=task_get(child);
	int code=-1,error=task_start(child);
	if(error)user_task_discard(child);
	else error=task_join_handoff(child,&code);
	bool ok=!error&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS;
	task_put(pin);
	return ok;
}

static void release(efi_domain*domain){
	if(!domain)return;
	efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static int selftest(void){
	const unsigned int order=19;
	passed=failed=0;
	efi_domain*domain=efi_domain_create_handoff(order+1,EFI_EXECUTION_EL1,EFI_HANDOFF_VM,0);
	check(!domain&&errno==EINVAL,"reject a VM RAM reservation above the supported order");
	release(domain);
	domain=efi_domain_create_handoff(order,EFI_EXECUTION_EL1,EFI_HANDOFF_VM,5000);
	check(domain!=NULL,"reserve enough private VM RAM for a boot ramdisk");
	if(!domain)goto done;
	const size_t pages=(size_t)1<<order;
	efi_domain_info info;
	efi_memory_descriptor map;
	size_t count=1;
	uintn_t key=0;
	bool mapped=!efi_domain_query(domain,&info)&&
		efi_domain_get_memory_map(domain,&map,&count,&key)==EFI_SUCCESS&&count==1&&
		map.type==efi_conventional_memory&&map.physical_start.uintn==info.physical_start&&map.pages==pages;
	check(mapped,"advertise only the complete private RAM reservation");
	if(mapped){
		uintn_t last=info.physical_start+(pages-1)*PAGE_SIZE;
		check(efi_domain_allocate_pages(domain,allocate_address,efi_loader_data,1,&last)==EFI_SUCCESS,
			"allocate the last guest RAM page");
		uintn_t outside=info.physical_start+pages*PAGE_SIZE;
		check(efi_domain_allocate_pages(domain,allocate_address,efi_loader_data,1,&outside)!=EFI_SUCCESS,
			"reject an allocation starting outside guest RAM");
	}
	check(boot_and_return(domain),"hand off and reclaim a guest with a large RAM reservation");
	release(domain);
done:
	log_info("EFI VM RAM self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_vm_ram,"efi-vm-ram","EFI VM RAM reservation and isolation",selftest,SELFTEST_EXPLICIT);
