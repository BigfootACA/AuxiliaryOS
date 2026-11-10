/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-hii-database-test"
#include"../../uefi/providers/hii/database-private.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void context_release(void*data){
	efi_domain_unref(data);
}

static void execute(bool fault){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create an independent HII Database Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"publish the complete eleven-method HII Database provider"))goto done;
	efi_hii_database*database=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
	if(!check(database&&database->interface,"find the private domain-specific database state"))goto done;
	efi_domain_info before={0},after={0};
	(void)efi_domain_query(domain,&before);
	size_t regions=0;
	for(list*l=list_first(domain->regions);l;l=list_next(l))regions++;
	char*argv[]={fault?"/efi/hii-database-fault.efi":"/efi/hii-database-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-hii-database",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),context_release);
	if(!check(child!=NULL,"load actual native EFI HII Database method and notification fixtures"))goto done;
	task*pin=task_get(child);
	int code=-1;
	if(task_start(child)){
		check(false,"start native database fixture");
		user_task_discard(child);
	}else{
		int r=task_join(child,&code);
		if(fault)check(!r&&code!=0,"a synchronous notification fault terminates its Runtime without host failure");
		else check(!r&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"all eleven methods, copied data, selective updates, nested notifications and layouts pass native ABI checks");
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
		check(after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions&&!domain->provider_calls,
			"fault unwind drains paused provider activity, guest argument mappings and all image/pool memory");
	}else{
		(void)efi_domain_query(domain,&after);
		size_t remaining=0;
		for(list*l=list_first(domain->regions);l;l=list_next(l))remaining++;
		check(
			after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&before)==efi_domain_info_used_pages(&after)&&
			regions==remaining&&!domain->provider_calls,
			"successful and rejected HII operations return every temporary guest mapping and callback stack");
		check(!database->bytes,"removed HII lists retain no copied package payload");
		bool live=false;
		for(list*l=list_first(database->notifications);l;l=list_next(l)){
			container_val(notify,l,efi_hii_notify,node);
			live|=notify->live||notify->image!=NULL;
		}
		check(!live,"self-unregistration and application exit release all callback image ownership");
		check(!efi_domain_destroy(domain),"destroy the Runtime after its synchronous provider calls drain");
		(void)efi_domain_query(domain,&after);
		check(after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions,
			"normal teardown returns database tables, stubs, layouts and complete Runtime memory");
	}
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static int database_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/hii-database-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	execute(false);
	execute(true);
	log_info("EFI HII database self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_hii_database,"efi-hii-database","Native HII Database and synchronous notifications",database_selftest,SELFTEST_ALLOW_ENODEV);
