/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-config-routing-test"
#include"../../uefi/providers/hii/config-private.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void release(void*data){
	efi_domain_unref(data);
}

static void isolation(void){
	efi_domain*a=efi_domain_create(8,EFI_EXECUTION_EL0),*b=efi_domain_create(8,EFI_EXECUTION_EL0);
	if(!check(a&&b,"create independent configuration Runtimes"))goto done;
	if(!check(!efi_execution_tables_create(a)&&!efi_execution_tables_create(b),"publish real configuration protocols in each Runtime"))goto done;
	uintn_t local=0,foreign=0;
	if(!check(
		!efi_domain_allocate_owned(a,efi_bs_data,1,VM_READ|VM_WRITE,&local)&&
		!efi_domain_allocate_owned(b,efi_bs_data,1,VM_READ|VM_WRITE,&foreign),"allocate isolated configuration caller buffers"
	))goto done;
	char16*text=(void*)mm_phys_to_virt(local);
	memcpy(text,L"OFFSET=0&WIDTH=1&VALUE=7",sizeof(L"OFFSET=0&WIDTH=1&VALUE=7"));
	uintn_t size=1;
	memcpy((void*)mm_phys_to_virt(local+512),&size,sizeof(size));
	efi_hii_database*state=efi_provider_state(a,EFI_PROVIDER_HII_DATABASE);
	uint64_t args[]={state->config_interface,local,foreign,local+512,local+520};
	check(efi_hii_config_block(state,EFI_HII_CONFIG_TO_BLOCK,args)==EFI_INVALID_PARAMETER,
		"ConfigToBlock cannot update a block owned by another Runtime");
	args[1]=foreign;
	args[2]=local+600;
	check(efi_hii_config_block(state,EFI_HII_CONFIG_TO_BLOCK,args)==EFI_INVALID_PARAMETER,
		"configuration snapshots reject foreign addresses");
	args[1]=local;
	args[3]=foreign;
	check(efi_hii_config_block(state,EFI_HII_CONFIG_TO_BLOCK,args)==EFI_INVALID_PARAMETER,
		"required size cannot be stored in another Runtime");
	args[3]=local+512;
	args[4]=foreign;
	check(efi_hii_config_block(state,EFI_HII_CONFIG_TO_BLOCK,args)==EFI_INVALID_PARAMETER,
		"Progress output cannot cross Runtime boundaries");
	args[4]=local+520;
	check(efi_hii_config_block(state,EFI_HII_CONFIG_TO_BLOCK,args)==EFI_SUCCESS&&*(uint8_t*)mm_phys_to_virt(local+600)==7,
		"local raw block conversion applies the requested byte through actual user mappings");
done:
	if(a){
		(void)efi_domain_terminate(a);
		efi_domain_unref(a);
	}
	if(b){
		(void)efi_domain_terminate(b);
		efi_domain_unref(b);
	}
}

static void native(unsigned fault){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create native ConfigRouting Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"atomically publish all six configuration routing methods"))goto done;
	efi_domain_info before,after;
	(void)efi_domain_query(domain,&before);
	size_t regions=0;
	for(list*l=list_first(domain->regions);l;l=list_next(l))regions++;
	char*argv[]={fault==2?"/efi/config-routing-route-fault.efi":fault?"/efi/config-routing-fault.efi":"/efi/config-routing-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-config-routing",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(!check(child!=NULL,"load actual resident ConfigAccess DXE and native caller"))goto done;
	task*pin=task_get(child);
	int code=-1;
	if(task_start(child)){
		check(false,"start native ConfigRouting fixture");
		user_task_discard(child);
	}else{
		int error=task_join(child,&code);
		if(fault)check(!error&&code!=0,"ConfigAccess callback fault terminates only its own Runtime");
		else check(
			!error&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"all six native methods, numeric endian, size-only guards, partial updates, alternate filters, multi routing and error positions pass"
		);
	}
	task_put(pin);
	if(fault){
		{
			selftest_wait _do_wait=selftest_wait_begin("loop exit when after.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
			do{
				(void)efi_domain_query(domain,&after);
				if(after.state==EFI_DOMAIN_DEAD)break;
				task_msleep(1);
			}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		check(
			after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions&&!domain->provider_calls,
			"fault unwind releases callback requests, result Pools, driver pins and all Runtime mappings"
		);
	}else{
		(void)efi_domain_query(domain,&after);
		size_t remaining=0;
		for(list*l=list_first(domain->regions);l;l=list_next(l))remaining++;
		check(
		after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before)&&
		regions==remaining&&!domain->provider_calls&&!domain->loaded_images,
			"success/error/protocol-removal/unload paths return all temporary guest memory and callbacks"
		);
		efi_hii_database*state=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
		check(state&&!state->bytes,"driver unload removes its real HII package records");
		check(!efi_domain_destroy(domain),"destroy Runtime after configuration routing completes");
		(void)efi_domain_query(domain,&after);
		check(after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions,"normal configuration teardown reclaims every Runtime page");
	}
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static int config_routing_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/config-routing-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	isolation();
	native(0);
	native(1);
	native(2);
	log_info("EFI ConfigRouting self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_config_routing,"efi-config-routing","Native HII configuration routing",config_routing_selftest,SELFTEST_ALLOW_ENODEV);
