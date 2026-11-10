/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-dispatcher-test"
#include"../../uefi/execution/execution-private.h"
#include"../../../utils/efi-fixtures/dispatch-contract.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static void context_release(void*data){
	efi_domain_unref(data);
}

static bool execute(efi_domain*domain,const char*path){
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args("efi-dispatch-probe",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),context_release);
	check(child!=NULL,"create a native EFI dispatcher fixture task");
	if(!child)return false;
	task*pin=task_get(child);
	int r=task_start(child),code=-1;
	bool success=false;
	check(!r,"start the native EFI dispatcher fixture");
	if(r)user_task_discard(child);
	else{
		success=!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS;
		check(success,"native EFI producer/consumer returns success");
	}
	task_put(pin);
	return success;
}

static bool read_contract(efi_domain*domain,dispatch_contract*contract){
	static const efi_guid guid=EFI_DISPATCH_PROTOCOL_GUID;
	uintn_t interface=0;
	dispatch_marker_protocol marker;
	if(efi_protocol_first(domain,&guid,&interface)||mm_copy_from_user(domain->mm,&marker,interface,sizeof(marker)))return false;
	if(marker.signature!=EFI_DISPATCH_CONTRACT_SIGNATURE||!marker.contract)return false;
	uintn_t address=(uintn_t)marker.contract,base=mm_pinned_phys(domain->memory);
	size_t size=mm_pinned_size(domain->memory);
	if(address<base||address-base>size||sizeof(*contract)>size-(address-base))return false;
	const dispatch_contract*shared=(void*)mm_phys_to_virt(address);
	(void)__atomic_load_n(&shared->callback_calls,__ATOMIC_ACQUIRE);
	return !mm_copy_from_user(domain->mm,contract,address,sizeof(*contract))&&contract->signature==EFI_DISPATCH_CONTRACT_SIGNATURE;
}

