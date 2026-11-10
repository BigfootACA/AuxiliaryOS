/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-native-alias-test"
#include"../../uefi/execution/execution-private.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void release_domain(void*data){
	efi_domain_unref(data);
}

static void native(const char*path,bool fault){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create an isolated Runtime for native guest page tables"))return;
	if(!check(!efi_execution_tables_create(domain),"prepare shared services and owned firmware page tables"))goto done;
	efi_domain_info before={0},after={0};
	(void)efi_domain_query(domain,&before);
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args("efi-alias-probe",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release_domain);
	if(!check(child!=NULL,"load the native translated-memory fixture"))goto done;
	task*pin=task_get(child);
	if(task_start(child)){
		check(false,"start native translated-memory fixture");
		user_task_discard(child);
	}else{
		int code=-1;
		bool joined=!task_join(child,&code);
		if(fault)check(joined&&code==128+SIGSEGV&&!pin->image_status_valid,"invalid guest aliases terminate their Runtime without a host fault");
		else check(joined&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,"native aliases execute, copy service buffers and remap after TLBI");
	}
	task_put(pin);
	(void)efi_domain_query(domain,&after);
	if(fault)check(after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages,"permission/foreign aliases reclaim the complete Runtime");
	else check(after.state==EFI_DOMAIN_LIVE&&after.pages-after.free_pages==before.pages-before.free_pages,
		"successful guest root restoration releases all explicit allocations while retaining conventional RAM");
done:
	(void)efi_domain_terminate(domain);
	efi_domain_info info={0};
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when info.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
		do{
			(void)efi_domain_query(domain,&info);
			if(info.state==EFI_DOMAIN_DEAD)break;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	check(info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,"Runtime destruction revokes derived native mappings");
	efi_domain_unref(domain);
}

static void concurrent(void){
	efi_domain*domains[2]={0};
	task*children[2]={0},*pins[2]={0};
	bool started[2]={0};
	for(unsigned i=0;i<ARRAY_SIZE(domains);i++){
		domains[i]=efi_domain_create(10,EFI_EXECUTION_EL0);
		if(!check(domains[i]&&!efi_execution_tables_create(domains[i]),"prepare two concurrent Runtimes with independent physical backing"))break;
		const char*path="/efi/native-alias-probe.efi";
		char*argv[]={(char*)path,NULL};
		children[i]=user_task_create_format_args("efi-alias-smp",path,argv,NULL,"efi-arm64",efi_domain_ref(domains[i]),release_domain);
		if(!check(children[i]!=NULL,"load concurrent upper-address fixtures"))break;
		pins[i]=task_get(children[i]);
		started[i]=!task_start(children[i]);
		if(!check(started[i],"start concurrent upper-address fixtures")){
			user_task_discard(children[i]);
			break;
		}
	}
	for(unsigned i=0;i<ARRAY_SIZE(domains);i++){
		if(started[i]){
			int code=-1;
			check(
				!task_join(children[i],&code)&&!code&&pins[i]->image_status_valid&&pins[i]->image_status==EFI_SUCCESS,
				"concurrent upper code/data, register traps and TLBI preserve per-Runtime isolation"
			);
		}
		task_put(pins[i]);
		if(domains[i]){
			(void)efi_domain_terminate(domains[i]);
			efi_domain_unref(domains[i]);
		}
	}
}

static int selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/native-alias-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	native("/efi/native-alias-probe.efi",false);
	native("/efi/native-alias-index-probe.efi",false);
	native("/efi/cached-register-probe.efi",false);
	native("/efi/native-alias-write-fault.efi",true);
	native("/efi/native-alias-foreign-fault.efi",true);
	native("/efi/native-alias-free.efi",false);
	native("/efi/native-alias-upper-write-fault.efi",true);
	native("/efi/native-alias-upper-foreign-fault.efi",true);
	native("/efi/native-alias-upper-free.efi",false);
	concurrent();
	log_info("EFI native alias self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_native_alias,"efi-alias","native guest translation and lifetime",selftest,SELFTEST_ALLOW_ENODEV);
