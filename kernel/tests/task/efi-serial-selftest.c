/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-serial-test"
#include"../../uefi/providers/console/console-private.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static efi_status call(efi_domain*domain,efi_console_method method,const uint64_t*args){
	return efi_provider_invoke(domain,EFI_PROVIDER_CONSOLE,method,args);
}

static efi_console_device*serial_device(efi_domain*domain,uint64_t endpoint){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when !state OR found",__FILE__,__LINE__);
		do{
			efi_console_state*state=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
			if(!state)return NULL;
			mutex_lock_uninterruptible(&state->devices_lock);
			efi_console_device*found=NULL;
			for(list*l=list_first(state->devices);l;l=list_next(l)){
				container_val(device,l,efi_console_device,node);
				if(device->serial_supported&&device->present&&device->record.console&&(!endpoint||device->record.id==endpoint)){
					found=device;
					break;
				}
			}
			mutex_unlock(&state->devices_lock);
			if(found)return found;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return NULL;
}

static void destroy(efi_domain*domain){
	if(!domain)return;
	check(!efi_domain_destroy(domain),"destroy SerialIo Runtime after its calls finish");
	efi_domain_info info;
	check(
		!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,
		"SerialIo interfaces and owned stubs leave no physical pool allocations"
	);
	selftest_wait_while(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)!=1)task_msleep(1);
	check(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)==1,"SerialIo subscriptions do not retain a destroyed Runtime");
	efi_domain_unref(domain);
}

static void isolated_test(void){
	efi_domain*a=efi_domain_create(9,EFI_EXECUTION_EL0),*b=efi_domain_create(9,EFI_EXECUTION_EL0);
	efi_console_device*da=NULL,*db=NULL;
	uintn_t page_a=0,page_b=0;
	uint32_t controls=0;
	bool restore=false;
	if(!check(a&&b,"create isolated SerialIo Runtime views"))goto done;
	if(!check(!efi_execution_tables_create(a)&&!efi_execution_tables_create(b),"prepare actual SerialIo providers"))goto done;
	da=serial_device(a,0);
	db=da?serial_device(b,da->record.id):NULL;
	if(!check(da&&db,"find the same physical console backend in both Runtimes"))goto done;
	if(!check(
		!efi_domain_allocate_owned(a,efi_bs_data,1,VM_READ|VM_WRITE,&page_a)&&
		!efi_domain_allocate_owned(b,efi_bs_data,1,VM_READ|VM_WRITE,&page_b),
		"allocate private serial transfer argument pages"
	))goto done;
	uintn_t size=1;
	uint8_t byte=0x5a;
	(void)mm_copy_to_user(a->mm,page_a,&size,sizeof(size));
	(void)mm_copy_to_user(b->mm,page_b,&size,sizeof(size));
	(void)mm_copy_to_user(a->mm,page_a+32,&byte,sizeof(byte));
	uint64_t args[8]={db->serial_address,page_a};
	check(call(a,EFI_CONSOLE_SERIAL_GET_CONTROL,args)==EFI_INVALID_PARAMETER,"foreign Runtime SerialIo This is rejected");
	args[0]=da->serial_address,args[1]=page_b;
	check(call(a,EFI_CONSOLE_SERIAL_GET_CONTROL,args)==EFI_INVALID_PARAMETER,"GetControl cannot write a foreign Runtime buffer");
	args[1]=page_b,args[2]=page_a+32;
	check(call(a,EFI_CONSOLE_SERIAL_READ,args)==EFI_INVALID_PARAMETER,"Read rejects foreign BufferSize before consuming raw RX");
	args[1]=page_a,args[2]=page_b+32;
	check(call(a,EFI_CONSOLE_SERIAL_WRITE,args)==EFI_INVALID_PARAMETER,"Write rejects a foreign source before transmitting it");
	check(call(a,EFI_CONSOLE_SERIAL_READ,args)==EFI_INVALID_PARAMETER,"Read rejects a foreign destination before consuming raw RX");
	args[1]=page_a;
	if(!check(!call(a,EFI_CONSOLE_SERIAL_GET_CONTROL,args),"snapshot physical serial control before software-loop isolation"))goto done;
	(void)mm_copy_from_user(a->mm,&controls,page_a,sizeof(controls));
	controls&=EFI_SERIAL_DATA_TERMINAL_READY|EFI_SERIAL_REQUEST_TO_SEND|EFI_SERIAL_HARDWARE_FLOW_CONTROL_ENABLE|EFI_SERIAL_HARDWARE_LOOPBACK_ENABLE;
	args[1]=controls|EFI_SERIAL_SOFTWARE_LOOPBACK_ENABLE;
	if(!check(!call(a,EFI_CONSOLE_SERIAL_SET_CONTROL,args),"enable private loopback in the first Runtime"))goto done;
	restore=true;
	args[0]=db->serial_address;
	if(!check(!call(b,EFI_CONSOLE_SERIAL_SET_CONTROL,args),"enable private loopback in the second Runtime"))goto done;
	/* This kernel fixture shortens only the private timeout, without reconfiguring the shared UART. */
	mutex_lock_uninterruptible(&db->serial_lock);
	db->serial_mode.timeout=2000;
	mutex_unlock(&db->serial_lock);
	(void)mm_copy_to_user(a->mm,page_a,&size,sizeof(size));
	args[0]=da->serial_address,args[1]=page_a,args[2]=page_a+32;
	check(!call(a,EFI_CONSOLE_SERIAL_WRITE,args),"first Runtime writes one byte into its own software FIFO");
	args[0]=db->serial_address,args[1]=page_b,args[2]=page_b+32;
	check(call(b,EFI_CONSOLE_SERIAL_READ,args)==EFI_TIMEOUT,"another Runtime cannot consume the first Runtime's software FIFO");
	(void)mm_copy_from_user(b->mm,&size,page_b,sizeof(size));
	check(!size,"isolated empty loopback timeout returns zero actual bytes");
	args[0]=da->serial_address,args[1]=page_a,args[2]=page_a+33;
	check(!call(a,EFI_CONSOLE_SERIAL_READ,args),"first Runtime retains its byte after the other Runtime times out");
	(void)mm_copy_from_user(a->mm,&byte,page_a+33,sizeof(byte));
	check(byte==0x5a,"private loopback retains the original binary byte");
done:
	if(restore){
		uint64_t args[8]={da->serial_address,controls};
		check(!call(a,EFI_CONSOLE_SERIAL_SET_CONTROL,args),"restore first Runtime serial control");
		args[0]=db->serial_address;
		check(!call(b,EFI_CONSOLE_SERIAL_SET_CONTROL,args),"restore second Runtime serial control");
	}
	destroy(a);
	destroy(b);
}

static void release_context(void*context){
	efi_domain_unref(context);
}

static void native_test(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create native SerialIo fixture Runtime"))return;
	char*argv[]={"/efi/serial-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-serial-probe",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release_context);
	if(check(child!=NULL,"prepare the native seven-scalar SerialIo fixture")){
		task*pin=task_get(child);
		int code=-1;
		if(task_start(child)){
			check(false,"start native SerialIo fixture");
			user_task_discard(child);
		}else check(
			!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"native raw UART, timeout, reset, attributes, control and writable Mode contract passes"
		);
		task_put(pin);
	}
	destroy(domain);
}

static int serial_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/serial-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	isolated_test();
	native_test();
	log_info("EFI serial self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	efi_serial,"efi-serial","EFI SerialIo and actual raw UART self test",
	serial_selftest,SELFTEST_ALLOW_ENODEV|SELFTEST_EXPLICIT
);