static bool wait_callbacks(efi_domain*domain,unsigned wanted,dispatch_contract*contract){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when read_contract(domain,contract)&&contract->callback_calls>=wanted OR !efi_event_live(domain)",__FILE__,__LINE__);
		do{
			if(read_contract(domain,contract)&&contract->callback_calls>=wanted)return true;
			if(!efi_event_live(domain))return false;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static bool wait_idle(efi_domain*domain){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when empty",__FILE__,__LINE__);
		do{
			spinlock_lock(&domain->event_lock);
			bool empty=!domain->dispatcher_present&&!domain->callback_active;
			spinlock_unlock(&domain->event_lock);
			if(empty)return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static bool wait_dead(efi_domain*domain){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when !efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
		do{
			efi_domain_info info;
			if(!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD)return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static void autonomous_test(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	efi_domain_info before={0},after={0};
	dispatch_contract contract={0};
	check(domain!=NULL,"create an isolated Runtime for autonomous callbacks");
	if(!domain)return;
	check(!efi_execution_tables_create(domain),"prepare service tables before measuring ownership");
	efi_domain_query(domain,&before);
	if(!execute(domain,"/efi/dispatch-producer.efi"))goto done;
	mutex_lock_uninterruptible(&domain->lock);
	bool no_app=!domain->active;
	mutex_unlock(&domain->lock);
	check(no_app,"the producer exited and no foreground EFI App remains");
	check(wait_callbacks(domain,EFI_DISPATCH_REQUIRED_CALLBACKS,&contract),"periodic guest callbacks advance without a live App");
	unsigned count=contract.callback_calls;
	check(wait_callbacks(domain,count+EFI_DISPATCH_REQUIRED_CALLBACKS,&contract),"background callbacks keep advancing independently");
	check(
		!contract.callback_errors&&contract.nested_calls>=contract.callback_calls*EFI_DISPATCH_NESTED_CALLS&&
		contract.last_crc32==UINT32_C(0xCBF43926)&&contract.self_unload_status==EFI_ACCESS_DENIED,
		"background callbacks preserve context, nested services and active-image protection"
	);
	if(!execute(domain,"/efi/dispatch-consumer.efi"))goto done;
	check(wait_idle(domain),"closing the last resident notification stops its dispatcher");
	check(
		!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&before)==efi_domain_info_used_pages(&after),
		"driver, worker stack, handles, events and Pool pages return exactly once"
	);
done:
	efi_domain_terminate(domain);
	check(wait_dead(domain),"autonomous Runtime cleanup completes without stale worker references");
	efi_domain_unref(domain);
}

static void destroy_idle_test(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	dispatch_contract contract={0};
	check(domain!=NULL,"create a Runtime for explicit idle dispatcher destruction");
	if(!domain)return;
	if(!execute(domain,"/efi/dispatch-producer.efi"))goto done;
	if(!wait_callbacks(domain,EFI_DISPATCH_REQUIRED_CALLBACKS,&contract))goto done;
	check(!efi_event_set_timer(domain,(uintn_t)contract.event,timer_cancel,0),"cancel the timer while retaining its resident event");
	bool inactive=false;
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when inactive",__FILE__,__LINE__);
		do{
			spinlock_lock(&domain->event_lock);
			/* Cancelling a timer preserves notifications that were already queued. */
			inactive=!domain->callback_active&&!domain->event_notifications;
			spinlock_unlock(&domain->event_lock);
			if(inactive)break;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	check(inactive,"the idle dispatcher has no executing or already queued callback");
	int destroyed=efi_domain_destroy(domain);
	if(destroyed){
		mutex_lock_uninterruptible(&domain->lock);
		spinlock_lock(&domain->event_lock);
		size_t active=domain->active,callbacks=domain->callback_active;
		size_t providers=domain->provider_calls,background=domain->provider_background_calls;
		void*queued=domain->event_notifications,*dispatcher=domain->dispatcher;
		spinlock_unlock(&domain->event_lock);
		mutex_unlock(&domain->lock);
		log_error(
			"idle destroy error %d: App %zu callback %zu queued %p providers %zu background %zu dispatcher %p",
			destroyed,active,callbacks,queued,providers,background,dispatcher
		);
	}
	check(!destroyed,"destroy stops a waiting dispatcher before unmapping its Runtime");
	check(wait_dead(domain)&&wait_idle(domain),"destroy leaves no dispatcher or callback reference");
done:
	efi_domain_terminate(domain);
	wait_dead(domain);
	efi_domain_unref(domain);
}

static void fault_test(void){
	efi_domain*domain=efi_domain_default_get(),*replacement=NULL;
	efi_domain_info before={0},after={0};
	check(domain!=NULL,"get the default Runtime for a background callback fault");
	if(!domain)return;
	efi_domain_query(domain,&before);
	if(!execute(domain,"/efi/dispatch-fault-producer.efi"))goto done;
	check(wait_dead(domain),"a fault in an autonomous callback terminates its full Runtime");
	replacement=efi_domain_default_get();
	check(replacement&&replacement!=domain,"default Runtime is rebuilt after a background fault");
	check(
		replacement&&!efi_domain_query(replacement,&after)&&after.state==EFI_DOMAIN_LIVE&&after.generation==before.generation+1,
		"background fault reconstruction preserves default identity and advances generation"
	);
	if(replacement)check(execute(replacement,"/efi/probe.efi"),"the rebuilt default Runtime executes native services");
done:
	if(replacement)efi_domain_unref(replacement);
	efi_domain_terminate(domain);
	wait_dead(domain);
	efi_domain_unref(domain);
}

static int efi_dispatcher_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/dispatch-producer.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	autonomous_test();
	destroy_idle_test();
	fault_test();
	log_info("EFI dispatcher self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_dispatcher,"efi-dispatcher","resident EFI event dispatcher self test",efi_dispatcher_selftest,SELFTEST_ALLOW_ENODEV);
