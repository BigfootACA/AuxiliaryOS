/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "efi-service-bridge-test"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/execution/service-trace.h"
#include"../../uefi/execution/arm64/el1-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/task/handoff.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void release_context(void*context){
	efi_domain_unref(context);
}

static void count_release(void*context){
	(*(unsigned*)context)++;
}

static bool creation_failure_releases_context(void){
	unsigned released=0;
	task*child=user_task_create_format_args("efi-bridge",NULL,NULL,NULL,"efi-arm64",&released,count_release);
	bool ok=check(!child&&released==1,"failed task creation releases its context exactly once");
	if(child)user_task_discard(child);
	return ok;
}

static bool trace_engine_fixture(void){
	virt_engine_info info;
	virt_engine_kind expected=VIRT_ENGINE_ARM64_NVHE;
	if(virt_engine_query(expected,&info))expected=VIRT_ENGINE_ARM64_VHE;
	if(!check(!virt_engine_query(expected,&info),"find a specific engine for the trace fixture"))return false;
	virt_vm*vm=virt_vm_create(expected,MIN(info.max_ipa_bits,48));
	if(!check(vm!=NULL,"create a VM with the fixture engine"))return false;
	efi_domain*domain=zalloc(sizeof(*domain));
	efi_execution*image=zalloc(sizeof(*image));
	task*owner=zalloc(sizeof(*owner));
	cpu_context*context=zalloc(sizeof(*context));
	efi_el1_domain*el1_domain=zalloc(sizeof(*el1_domain));
	efi_el1_thread*thread=zalloc(sizeof(*thread));
	bool ok=check(domain&&image&&owner&&context&&el1_domain&&thread,"allocate the trace fixture");
	if(ok){
		domain->id=UINT64_MAX;
		domain->engine=VIRT_ENGINE_AUTO;
		owner->pid=1;
		el1_domain->vm=vm;
		thread->domain=el1_domain;
		image->domain=domain;
		image->el1=thread;
		context->arch=ARCH_ARM64;
		context->arm64.esr=EFI_SVC_IMMEDIATE;
		context->arm64.x8=EFI_SVC_STALL;
		efi_service_trace_enter(image,owner,context);
		efi_service_trace_record record={0};
		ok=check(!efi_service_trace_latest_call(domain->id,owner->pid,&record)&&record.engine==expected,
			"trace identifies the VM engine even when the domain field differs");
	}
	free(thread);
	free(el1_domain);
	free(context);
	free(owner);
	free(image);
	free(domain);
	virt_vm_unref(vm);
	return ok;
}

static bool execute(efi_domain*domain,const char*path,efi_status expected){
	char*argv[]={(char*)path,NULL};
	/* The task constructor consumes this reference even when it fails. */
	task*child=user_task_create_format_args("efi-bridge",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release_context);
	if(!check(child!=NULL,"create an image for the common service matrix"))return false;
	task*pin=task_get(child);
	if(task_start(child)){
		user_task_discard(child);
		task_put(pin);
		return check(false,"start the common service matrix image");
	}
	int code=-1;
	bool success=!task_join_handoff(child,&code)&&code==(expected==EFI_SUCCESS?0:1)&&
		pin->image_status_valid&&pin->image_status==expected;
	if(!success)log_error("bridge image %s exited %d, exec error %d, status %#llx",path,code,pin->exec_error,
		(unsigned long long)pin->image_status);
	check(success,"the same EFI image preserves its complete result at both execution levels");
	efi_service_trace_record record={0};
	bool found=!efi_service_trace_latest_call(domain->id,pin->pid,&record);
	bool el1=domain->execution==EFI_EXECUTION_EL1;
	bool origin=found&&(record.esr>>26)==(el1?0x16U:0x15U)&&
		(record.esr&UINT16_MAX)==EFI_SVC_IMMEDIATE;
	if(el1)origin=origin&&record.engine==domain->engine&&
		((record.pstate&15)==4||(record.pstate&15)==5);
	else origin=origin&&(record.pstate&15)==0;
	if(!origin)log_error("bridge origin %s: found=%u engine=%u pstate=%#llx esr=%#llx",path,found,
		record.engine,(unsigned long long)record.pstate,(unsigned long long)record.esr);
	check(origin,"host-captured trap syndrome and saved PSTATE prove physical service execution level");
	if(success&&origin)log_info("EFI_BRIDGE_ORIGIN: %s el%u engine=%u mode=%#llx ec=%#llx",path,el1?1:0,
		record.engine,(unsigned long long)(record.pstate&15),(unsigned long long)(record.esr>>26));
	task_put(pin);
	return success&&origin;
}

static int bridge_selftest(void){
	static const struct{
		const char*path;
		efi_status status;
	}images[]={
		{"/efi/probe.efi",EFI_SUCCESS},
		{"/efi/runtime.efi",EFI_SUCCESS},
		{"/efi/callback.efi",EFI_SUCCESS},
		{"/efi/protocol.efi",EFI_SUCCESS},
		{"/efi/device-path-probe.efi",EFI_SUCCESS},
		{"/efi/hash2-probe.efi",EFI_SUCCESS},
		{"/efi/metronome-probe.efi",EFI_SUCCESS},
		{"/efi/error.efi",EFI_OUT_OF_RESOURCES},
	};
	passed=failed=0;
	if(!creation_failure_releases_context())goto done_without_domains;
	if(!trace_engine_fixture())goto done_without_domains;
	efi_domain*domains[2]={efi_domain_create(10,EFI_EXECUTION_EL0),efi_domain_create(10,EFI_EXECUTION_EL1)};
	if(!check(domains[0]&&domains[1],"both explicit levels are mandatory; missing EL2 cannot skip bridge acceptance"))goto done;
	for(unsigned level=0;level<ARRAY_SIZE(domains);level++){
		for(unsigned i=0;i<ARRAY_SIZE(images);i++)
			if(!execute(domains[level],images[i].path,images[i].status))goto done;
		log_info("EFI_BRIDGE_MATRIX_PASS: el%u images=%zu",level,ARRAY_SIZE(images));
	}
done:
	for(unsigned level=0;level<ARRAY_SIZE(domains);level++){
		if(!domains[level])continue;
		check(!efi_domain_terminate(domains[level]),"terminate the tested Runtime and drain its execution threads");
		efi_domain_info info;
		check(!efi_domain_query(domains[level],&info)&&info.state==EFI_DOMAIN_DEAD&&info.pages==info.free_pages,
			"common services and protocol callbacks release every Runtime allocation");
		efi_domain_unref(domains[level]);
	}
done_without_domains:
	log_info("EFI service bridge self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_service_bridge,"efi-service-bridge","mandatory EL0 and EL1 service/protocol matrix",
	bridge_selftest,SELFTEST_EXPLICIT);
