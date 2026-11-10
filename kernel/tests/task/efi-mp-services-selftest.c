/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-mp-test"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/providers/call-private.h"
#include<efi/protocols/mp_services.h>
#include<kernel/soc/cpu.h>
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>

static unsigned passed,failed;

static void check(bool success,const char*message){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
}

static void release(void*context){
	efi_domain_unref(context);
}

static size_t running_cpus(void){
	size_t count=0;
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++)
		if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING)count++;
	return count;
}

static bool provider_shape(efi_domain*domain){
	bool found=false;
	mutex_lock_uninterruptible(&domain->provider_lock);
	for(list*l=list_first(domain->providers);l;l=list_next(l)){
		container_val(instance,l,efi_provider_instance,node);
		if(instance->ops->type!=EFI_PROVIDER_MP_SERVICES)continue;
		found=instance->state&&instance->ops->concurrent_calls&&instance->ops->handoff;
		break;
	}
	mutex_unlock(&domain->provider_lock);
	return found;
}

static bool protocol_shape(efi_domain*domain){
	static const efi_guid guid=EFI_MP_SERVICES_PROTOCOL_GUID;
	uintn_t handle=0;
	efi_mp_services_protocol protocol={0};
	if(efi_protocol_first(domain,&guid,&handle)!=EFI_SUCCESS||!handle)return false;
	if(mm_copy_from_user(domain->mm,&protocol,handle,sizeof(protocol)))return false;
	return protocol.get_number_of_processors&&protocol.get_processor_info&&
		protocol.startup_all_aps&&protocol.startup_this_ap&&protocol.switch_bsp&&
		protocol.enable_disable_ap&&protocol.who_am_i;
}

static bool execute(efi_domain*domain,const char*path){
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args("efi-mp-probe",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	check(child!=NULL,"create a native MP Services fixture task");
	if(!child)return false;
	task*pin=task_get(child);
	int result=task_start(child),code=-1;
	bool success=false;
	check(!result,"start the native MP Services fixture");
	if(result)user_task_discard(child);
	else{
		success=!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS;
		check(success,"native MP Services fixture returns success");
	}
	task_put(pin);
	return success;
}

static void cleanup(efi_domain*domain){
	if(!domain)return;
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
	check(
		info.state==EFI_DOMAIN_DEAD&&info.pages==info.free_pages&&!domain->regions,
		"MP Services teardown returns every AP stack, image and protocol page"
	);
	efi_domain_unref(domain);
}

static int mp_services_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/mp-probe-1.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	f=NULL;
	if(file_open(NULL,&f,"/efi/mp-probe-4.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	f=NULL;
	if(file_open(NULL,&f,"/efi/mp-ready.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	size_t cpus=running_cpus();
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	check(domain&&!efi_execution_tables_create(domain),"prepare a real MP Services Runtime");
	if(!domain)goto done;
	check(provider_shape(domain),"MP Services is a concurrent provider with handoff operations");
	check(protocol_shape(domain),"all seven PI MP Services methods are published");
	check(domain->aps==0&&!domain->ready_to_boot,"MP Services starts without AP workers or claimed ReadyToBoot");
	const char*path=NULL;
	if(cpus==1)path="/efi/mp-probe-1.efi";
	else if(cpus==4)path="/efi/mp-probe-4.efi";
	check(path!=NULL,"the MP fixture supports the boot CPU count");
	if(path)execute(domain,path);
	check(domain->aps==cpus-1,"one parked kernel thread exists for every enabled AP");
	__atomic_store_n(&domain->ready_to_boot,true,__ATOMIC_RELEASE);
	if(path)execute(domain,"/efi/mp-ready.efi");
done:
	cleanup(domain);
	log_info("EFI MP Services self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_mp_services,"efi-mp-services","PI MP Services AP dispatch and lifetime self test",mp_services_selftest,SELFTEST_ALLOW_ENODEV);
