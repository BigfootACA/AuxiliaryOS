/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-timer-arch-test"
#include"../../uefi/providers/timer/timer-private.h"
#include"../../uefi/providers/call-private.h"
#include"../../uefi/providers/provider-handoff.h"
#include"../../../utils/efi-fixtures/timer-arch-contract.h"
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>

static unsigned passed,failed;
static const efi_guid timer_guid=EFI_TIMER_ARCH_PROTOCOL_GUID;
static const efi_guid driver_guid=EFI_TIMER_DRIVER_GUID;

static bool check(bool success,const char*message){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",message);
	return success;
}

static efi_timer_state*state_get(efi_domain*domain){
	efi_provider_instance*instance=efi_provider_call_get(domain,EFI_PROVIDER_TIMER,EFI_PROVIDER_CALL_INVOKE);
	if(!instance)return NULL;
	efi_timer_state*state=efi_timer_state_ref(instance->state);
	efi_provider_call_put(domain,instance);
	return state;
}

static void cleanup(efi_domain*domain){
	if(!domain)return;
	efi_timer_state*state=state_get(domain);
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
		"Timer Runtime teardown frees source pages, mappings and image references"
	);
	check(
		!state||(!state->worker_present&&!state->source&&!state->retired&&state->stop),
		"timer producer and persistent callback sources both quiesce before destruction"
	);
	efi_timer_state_put(state);
	efi_domain_unref(domain);
}

static void metadata(void){
	efi_domain*a=efi_domain_create(10,EFI_EXECUTION_EL0),*b=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(a&&b&&!efi_execution_tables_create(a)&&!efi_execution_tables_create(b),"prepare two Timer protocol Runtimes"))goto done;
	uintn_t first=0,second=0,output=0;
	if(!check(
		efi_protocol_first(a,&timer_guid,&first)==EFI_SUCCESS&&efi_protocol_first(b,&timer_guid,&second)==EFI_SUCCESS&&first!=second,
		"actual Timer protocols have independent Runtime identities"
	))goto done;
	if(!check(efi_domain_allocate_owned(a,efi_bs_data,1,VM_READ|VM_WRITE,&output)==EFI_SUCCESS,"allocate a real writable timer output"))goto done;
	uint64_t args[]={first,output};
	check(
		efi_provider_invoke(a,EFI_PROVIDER_TIMER,EFI_TIMER_GET_PERIOD,args)==EFI_SUCCESS&&*(uint64_t*)mm_phys_to_virt(output),
		"GetTimerPeriod reports a real nonzero clockevent period"
	);
	check(
		efi_provider_invoke(b,EFI_PROVIDER_TIMER,EFI_TIMER_GET_PERIOD,args)==EFI_INVALID_PARAMETER,
		"cached This and outputs cannot cross Runtime boundaries"
	);
	uint64_t before=*(uint64_t*)mm_phys_to_virt(output);
	args[1]=UINT64_MAX;
	check(efi_provider_invoke(a,EFI_PROVIDER_TIMER,EFI_TIMER_SET_PERIOD,args)==EFI_DEVICE_ERROR,"reject period rounding and deadline overflow");
	args[1]=output;
	check(
		efi_provider_invoke(a,EFI_PROVIDER_TIMER,EFI_TIMER_GET_PERIOD,args)==EFI_SUCCESS&&*(uint64_t*)mm_phys_to_virt(output)==before,
		"failed programming preserves the old period transactionally"
	);
	args[1]=0;
	check(
		efi_provider_invoke(a,EFI_PROVIDER_TIMER,EFI_TIMER_REGISTER_HANDLER,args)==EFI_INVALID_PARAMETER,
		"unregistering an absent handler is invalid"
	);
	check(efi_provider_invoke(a,EFI_PROVIDER_TIMER,EFI_TIMER_SOFT_INTERRUPT,args)==EFI_SUCCESS,"soft interrupts without a handler are harmless");
