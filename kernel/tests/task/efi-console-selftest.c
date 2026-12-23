/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-console-test"
#include"../../uefi/providers/console/console-private.h"
#include"../../uefi/providers/console/keyboard-route.h"
#include"../../uefi/providers/provider-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/task/poll.h>
#include<kernel/tty/tty.h>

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

static void wait_key_signal_test(efi_domain*domain){
	efi_execution_tables*tables=(void*)mm_phys_to_virt(domain->tables);
	/* The system table names interfaces by the address the image sees. */
	efi_simple_text_input_protocol*input=tables->system.con_stdin?
		(void*)mm_phys_to_virt((uintn_t)tables->system.con_stdin):NULL;
	if(!input||!input->wait_for_key){
		check(false,"the console input interface exposes WaitForKey");
		return;
	}
	check(efi_event_check(domain,(uintn_t)input->wait_for_key)==EFI_NOT_READY,
		"WaitForKey is silent before redirected input");
	check(efi_event_check(domain,(uintn_t)input->wait_for_key)==EFI_NOT_READY,
		"a drained WaitForKey does not retain a signal after rebinding");
}

static void stub_failure_refcount_test(void){
	task*builder=task_current();
	efi_provider_test_fail_stubs=true;
	efi_domain*domain=efi_domain_create(9,EFI_EXECUTION_EL0);
	int before=builder->refs;
	int result=domain?efi_providers_refresh(domain):ENOMEM;
	efi_provider_test_fail_stubs=false;
	check(domain&&result&&efi_provider_state(domain,EFI_PROVIDER_CONSOLE)==NULL,
		"console stub failure leaves no prepared console provider");
	check(builder->refs==before,"failed console creation releases its builder task reference");
	if(domain)efi_domain_unref(domain);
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
	wait_key_signal_test(a);
	stub_failure_refcount_test();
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

static void redirected_input_test(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	file*master=NULL,*slave=NULL;
	task*current=task_current();
	exec_binding*saved_binding=current->exec_binding;
	efi_execution*execution=NULL;
	fd_table*original=current->files,*descriptors=NULL;
	uintn_t buffer=0;
	if(!domain){check(false,"create a redirected console runtime");return;}
	execution=zalloc(sizeof(*execution));
	if(!execution){check(false,"create redirected execution context");goto done;}
	execution->domain=domain;
	execution->binding.ops=&efi_execution_ops;
	bool prepared=!efi_execution_tables_create(domain)&&!efi_providers_refresh(domain)&&
		!pty_open_pair(&master,&slave,true);
	check(prepared,"prepare a real PTY for redirected EFI console input");
	if(!prepared)goto done;
	descriptors=fdtable_new();
	if(!descriptors){check(false,"create redirected console descriptor table");goto done;}
	current->files=descriptors;
	file*input=file_ref(slave);
	if(fd_install_at(0,input,0)<0){file_unref(input);goto done;}
	int bound=efi_console_bind_input(execution);
	current->exec_binding=&execution->binding;
	current->files=original;
	check(!bound,"bind standard EFI input to the calling task's PTY");
	if(bound)goto done;
	efi_console_state*state=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
	if(efi_domain_allocate_pool(domain,efi_bs_data,sizeof(efi_input_key),&buffer))goto done;
	uint64_t arguments[]={state->standard_input->input_address,buffer};
	efi_key_data physical={.key.unicode_char=L'z'};
	efi_console_route_key(domain,&physical);
	check(call(domain,EFI_CONSOLE_INPUT_READ,arguments)==EFI_NOT_READY,"redirected EFI input excludes the physical keyboard route");
	size_t written=0;
	check(!file_write(master,"x",1,&written)&&written==1,"send an actual terminal byte to EFI");
	selftest_wait_while(!efi_console_input_ready(state->standard_input))task_msleep(1);
	check((file_poll(slave,NULL)&POLLIN)!=0,"console worker leaves redirected bytes for the foreground reader");
	efi_status status=call(domain,EFI_CONSOLE_INPUT_READ,arguments);
	efi_input_key key={0};
	int copied=mm_copy_from_user(domain->mm,&key,buffer,sizeof(key));
	check(!status&&!copied&&key.unicode_char==L'x',"EFI ReadKeyStroke receives redirected terminal input");
done:
	if(execution)efi_console_unbind_input(execution);
	current->exec_binding=saved_binding;
	free(execution);
	current->files=original;
	fdtable_unref(descriptors);
	file_unref(master);
	file_unref(slave);
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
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
	selftest_wait_while(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)!=1)task_msleep(1);
	check(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)==1,"console host workers leave no Runtime reference cycle");
	efi_domain_unref(domain);
}

static int console_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/console-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	redirected_input_test();
	isolated_interfaces_test();
	native_test();
	log_info("EFI console self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int redirected_console_selftest(void){
	passed=failed=0;
	redirected_input_test();
	log_info("EFI redirected input self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_console_input,"efi-console-input","EFI redirected console input self test",redirected_console_selftest,0);

REGISTER_DRIVER_SELFTEST(efi_console,"efi-console","EFI console and actual serial RX self test",console_selftest,SELFTEST_ALLOW_ENODEV|SELFTEST_EXPLICIT);
