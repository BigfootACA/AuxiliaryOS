/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-metronome-test"
#include"../../uefi/providers/call-private.h"
#include"../../uefi/providers/metronome/metronome-private.h"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/execution/service-delay.h"
#include"../../uefi/lib/delay-deadline.h"
#include"../../../utils/efi-fixtures/metronome-contract.h"
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<efi/protocols/timestamp.h>
#include"../../uefi/providers/timestamp/timestamp-private.h"
#include"../../uefi/providers/reset-notification/reset-notification-private.h"

static unsigned passed,failed;
static const efi_guid metronome_guid=EFI_METRONOME_ARCH_PROTOCOL_GUID;
static const efi_guid control_guid=METRONOME_CONTROL_GUID;
static const efi_guid timestamp_guid=EFI_TIMESTAMP_PROTOCOL_GUID;

static bool check(bool success,const char*message){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",message);
	return success;
}

static void arithmetic(void){
	uint64_t value=17;
	check(efi_delay_deadline(100,5,50000000,&value)&&value==152,"short Stall includes counter and100ns quantization margins");
	check(efi_delay_deadline(100,0,0,&value)&&value==100,"zero Stall needs no calibrated clock");
	value=17;
	check(!efi_delay_deadline(0,1,0,&value)&&value==17,"missing frequency leaves output untouched");
	check(!efi_delay_deadline(UINT64_MAX-1,1,1,&value)&&value==17,"reject deadline addition overflow");
	check(!efi_delay_deadline(0,UINT64_MAX,50000000,&value)&&value==17,"reject microsecond multiplication overflow");
	check(efi_metronome_deadline(1234,1,&value)&&value==2000,"first metronome tick aligns to the real time source");
	check(efi_metronome_deadline(1234,2,&value)&&value==3000,"subsequent ticks retain the immutable calibrated period");
	check(efi_metronome_deadline(1234,0,&value)&&value==1234,"zero ticks preserve the current instant");
	check(efi_metronome_deadline(0,UINT32_MAX,&value)&&value==(uint64_t)UINT32_MAX*1000,"support the complete PI UINT32 tick range");
	value=17;
	check(!efi_metronome_deadline(UINT64_MAX,1,&value)&&value==17,"reject overflowing absolute metronome ticks");
}

static void release(void*context){
	efi_domain_unref(context);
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
	check(info.state==EFI_DOMAIN_DEAD&&info.pages==info.free_pages&&!domain->regions,"timing service teardown releases all mappings and suspended calls");
	efi_domain_unref(domain);
}

