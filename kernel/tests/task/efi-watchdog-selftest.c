/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-watchdog-test"
#include"../../uefi/domain/watchdog.h"
#include"../../uefi/execution/execution-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>

#define WATCHDOG_FUTURE_SECONDS UINT32_MAX

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void model_tests(void){
	efi_domain*domain=efi_domain_create(2,EFI_EXECUTION_EL0),*other=efi_domain_create(2,EFI_EXECUTION_EL0);
	if(!check(domain&&other,"create two independent watchdog Runtimes"))goto done;
	efi_watchdog_info info={0},before={0};
	efi_domain_info initial={0},after={0};
	(void)efi_domain_query(domain,&initial);
	check(efi_watchdog_set(domain,0,0,(void*)UINTN_MAX,SIZE_MAX)==EFI_SUCCESS,"disable ignores unused diagnostics and needs no timer");
	check(
		efi_watchdog_query(domain,&info,NULL,0)==EFI_SUCCESS&&!info.armed&&!info.worker_present&&!info.generation&&
		!efi_domain_query(domain,&after)&&after.memory_generation==initial.memory_generation,
		"initial disable creates no watchdog worker or firmware allocation"
	);
	uint8_t payload[]={'A',0,0,0,0xa5},copied[sizeof(payload)]={0};
	check(efi_watchdog_set(domain,WATCHDOG_FUTURE_SECONDS,UINT64_C(0x10001),payload,sizeof(payload))==EFI_SUCCESS,"accept UTF16 text followed by an odd binary tail");
	payload[0]='B';
	check(
		efi_watchdog_query(domain,&before,copied,sizeof(copied))==EFI_SUCCESS&&before.armed&&before.worker_present&&
		before.code==UINT64_C(0x10001)&&copied[0]=='A'&&copied[4]==0xa5,
		"the watchdog owns an immutable full text/binary diagnostic snapshot"
	);
	check(
		efi_watchdog_query(other,&info,NULL,0)==EFI_SUCCESS&&!info.armed&&!info.worker_present,
		"another Runtime has no access to or deadline from this watchdog"
	);
	copied[0]=0x77;
	check(
		efi_watchdog_query(domain,&info,copied,1)==EFI_BUFFER_TOO_SMALL&&info.data_size==sizeof(payload)&&copied[0]==0x77,
		"short diagnostic output reports size without modifying caller data"
	);
	const uint8_t unterminated[]={'A',0,'B',0};
	check(
		efi_watchdog_set(domain,1,UINT16_MAX,NULL,0)==EFI_INVALID_PARAMETER&&
		efi_watchdog_set(domain,UINT64_MAX,UINT64_C(0x10001),NULL,0)==EFI_INVALID_PARAMETER&&
		efi_watchdog_set(domain,1,UINT64_C(0x10001),NULL,2)==EFI_INVALID_PARAMETER&&
		efi_watchdog_set(domain,1,UINT64_C(0x10001),unterminated,sizeof(unterminated))==EFI_INVALID_PARAMETER&&
		efi_watchdog_set(domain,1,UINT64_C(0x10001),payload,EFI_WATCHDOG_DATA_LIMIT+1)==EFI_OUT_OF_RESOURCES,
		"reject reserved codes, overflowing deadlines, absent/unterminated payloads and exhausted diagnostic capacity"
	);
	uintn_t foreign=0;
	check(
		efi_domain_allocate_owned(other,efi_loader_data,1,VM_READ|VM_WRITE,&foreign)==EFI_SUCCESS,
		"allocate a real foreign diagnostic address"
	);
	uint64_t arguments[]={1,UINT64_C(0x10002),sizeof(char16),foreign};
	efi_execution*image=zalloc(sizeof(*image));
	if(check(image!=NULL,"prepare an execution context for diagnostic provenance checks")){
		image->domain=domain;
		check(efi_service_watchdog(image,arguments)==EFI_INVALID_PARAMETER,"watchdog service rejects another Runtime's diagnostic backing");
		free(image);
	}
	if(foreign)(void)efi_domain_free_owned(other,foreign,1);
	check(
		efi_watchdog_query(domain,&info,NULL,0)==EFI_SUCCESS&&info.generation==before.generation&&info.deadline==before.deadline&&
		info.code==before.code&&info.armed,"invalid programming leaves the original active deadline and diagnostics unchanged"
	);
	check(efi_watchdog_set(domain,0,0,NULL,0)==EFI_SUCCESS,"cancel an already armed watchdog");
	check(
		efi_watchdog_query(domain,&info,NULL,0)==EFI_SUCCESS&&!info.armed&&!info.code&&!info.data_size&&info.generation>before.generation,
		"cancellation removes the deadline and releases diagnostic storage"
	);
	check(efi_watchdog_set(domain,WATCHDOG_FUTURE_SECONDS,UINT64_C(0x10002),NULL,0)==EFI_SUCCESS,"rearm an existing worker with no diagnostic payload");
	check(!efi_domain_destroy(domain),"destroying an armed Runtime synchronously stops its watchdog wait");
	check(efi_watchdog_set(domain,0,0,NULL,0)==EFI_ABORTED,"a retired Runtime cannot reprogram its watchdog");
done:
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if(other){
		(void)efi_domain_destroy(other);
		efi_domain_unref(other);
	}
}

typedef struct programmer{
	efi_domain*domain;
	bool cancel;
}programmer;

