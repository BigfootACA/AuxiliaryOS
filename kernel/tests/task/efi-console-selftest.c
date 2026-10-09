/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-console-test"
#include"../../uefi/providers/console/console-private.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static efi_status call(efi_domain*domain,efi_console_method method,const uint64_t*args){
	return efi_provider_invoke(domain,EFI_PROVIDER_CONSOLE,method,args);
}

static bool readiness(void*context){
	return __atomic_load_n((bool*)context,__ATOMIC_ACQUIRE);
}

static void level_event_test(efi_domain*domain){
	uintn_t event=0;
	bool ready=true;
	if(efi_event_create(domain,0,0,0,0,&event)){
		check(false,"create a level readiness event");
		return;
	}
	check(!efi_event_set_readiness(domain,event,readiness,&ready),"attach a bounded kernel readiness predicate");
	check(!efi_event_check(domain,event)&&!efi_event_check(domain,event),"repeated CheckEvent keeps a queued source ready without consuming its data");
	size_t index=SIZE_MAX;
	check(!efi_event_wait(domain,&event,1,&index)&&index==0,"WaitForEvent observes an already-ready source");
	check(!efi_event_check(domain,event),"waiting does not turn a still-ready source into NOT_READY");
	__atomic_store_n(&ready,false,__ATOMIC_RELEASE);
	check(efi_event_check(domain,event)==EFI_NOT_READY,"draining the source clears the event's readiness");
	check(!efi_event_signal(domain,event)&&efi_event_check(domain,event)==EFI_NOT_READY,"manual signal cannot invent data for a level source");
	check(!efi_event_set_readiness(domain,event,NULL,NULL)&&!efi_event_close(domain,event),"detach readiness before releasing its context and event");
}

static void isolated_interfaces_test(void){
	efi_domain*a=efi_domain_create(9,EFI_EXECUTION_EL0),*b=efi_domain_create(9,EFI_EXECUTION_EL0);
	uintn_t page_a=0,page_b=0;
	check(a&&b,"create two isolated console Runtime views");
	if(!a||!b)goto done;
	if(!efi_execution_tables_create(a)&&!efi_execution_tables_create(b))check(true,"initialize both console providers");
	else{
		check(false,"initialize both console providers");
		goto done;
	}
	efi_execution_tables*ta=(void*)mm_phys_to_virt(a->tables),*tb=(void*)mm_phys_to_virt(b->tables);
	uintn_t input=0,output=0,extended=0;
	check(
		!efi_protocol_lookup(a,(uintn_t)ta->system.con_stdin_handle,&gEfiSimpleTextInProtocolGuid,&input)&&input==(uintn_t)ta->system.con_stdin&&
		!efi_protocol_lookup(a,(uintn_t)ta->system.con_stdin_handle,&gEfiSimpleTextInputExProtocolGuid,&extended)&&extended&&
		!efi_protocol_lookup(a,(uintn_t)ta->system.con_stdout_handle,&gEfiSimpleTextOutProtocolGuid,&output)&&output==(uintn_t)ta->system.con_stdout,
		"SystemTable streams name installed Basic/Extended input and output interfaces"
	);
	if(efi_domain_allocate_owned(a,efi_bs_data,1,VM_READ|VM_WRITE,&page_a)||efi_domain_allocate_owned(b,efi_bs_data,1,VM_READ|VM_WRITE,&page_b))goto done;
	uint64_t args[8]={(uintn_t)tb->system.con_stdout,0,page_a,page_a+16};
	check(call(a,EFI_CONSOLE_TEXT_QUERY_MODE,args)==EFI_INVALID_PARAMETER,"foreign Runtime TextOut This is rejected");
	args[0]=output,args[2]=page_b,args[3]=page_b+16;
	check(call(a,EFI_CONSOLE_TEXT_QUERY_MODE,args)==EFI_INVALID_PARAMETER,"foreign output buffers are rejected without writing the other Runtime");
	args[0]=input,args[1]=page_b;
	check(call(a,EFI_CONSOLE_INPUT_READ,args)==EFI_INVALID_PARAMETER,"foreign input buffers are rejected before consuming a key");
	level_event_test(a);
done:
	if(a){
		(void)efi_domain_destroy(a);
		efi_domain_unref(a);
	}
	if(b){
		(void)efi_domain_destroy(b);
		efi_domain_unref(b);
	}
}

static void release_context(void*context){
	efi_domain_unref(context);
}

static void native_test(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!domain){
		check(false,"create a native console fixture Runtime");
		return;
	}
	char*argv[]={"/efi/console-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-console-probe",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release_context);
	check(child!=NULL,"prepare native console services and real QEMU RX fixture");
	if(child){
		task*pin=task_get(child);
		int r=task_start(child),code=-1;
		if(r){
			check(false,"start native console fixture");
			user_task_discard(child);
		}else check(
			!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"native TextOut, serial key wait/reset and InEx callback contract passes"
		);
		task_put(pin);
	}
	check(!efi_domain_destroy(domain),"destroy stops console and dispatcher workers before unmapping");
	efi_domain_info info;
	check(
		!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,
		"console interfaces, event payloads and key-notify tombstones are released on Runtime destruction"
	);
	uint64_t deadline=timer_read_milliseconds()+5000;
	while(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)!=1&&timer_read_milliseconds()<deadline)task_msleep(1);
	check(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)==1,"console host workers leave no Runtime reference cycle");
	efi_domain_unref(domain);
}

static int console_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/console-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	isolated_interfaces_test();
	native_test();
	log_info("EFI console self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_console,"efi-console","EFI console and actual serial RX self test",console_selftest,SELFTEST_ALLOW_ENODEV);