static void metadata(void){
	efi_domain*a=efi_domain_create(10,EFI_EXECUTION_EL0),*b=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(a&&b&&!efi_execution_tables_create(a)&&!efi_execution_tables_create(b),"prepare two independent calibrated-clock Runtimes"))goto done;
	uintn_t first=0,second=0;
	const efi_guid reset_guid = {
	    0x9da34ae0, 0xeaf9, 0x4bbf, {0x8e, 0xc3, 0xfd, 0x60, 0x22, 0x6c, 0x44, 0xbe}};
	uintn_t reset = 0;
	check(efi_protocol_first(a, &reset_guid, &reset) == EFI_SUCCESS && reset,
	      "Runtime publishes the ResetNotification protocol");
	efi_reset_notification_state *reset_state =
	    efi_provider_state(a, EFI_PROVIDER_RESET_NOTIFICATION);
	uint64_t reset_args[] = {reset_state ? reset_state->backing : 0, 0};
	check(reset_state && efi_provider_invoke(a, EFI_PROVIDER_RESET_NOTIFICATION,
						 EFI_RESET_NOTIFICATION_REGISTER,
						 reset_args) == EFI_INVALID_PARAMETER,
	      "ResetNotification rejects a null callback");
	check(efi_provider_invoke(a, EFI_PROVIDER_RESET_NOTIFICATION,
				  EFI_RESET_NOTIFICATION_UNREGISTER,
				  reset_args) == EFI_INVALID_PARAMETER,
	      "ResetNotification rejects a null unregister");
	uintn_t unknown_callback=0;
	check(efi_domain_allocate_owned(a,efi_bs_data,1,VM_READ|VM_EXEC,
					&unknown_callback)==EFI_SUCCESS,
			      "allocate an unknown reset callback address");
	if(unknown_callback){
		reset_args[1]=unknown_callback;
		check(efi_provider_invoke(a,EFI_PROVIDER_RESET_NOTIFICATION,
					  EFI_RESET_NOTIFICATION_UNREGISTER,
					  reset_args)==EFI_INVALID_PARAMETER,
				      "ResetNotification rejects an unregistered callback");
		(void)efi_domain_free_owned(a,unknown_callback,1);
	}
	uintn_t timestamp=0;
	uintn_t properties_page=0;
	check(efi_protocol_first(a,&timestamp_guid,&timestamp)==EFI_SUCCESS&&timestamp,
		"calibrated Runtime publishes the EFI Timestamp protocol");
	check(!efi_domain_allocate_owned(a,efi_bs_data,1,VM_READ|VM_WRITE,&properties_page),
		"allocate EFI Timestamp properties buffer");
	if(properties_page){
		efi_timestamp_properties properties={0};
		uint64_t empty[]={0},args[]={properties_page};
		uintn_t sample=0;
		check(efi_provider_invoke_result(a,EFI_PROVIDER_TIMESTAMP,EFI_TIMESTAMP_GET,empty,&sample)==EFI_SUCCESS,
			"Timestamp GetTimestamp returns a scalar counter");
		check(efi_provider_invoke(a,EFI_PROVIDER_TIMESTAMP,EFI_TIMESTAMP_GET_PROPERTIES,args)==EFI_SUCCESS&&
			!mm_copy_from_user(a->mm,&properties,properties_page,sizeof(properties))&&
			properties.frequency&&properties.end_value==((UINT64_C(1)<<56)-1),
			"Timestamp GetProperties reports the calibrated counter contract");
		args[0]=0;
		check(efi_provider_invoke(a,EFI_PROVIDER_TIMESTAMP,EFI_TIMESTAMP_GET_PROPERTIES,args)==EFI_INVALID_PARAMETER,
			"Timestamp GetProperties rejects a null pointer");
		(void)efi_domain_free_owned(a,properties_page,1);
	}
	if(!check(efi_protocol_first(a,&metronome_guid,&first)==EFI_SUCCESS&&efi_protocol_first(b,&metronome_guid,&second)==EFI_SUCCESS&&first!=second,
		"actual Metronome protocols use distinct Runtime backing"))goto done;
	uint64_t args[]={first,0};
	check(efi_provider_invoke(a,EFI_PROVIDER_METRONOME,METRONOME_WAIT_FOR_TICK,args)==EFI_SUCCESS,
		"zero tick call preserves the standard two-argument method ABI");
	check(efi_provider_invoke(b,EFI_PROVIDER_METRONOME,METRONOME_WAIT_FOR_TICK,args)==EFI_INVALID_PARAMETER,
		"cached This cannot identify another Runtime's clock protocol");
	check(efi_service_stall(a,task_current(),0)==EFI_SUCCESS&&efi_service_stall(a,task_current(),UINT64_MAX)==EFI_INVALID_PARAMETER,
		"actual Stall accepts zero and rejects unrepresentable delays");
done:
	cleanup(b);
	cleanup(a);
}

static bool pending_unlocked(efi_domain*domain){
	bool pending=false;
	mutex_lock_uninterruptible(&domain->provider_lock);
	for(list*l=list_first(domain->providers);l;l=list_next(l)){
		container_val(instance,l,efi_provider_instance,node);
		if(instance->ops->type!=EFI_PROVIDER_METRONOME||!instance->calls)continue;
		if(!mutex_trylock(&instance->call_lock)){
			pending=true;
			mutex_unlock(&instance->call_lock);
		}
	}
	mutex_unlock(&domain->provider_lock);
	return pending;
}