done:
	cleanup(b);
	cleanup(a);
}

static void release(void*context){
	efi_domain_unref(context);
}

static void peer_pin(efi_domain*domain){
	uintn_t address=0;
	if(!check(efi_protocol_first(domain,&driver_guid,&address)==EFI_SUCCESS,"locate a real resident IRQ producer for concurrent unload"))return;
	timer_probe_phase phase=TIMER_PROBE_PIN_HOLD;
	int written=mm_copy_to_user(domain->mm,address+offsetof(timer_fixture_control,phase),&phase,sizeof(phase));
	if(!check(!written,"request an actual running IRQ callback"))return;
	timer_fixture_control control={0};
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when control.entered",__FILE__,__LINE__);
		do{
			(void)mm_copy_from_user(domain->mm,&control,address,sizeof(control));
			if(control.entered)break;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	if(!check(control.entered,"the producer really enters a held IRQ before starting its unload peer"))return;
	char*argv[]={"/efi/timer-arch-peer.efi",NULL};
	task*peer=user_task_create_format_args("timer-peer",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	bool started=false;
	if(check(peer!=NULL,"prepare a distinct APPLICATION-TPL EFI unload caller")){
		if(!task_start(peer))started=true;
		else user_task_discard(peer);
	}
	if(started){
		int code=-1;
		check(!task_join(peer,&code)&&!code,"a valid peer unload is rejected while the callback producer is pinned");
	}
	uint32_t done=1;
	(void)mm_copy_to_user(domain->mm,address+offsetof(timer_fixture_control,release),&done,sizeof(done));
	(void)mm_copy_from_user(domain->mm,&control,address,sizeof(control));
	check(started&&control.pin_status==EFI_ACCESS_DENIED,"producer protection is independent of the high-TPL API guard");
}

static void handoff(efi_domain*domain,efi_timer_state*state){
	if(!check(state!=NULL,"retain the actual Timer provider for EBS cleanup"))return;
	void*snapshot=NULL;
	if(!check(!efi_timer_handoff_ops.prepare(domain,state,&snapshot),"pause a resident IRQ producer for EBS"))return;
	check(state->prepared&&state->paused&&state->source,"preparation retains the registered source without delivering IRQs");
	check(
		!efi_timer_handoff_ops.release(domain,state,snapshot)&&!state->prepared&&!state->paused&&state->source,
		"cancelling EBS resumes the original registered IRQ producer"
	);
	snapshot=NULL;
	if(!check(!efi_timer_handoff_ops.prepare(domain,state,&snapshot),"prepare another EBS transaction"))return;
	uint64_t args[]={state->backing,1};
	check(
		efi_provider_invoke(domain,EFI_PROVIDER_TIMER,EFI_TIMER_SET_PERIOD,args)==EFI_ACCESS_DENIED&&
		efi_provider_invoke(domain,EFI_PROVIDER_TIMER,EFI_TIMER_REGISTER_HANDLER,args)==EFI_ACCESS_DENIED,
		"EBS preparation rejects new periodic work and handler registration"
	);
	args[1]=0;
	check(
		efi_provider_invoke(domain,EFI_PROVIDER_TIMER,EFI_TIMER_SET_PERIOD,args)==EFI_SUCCESS&&
		efi_provider_invoke(domain,EFI_PROVIDER_TIMER,EFI_TIMER_REGISTER_HANDLER,args)==EFI_SUCCESS,
		"an EBS notification may disable and unregister its Timer producer"
	);
	check(
		!state->source&&state->retired&&state->retired->closed&&!state->period,
		"EBS unregister closes callbacks while retaining their backing until rollback or Runtime teardown"
	);
	check(
		!efi_timer_handoff_ops.release(domain,state,snapshot)&&!state->retired&&!state->source&&!state->period&&!state->prepared,
		"EBS rollback frees deferred resources and preserves explicit disable/unregister choices"
	);
}

static void native(bool fault,bool resident){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!check(domain&&!efi_execution_tables_create(domain),"prepare an actual Timer IRQ Runtime"))goto done;
	efi_domain_info before={0};
	(void)efi_domain_query(domain,&before);
	log_debug("EFI Timer native execution: %s",domain->execution==EFI_EXECUTION_EL1?"el1":"el0");
	char*argv[]={resident?"/efi/timer-arch-driver.efi":fault?"/efi/timer-arch-fault.efi":"/efi/timer-arch-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-timer-arch",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(!check(child!=NULL,"load a real native timer fixture"))goto done;
	task*pin=task_get(child);
	if(task_start(child)){
		check(false,"start native Timer fixture");
		user_task_discard(child);
		task_put(pin);
		goto done;
	}
	int code=-1,result=task_join(child,&code);
	if(fault){
		efi_domain_info info={0};
		(void)efi_domain_query(domain,&info);
		check(!result&&code!=0&&info.state!=EFI_DOMAIN_LIVE,"a real IRQ handler fault aborts only its Runtime before external cleanup");
	}else check(
		!result&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		"native periods, masks, TPL, Stall, stable maps and resident producer lifecycle pass"
	);
	task_put(pin);
	if(!fault&&!resident){
		bool dispatcher=true;
		{
			selftest_wait _do_wait=selftest_wait_begin("loop exit: if(dispatcher)task_msleep(1);",__FILE__,__LINE__);
			do{
				spinlock_lock(&domain->event_lock);
				dispatcher=domain->dispatcher_present;
				spinlock_unlock(&domain->event_lock);
				if(dispatcher)task_msleep(1);
			}while(((dispatcher) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		efi_domain_info after={0};
		(void)efi_domain_query(domain,&after);
		check(
			!dispatcher&&after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before),
			"unregister/unload return all persistent source and dispatcher pages to baseline"
		);
	}
	if(resident){
		timer_fixture_control control={0};
		{
			selftest_wait _do_wait=selftest_wait_begin("loop exit when control.count>=2",__FILE__,__LINE__);
			do{
				uintn_t address=0;
				if(efi_protocol_first(domain,&driver_guid,&address)==EFI_SUCCESS)
					(void)mm_copy_from_user(domain->mm,&control,address,sizeof(control));
				if(control.count>=2)break;
				task_msleep(1);
			}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		mutex_lock_uninterruptible(&domain->lock);
		bool background=!domain->active;
		mutex_unlock(&domain->lock);
		check(
			background&&control.count>=2&&control.status==EFI_SUCCESS&&control.unload_status==EFI_UNSUPPORTED,
			"a resident DXE receives real IRQs through the orphan dispatcher after its entry thread exits"
		);
		peer_pin(domain);
		efi_timer_state*state=state_get(domain);
		uintn_t handle=0;
		if(state){
			uintn_t flags=spinlock_lock_irqsave(&state->lock);
			if(state->source)handle=state->source->handle;
			spinlock_unlock_irqrestore(&state->lock,flags);
		}
		check(
			handle&&efi_event_validate(domain,handle)==EFI_INVALID_PARAMETER&&efi_event_signal(domain,handle)==EFI_INVALID_PARAMETER&&
			efi_event_close(domain,handle)==EFI_INVALID_PARAMETER,"private IRQ sources are not public CreateEvent/SignalEvent/CloseEvent handles"
		);
		handoff(domain,state);
		efi_timer_state_put(state);
	}
done:
	cleanup(domain);
}

static int timer_arch_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/timer-arch-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	metadata();
	native(false,false);
	native(false,true);
	native(true,false);
	log_info("EFI Timer architectural self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_timer_arch,"efi-timer-arch","PI Timer IRQs, masks, elapsed time and lifecycle",timer_arch_selftest,SELFTEST_ALLOW_ENODEV);