static int program_worker(void*context){
	programmer*test=context;
	for(unsigned i=0;i<64;i++){
		uint64_t timeout=test->cancel?0:WATCHDOG_FUTURE_SECONDS,code=UINT64_C(0x10001)+i;
		if(efi_watchdog_set(test->domain,timeout,code,NULL,0)!=EFI_SUCCESS)return EIO;
		task_yield();
	}
	return 0;
}

static void concurrent_test(void){
	efi_domain*domain=efi_domain_create(2,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create a Runtime for competing enable/cancel callers"))return;
	programmer programmers[]={{domain,false},{domain,true}};
	task*workers[2]={0};
	for(unsigned i=0;i<ARRAY_SIZE(workers);i++){
		workers[i]=task_create_kernel_ex("watchdog-program",program_worker,programmers+i,TASK_PRIORITY_DEFAULT,false);
		if(workers[i]&&task_start(workers[i])){
			task_free(workers[i]);
			workers[i]=NULL;
		}
		check(workers[i]!=NULL,"start a real concurrent watchdog programmer");
	}
	for(unsigned i=0;i<ARRAY_SIZE(workers);i++)if(workers[i]){
		int code=-1;
		check(!task_join(workers[i],&code)&&!code,"enable/cancel callers finish without competing workers or lost references");
	}
	check(efi_watchdog_set(domain,0,0,NULL,0)==EFI_SUCCESS,"serialize a final cancellation after both callers finish");
	check(!efi_domain_destroy(domain),"concurrent programming leaves no worker or attachment teardown stall");
	efi_domain_unref(domain);
}

static void release_domain(void*data){
	efi_domain_unref(data);
}

static task*start_image(efi_domain*domain,const char*path){
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args("efi-watchdog-probe",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release_domain);
	if(child&&task_start(child)){
		user_task_discard(child);
		child=NULL;
	}
	return child;
}

static void native_test(const char*path,bool expire){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0),*foreign=efi_domain_create(2,EFI_EXECUTION_EL0);
	if(!check(domain&&foreign,"create isolated Runtimes for a real watchdog service fixture"))goto done;
	if(!check(!efi_execution_tables_create(domain),"prepare writable Boot Services with watchdog syscall stubs"))goto done;
	task*peer=expire?start_image(domain,"/efi/hold.efi"):NULL;
	if(expire)check(peer!=NULL,"start a second image sharing the watched Runtime");
	task*child=start_image(domain,path);
	if(!check(child!=NULL,"start the actual EFI watchdog program")){
		(void)efi_domain_terminate(domain);
		if(peer)(void)task_join(peer,NULL);
		goto done;
	}
	task*pin=task_get(child);
	int code=-1;
	check(!task_join(child,&code),"the watched native program reaches a real exit");
	if(expire){
		bool killed=code==128+SIGKILL&&!pin->image_status_valid;
		check(killed,"the autonomous watchdog preempts an EFI loop making no service calls");
		if(!killed)(void)efi_domain_terminate(domain);
		if(peer){
			code=-1;
			check(!task_join(peer,&code)&&code==128+SIGKILL,"expiration kills all sibling images in that Runtime");
		}
	}else check(!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,"a cancelled watchdog allows execution beyond its former deadline");
	task_put(pin);
	efi_domain_info info={0};
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when !expire||info.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
		do{
			(void)efi_domain_query(domain,&info);
			if(!expire||info.state==EFI_DOMAIN_DEAD)break;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	check(
		expire?(info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages):(info.state==EFI_DOMAIN_LIVE),
		"timeout reclaims the complete Runtime while cancellation keeps it live"
	);
	check(!efi_domain_query(foreign,&info)&&info.state==EFI_DOMAIN_LIVE,"watchdog expiry preserves other Runtimes and the host kernel");
done:
	if(domain){
		(void)efi_domain_terminate(domain);
		efi_domain_unref(domain);
	}
	if(foreign){
		(void)efi_domain_destroy(foreign);
		efi_domain_unref(foreign);
	}
}

static void default_test(void){
	efi_domain*previous=efi_domain_default_get();
	if(!check(previous!=NULL,"obtain the default Runtime for watchdog reconstruction"))return;
	efi_domain_info old={0},info={0};
	(void)efi_domain_query(previous,&old);
	check(efi_watchdog_set(previous,1,UINT64_C(0x10003),NULL,0)==EFI_SUCCESS,"arm the default Runtime's real watchdog deadline");
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when info.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
		do{
			(void)efi_domain_query(previous,&info);
			if(info.state==EFI_DOMAIN_DEAD)break;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	check(info.state==EFI_DOMAIN_DEAD,"an idle default Runtime also expires autonomously");
	efi_domain*next=efi_domain_default_get();
	check(
		next&&next!=previous&&!efi_domain_query(next,&info)&&info.id==1&&info.generation>old.generation&&info.state==EFI_DOMAIN_LIVE,
		"the default Runtime is recreated after watchdog termination"
	);
	efi_domain_unref(next);
	efi_domain_unref(previous);
}

static int selftest(void){
	passed=failed=0;
	model_tests();
	concurrent_test();
	file*fixture=NULL;
	if(!file_open(NULL,&fixture,"/efi/watchdog-probe.efi",FILE_ROX)){
		file_unref(fixture);
		native_test("/efi/watchdog-probe.efi",true);
		native_test("/efi/watchdog-bad-data.efi",true);
		native_test("/efi/watchdog-cancel.efi",false);
	}else check(false,"native watchdog fixtures are available for autonomous service validation");
	default_test();
	log_info("EFI watchdog self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_watchdog,"efi-watchdog","isolated autonomous EFI watchdog",selftest,0);