static void native(bool hold){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!check(domain&&!efi_execution_tables_create(domain),"prepare a real timing Runtime"))goto done;
	log_debug("EFI Metronome native execution: %s",domain->execution==EFI_EXECUTION_EL1?"el1":"el0");
	char*argv[]={hold?"/efi/metronome-hold.efi":"/efi/metronome-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-metronome",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(!check(child!=NULL,"load the native metronome/Stall caller"))goto done;
	task*pin=task_get(child);
	if(task_start(child)){
		check(false,"start native metronome caller");
		user_task_discard(child);
		task_put(pin);
		goto done;
	}
	if(hold){
		bool pending=false;
		{
			selftest_wait _do_wait=selftest_wait_begin("loop exit: if(efi_protocol_first(domain,&control_guid,&address)==EFI_SUCCESS&& | if(!pending)task_msleep(1);",__FILE__,__LINE__);
			do{
				uintn_t address=0;
				metronome_control control={0};
				if(efi_protocol_first(domain,&control_guid,&address)==EFI_SUCCESS&&
					!mm_copy_from_user(domain->mm,&control,address,sizeof(control))&&control.phase&&pending_unlocked(domain))pending=true;
				if(!pending)task_msleep(1);
			}while(((!pending) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		check(pending,"a multi-day tick wait really suspends with the provider mutex released");
		uintn_t interface=0;
		(void)efi_protocol_first(domain,&metronome_guid,&interface);
		uint64_t args[]={interface,0};
		check(efi_provider_invoke(domain,EFI_PROVIDER_METRONOME,METRONOME_WAIT_FOR_TICK,args)==EFI_SUCCESS,
			"another caller can use the protocol while a long wait is suspended");
		(void)efi_domain_terminate(domain);
	}
	int code=-1,result=task_join(child,&code);
	if(hold)check(!result&&code!=0,"cancelling a real long wait terminates its Runtime promptly");
	else check(!result&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,"actual calibrated tick/Stall methods, patching and arithmetic pass");
	task_put(pin);
done:
	cleanup(domain);
}

static int metronome_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/metronome-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	arithmetic();
	metadata();
	native(false);
	native(true);
	log_info("EFI Metronome self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_metronome,"efi-metronome","PI Metronome, calibrated Stall and cancellable long waits",metronome_selftest,SELFTEST_ALLOW_ENODEV);

static int reset_action_selftest(void)
{
	efi_domain *domain = efi_domain_create(10, EFI_EXECUTION_AUTO);
	if (!domain)
		return ENOMEM;
	if (efi_execution_tables_create(domain)) {
		efi_domain_unref(domain);
		return EIO;
	}
	char *argv[] = {"/efi/reset-action.efi", NULL};
	task *child = user_task_create_format_args("efi-reset-action", argv[0], argv, NULL,
						   "efi-arm64", efi_domain_ref(domain), release);
	if (!child) {
		cleanup(domain);
		return ENODEV;
	}
	if (task_start(child)) {
		user_task_discard(child);
		cleanup(domain);
		return EIO;
	}
	int code = -1;
	int result = task_join(child, &code);
	cleanup(domain);
	return result ?: EIO;
}

REGISTER_DRIVER_SELFTEST(efi_reset_action, "efi-reset-action",
			 "EFI reset notification and shutdown", reset_action_selftest,
			 SELFTEST_EXPLICIT);

static int reset_denied_selftest(void)
{
	efi_domain *domain = efi_domain_create(10, EFI_EXECUTION_AUTO);
	if (!domain)
		return ENOMEM;
	if (efi_execution_tables_create(domain)) {
		efi_domain_unref(domain);
		return EIO;
	}
	char *argv[] = {"/efi/reset-action.efi", NULL};
	task *child = user_task_create_format_args("efi-reset-denied", argv[0], argv, NULL,
						   "efi-arm64", efi_domain_ref(domain), release);
	if (!child) {
		cleanup(domain);
		return ENODEV;
	}
	child->uid = child->euid = 1000;
	child->cap_effective = child->cap_permitted = child->cap_inheritable = child->cap_bounding =
	    0;
	if (task_start(child)) {
		user_task_discard(child);
		cleanup(domain);
		return EIO;
	}
	int code = 0;
	int result = task_join(child, &code);
	cleanup(domain);
	return !result && code ? 0 : EIO;
}

REGISTER_DRIVER_SELFTEST(efi_reset_denied, "efi-reset-denied", "unprivileged EFI reset is denied",
			 reset_denied_selftest, SELFTEST_EXPLICIT);

static int reset_unknown_selftest(void)
{
	efi_domain *domain = efi_domain_create(10, EFI_EXECUTION_EL0);

	if (!domain)
		return ENOMEM;
	if (efi_execution_tables_create(domain)) {
		efi_domain_unref(domain);
		return EIO;
	}
	efi_reset_notification_state*state =
	    efi_provider_state(domain, EFI_PROVIDER_RESET_NOTIFICATION);
	uintn_t callback = 0;
	bool allocated=efi_domain_allocate_owned(
		domain,efi_bs_data,1,VM_READ|VM_EXEC,&callback)==EFI_SUCCESS;
	uint64_t args[] = {state ? state->backing : 0, callback};
	efi_status result = allocated && state ?
		efi_provider_invoke(domain, EFI_PROVIDER_RESET_NOTIFICATION,
					     EFI_RESET_NOTIFICATION_UNREGISTER, args) :
		EFI_OUT_OF_RESOURCES;
	if (callback)
		(void)efi_domain_free_owned(domain, callback, 1);
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
	return result == EFI_INVALID_PARAMETER ? 0 : EIO;
}

REGISTER_DRIVER_SELFTEST(efi_reset_unknown, "efi-reset-unknown",
			 "EFI reset notification reports unknown callbacks", reset_unknown_selftest,
			 SELFTEST_DEFAULT);
