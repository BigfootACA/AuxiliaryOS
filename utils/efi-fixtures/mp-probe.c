/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/mp_services.h>

#ifndef EFI_MP_EXPECTED_CPUS
#error EFI_MP_EXPECTED_CPUS must name the boot CPU count
#endif

#define EFI_MP_MAX_CPUS 64
#define EFI_MP_READY_TO_BOOT_GUID {0x7ce88fb3,0x4bd7,0x4679,{0x87,0xa8,0xa8,0xd8,0xde,0xe5,0x0d,0x2b}}

typedef struct mp_probe_state{
	efi_mp_services_protocol*protocol;
	efi_system_table*system;
	volatile uint32_t arrivals;
	volatile uint32_t active;
	volatile uint32_t max_active;
	volatile uint32_t errors;
	volatile uint32_t slow_started;
	volatile uint32_t delay;
	volatile uint32_t slow;
	volatile uint8_t seen[EFI_MP_MAX_CPUS];
	uintn_t count;
	uintn_t bsp;
}mp_probe_state;

static const efi_guid mp_guid=EFI_MP_SERVICES_PROTOCOL_GUID;
static mp_probe_state state;

static_assert(EFI_MP_EXPECTED_CPUS>0,"MP fixture needs at least the BSP");
static_assert(EFI_MP_EXPECTED_CPUS<=EFI_MP_MAX_CPUS,"MP fixture CPU table is too small");

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t i=0;i<size;i++)out[i]=in[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t i=0;i<size;i++)out[i]=(uint8_t)value;
	return destination;
}

static void print(const char16*text){
	(void)state.system->con_stdout->output_string(state.system->con_stdout,(char16*)text);
}

static void print_hex(uint64_t value){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[19]={L'0',L'x'};
	for(unsigned i=0;i<16;i++)text[i+2]=digits[(value>>((15-i)*4))&15];
	print(text);
}

static bool check(bool success,const char16*message,efi_status status){
	if(success)return true;
	print(L"EFI MP Services probe failed: ");
	print(message);
	print(L" (status ");
	print_hex((uint32_t)status);
	print(L")\r\n");
	return false;
}

static void update_max(uint32_t value){
	uint32_t old=__atomic_load_n(&state.max_active,__ATOMIC_ACQUIRE);
	while(value>old&&!__atomic_compare_exchange_n(&state.max_active,&old,value,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE));
}

static void efiapi ap_work(void*argument){
	mp_probe_state*probe=argument;
	uintn_t number=(uintn_t)-1;
	efi_status status=probe->protocol->who_am_i(probe->protocol,&number);
	if(status!=EFI_SUCCESS||number>=probe->count||number==probe->bsp)
		(void)__atomic_add_fetch(&probe->errors,1,__ATOMIC_ACQ_REL);
	else (void)__atomic_store_n(&probe->seen[number],1,__ATOMIC_RELEASE);
	uintn_t processors=0,enabled=0;
	if(probe->protocol->get_number_of_processors(probe->protocol,&processors,&enabled)!=EFI_DEVICE_ERROR)
		(void)__atomic_add_fetch(&probe->errors,1,__ATOMIC_ACQ_REL);
	efi_processor_information information;
	if(probe->protocol->get_processor_info(probe->protocol,number,&information)!=EFI_DEVICE_ERROR)
		(void)__atomic_add_fetch(&probe->errors,1,__ATOMIC_ACQ_REL);
	if(probe->protocol->switch_bsp(probe->protocol,number,false)!=EFI_DEVICE_ERROR)
		(void)__atomic_add_fetch(&probe->errors,1,__ATOMIC_ACQ_REL);
	uint32_t activity=__atomic_add_fetch(&probe->active,1,__ATOMIC_ACQ_REL);
	update_max(activity);
	if(__atomic_load_n(&probe->slow,__ATOMIC_ACQUIRE)){
		(void)__atomic_store_n(&probe->slow_started,1,__ATOMIC_RELEASE);
		for(uint32_t i=0;i<UINT32_MAX;i++)__asm__ volatile("yield":::"memory");
	}
	for(volatile uint32_t i=0;i<probe->delay;i++)__asm__ volatile("yield":::"memory");
	(void)__atomic_sub_fetch(&probe->active,1,__ATOMIC_ACQ_REL);
	(void)__atomic_add_fetch(&probe->arrivals,1,__ATOMIC_ACQ_REL);
}

#ifndef EFI_MP_READY_ONLY
static void reset_activity(uint32_t slow,uint32_t delay){
	__atomic_store_n(&state.arrivals,0,__ATOMIC_RELEASE);
	__atomic_store_n(&state.active,0,__ATOMIC_RELEASE);
	__atomic_store_n(&state.max_active,0,__ATOMIC_RELEASE);
	__atomic_store_n(&state.errors,0,__ATOMIC_RELEASE);
	__atomic_store_n(&state.slow_started,0,__ATOMIC_RELEASE);
	__atomic_store_n(&state.slow,slow,__ATOMIC_RELEASE);
	__atomic_store_n(&state.delay,delay,__ATOMIC_RELEASE);
	(void)memset((void*)state.seen,0,sizeof(state.seen));
}

static bool failed_list_valid(uintn_t*list,uintn_t expected){
	if(expected&&!list)return false;
	if(!expected)return !list;
	uintn_t count=0;
	for(;list[count]!=END_OF_CPU_LIST;count++){
		if(count>=state.count||list[count]>=state.count)return false;
	}
	return count==expected;
}

#endif
#ifdef EFI_MP_READY_ONLY
static bool ready_to_boot_probe(efi_boot_services*boot){
	efi_event event=NULL;
	efi_status status=boot->create_event(0,TPL_APPLICATION,NULL,NULL,&event);
	if(status==EFI_SUCCESS){
		status=state.protocol->startup_all_aps(state.protocol,ap_work,false,event,0,&state,NULL);
		if(status==EFI_UNSUPPORTED)
			status=state.protocol->startup_this_ap(state.protocol,ap_work,1,event,0,&state,NULL);
		(void)boot->close_event(event);
	}
	if(!check(status==EFI_UNSUPPORTED,L"non-blocking Startup calls after ReadyToBoot",status))return false;
	print(L"EFI MP Services ReadyToBoot restriction passed\r\n");
	return true;
}
#endif

efi_status efi_entry(efi_handle image,efi_system_table*system){
	(void)image;
	state.system=system;
	if(!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	efi_status status=system->boot_services->locate_proto(&mp_guid,NULL,(void**)&state.protocol);
	if(status!=EFI_SUCCESS||!state.protocol)return status==EFI_SUCCESS?EFI_NOT_FOUND:status;
#ifdef EFI_MP_READY_ONLY
	return ready_to_boot_probe(system->boot_services)?EFI_SUCCESS:EFI_COMPROMISED_DATA;
#else
	efi_boot_services*boot=system->boot_services;
	uintn_t processors=0,enabled=0;
	if(!check(
		state.protocol->get_number_of_processors(state.protocol,&processors,&enabled)==EFI_SUCCESS&&
		processors==EFI_MP_EXPECTED_CPUS&&enabled==processors,
		L"GetNumberOfProcessors reports the boot CPU count",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	state.count=processors;
	uintn_t bsp=(uintn_t)-1;
	if(!check(
		state.protocol->who_am_i(state.protocol,&bsp)==EFI_SUCCESS&&bsp<processors,
		L"WhoAmI identifies the BSP",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	state.bsp=bsp;
	efi_processor_information information;
	if(!check(
		state.protocol->get_processor_info(state.protocol,bsp,&information)==EFI_SUCCESS&&
		(information.status_flag&PROCESSOR_AS_BSP_BIT)&&
		(information.status_flag&PROCESSOR_ENABLED_BIT)&&
		(information.status_flag&PROCESSOR_HEALTH_STATUS_BIT),
		L"GetProcessorInfo describes the BSP state",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	efi_processor_information extended;
	if(!check(
		state.protocol->get_processor_info(state.protocol,bsp|CPU_V2_EXTENDED_TOPOLOGY,&extended)==EFI_SUCCESS&&
		extended.processor_id==information.processor_id&&extended.status_flag==information.status_flag,
		L"GetProcessorInfo accepts the extended topology flag",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	if(!check(
		state.protocol->get_number_of_processors(state.protocol,NULL,&enabled)==EFI_INVALID_PARAMETER&&
		state.protocol->get_number_of_processors(state.protocol,&processors,NULL)==EFI_INVALID_PARAMETER&&
		state.protocol->get_processor_info(state.protocol,state.count,&information)==EFI_NOT_FOUND&&
		state.protocol->get_processor_info(state.protocol,bsp,NULL)==EFI_INVALID_PARAMETER&&
		state.protocol->who_am_i(state.protocol,NULL)==EFI_INVALID_PARAMETER&&
		state.protocol->enable_disable_ap(state.protocol,bsp,false,NULL)==EFI_INVALID_PARAMETER&&
		state.protocol->enable_disable_ap(state.protocol,state.count,true,NULL)==EFI_NOT_FOUND&&
		state.protocol->switch_bsp(state.protocol,bsp,false)==EFI_UNSUPPORTED,
		L"invalid parameters and SwitchBSP statuses are stable",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	if(state.count==1){
		uintn_t*failed=NULL;
		if(!check(
			state.protocol->startup_all_aps(state.protocol,ap_work,false,NULL,0,&state,&failed)==EFI_NOT_STARTED&&
			!failed,
			L"StartupAllAPs reports a one-processor platform",EFI_COMPROMISED_DATA
		))return EFI_COMPROMISED_DATA;
		if(!check(
			state.protocol->startup_this_ap(state.protocol,ap_work,bsp,NULL,0,&state,NULL)==EFI_INVALID_PARAMETER&&
			state.protocol->startup_this_ap(state.protocol,ap_work,state.count,NULL,0,&state,NULL)==EFI_NOT_FOUND,
			L"StartupThisAP rejects the BSP and out-of-range processors",EFI_COMPROMISED_DATA
		))return EFI_COMPROMISED_DATA;
		print(L"EFI MP Services probe passed: 1 processor\r\n");
		return EFI_SUCCESS;
	}
	uintn_t target=bsp+1;
	if(target>=state.count)target=0;
	uint8_t finished=0;
	reset_activity(0,10000);
	if(!check(
		state.protocol->startup_this_ap(state.protocol,ap_work,target,NULL,0,&state,&finished)==EFI_SUCCESS&&
		finished&&state.arrivals==1&&state.seen[target]&&!state.errors,
		L"blocking StartupThisAP runs on the requested AP",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	if(!check(
		state.protocol->startup_this_ap(state.protocol,ap_work,bsp,NULL,0,&state,NULL)==EFI_INVALID_PARAMETER&&
		state.protocol->startup_this_ap(state.protocol,ap_work,state.count,NULL,0,&state,NULL)==EFI_NOT_FOUND&&
		state.protocol->startup_this_ap(state.protocol,NULL,state.count,NULL,0,&state,NULL)==EFI_INVALID_PARAMETER,
		L"StartupThisAP validates its processor and procedure",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	reset_activity(0,10000);
	uintn_t*failed=NULL;
	if(!check(
		state.protocol->startup_all_aps(state.protocol,ap_work,false,NULL,0,&state,&failed)==EFI_SUCCESS&&
		state.arrivals==state.count-1&&!state.errors&&failed_list_valid(failed,0),
		L"blocking StartupAllAPs runs every enabled AP",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	if(failed)(void)boot->free_pool(failed);
	reset_activity(0,20000);
	failed=NULL;
	if(!check(
		state.protocol->startup_all_aps(state.protocol,ap_work,true,NULL,0,&state,&failed)==EFI_SUCCESS&&
		state.arrivals==state.count-1&&state.max_active==1&&!state.errors&&failed_list_valid(failed,0),
		L"single-thread StartupAllAPs executes APs in sequence",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	if(failed)(void)boot->free_pool(failed);
	reset_activity(0,10000);
	efi_event event=NULL;
	failed=NULL;
	if(!check(
		boot->create_event(0,TPL_APPLICATION,NULL,NULL,&event)==EFI_SUCCESS&&
		state.protocol->startup_all_aps(state.protocol,ap_work,false,event,5000000,&state,&failed)==EFI_SUCCESS&&
		failed_list_valid(failed,0),
		L"non-blocking StartupAllAPs accepts an event",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	uintn_t index=0;
	if(!check(
		boot->wait_for_event(1,&event,&index)==EFI_SUCCESS&&index==0&&
		state.arrivals==state.count-1&&!state.errors&&failed_list_valid(failed,0),
		L"non-blocking StartupAllAPs signals after all APs finish",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	if(failed)(void)boot->free_pool(failed);
	(void)boot->close_event(event);
	reset_activity(0,10000);
	event=NULL;
	finished=1;
	if(!check(
		boot->create_event(0,TPL_APPLICATION,NULL,NULL,&event)==EFI_SUCCESS&&
		state.protocol->startup_this_ap(state.protocol,ap_work,target,event,5000000,&state,&finished)==EFI_SUCCESS&&
		!finished,
		L"non-blocking StartupThisAP clears Finished",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	if(!check(
		boot->wait_for_event(1,&event,&index)==EFI_SUCCESS&&finished&&state.arrivals==1&&state.seen[target],
		L"non-blocking StartupThisAP signals Finished",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	(void)boot->close_event(event);
	uintn_t disabled=target;
	uint32_t health=0;
	if(!check(
		state.protocol->enable_disable_ap(state.protocol,disabled,false,&health)==EFI_SUCCESS&&
		state.protocol->get_number_of_processors(state.protocol,&processors,&enabled)==EFI_SUCCESS&&
		enabled==state.count-1&&
		state.protocol->get_processor_info(state.protocol,disabled,&information)==EFI_SUCCESS&&
		!(information.status_flag&PROCESSOR_ENABLED_BIT)&&!(information.status_flag&PROCESSOR_HEALTH_STATUS_BIT),
		L"EnableDisableAP disables and reports an AP",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	reset_activity(0,10000);
	failed=NULL;
	if(!check(
		state.protocol->startup_all_aps(state.protocol,ap_work,false,NULL,0,&state,&failed)==EFI_SUCCESS&&
		state.arrivals==state.count-2&&!state.seen[disabled]&&!failed,
		L"disabled APs are excluded and not reported as failed",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	if(failed)(void)boot->free_pool(failed);
	health=PROCESSOR_HEALTH_STATUS_BIT;
	if(!check(
		state.protocol->enable_disable_ap(state.protocol,disabled,true,&health)==EFI_SUCCESS&&
		state.protocol->get_processor_info(state.protocol,disabled,&information)==EFI_SUCCESS&&
		(information.status_flag&PROCESSOR_ENABLED_BIT)&&(information.status_flag&PROCESSOR_HEALTH_STATUS_BIT),
		L"EnableDisableAP re-enables with health state",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	reset_activity(0,10000);
	failed=NULL;
	if(!check(
		state.protocol->startup_all_aps(state.protocol,ap_work,false,NULL,0,&state,&failed)==EFI_SUCCESS&&
		state.arrivals==state.count-1&&!state.errors,
		L"re-enabled AP participates in StartupAllAPs",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	if(failed)(void)boot->free_pool(failed);
	for(uintn_t i=0;i<state.count;i++)if(i!=bsp)
		(void)state.protocol->enable_disable_ap(state.protocol,i,false,NULL);
	failed=NULL;
	if(!check(
		state.protocol->startup_all_aps(state.protocol,ap_work,false,NULL,0,&state,&failed)==EFI_NOT_STARTED&&!failed,
		L"StartupAllAPs reports no enabled APs",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	for(uintn_t i=0;i<state.count;i++)if(i!=bsp)
		(void)state.protocol->enable_disable_ap(state.protocol,i,true,NULL);
	reset_activity(1,0);
	finished=1;
	status=state.protocol->startup_this_ap(state.protocol,ap_work,target,NULL,100000,&state,&finished);
	if(!check(
		status==EFI_TIMEOUT&&!finished&&state.slow_started,
		L"blocking StartupThisAP honors its timeout",status
	))return EFI_COMPROMISED_DATA;
	reset_activity(0,10000);
	finished=0;
	status=state.protocol->startup_this_ap(state.protocol,ap_work,target,NULL,0,&state,&finished);
	if(!check(status==EFI_SUCCESS,L"a timed-out AP worker restarts",status))return EFI_COMPROMISED_DATA;
	if(!check(finished,L"a restarted AP worker reports Finished",EFI_DEVICE_ERROR))return EFI_COMPROMISED_DATA;
	if(!check(state.arrivals==1&&state.seen[target],L"a restarted AP worker runs the procedure",EFI_DEVICE_ERROR))
		return EFI_COMPROMISED_DATA;
	reset_activity(1,0);
	failed=NULL;
	status=state.protocol->startup_all_aps(state.protocol,ap_work,false,NULL,100000,&state,&failed);
	if(!check(
		status==EFI_TIMEOUT&&state.slow_started&&failed_list_valid(failed,state.count-1),
		L"StartupAllAPs timeout reports every unfinished AP",status
	))return EFI_COMPROMISED_DATA;
	if(failed)(void)boot->free_pool(failed);
	reset_activity(0,10000);
	failed=NULL;
	if(!check(
		state.protocol->startup_all_aps(state.protocol,ap_work,false,NULL,0,&state,&failed)==EFI_SUCCESS&&
		state.arrivals==state.count-1&&failed_list_valid(failed,0),
		L"all AP workers recover after a StartupAllAPs timeout",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	if(failed)(void)boot->free_pool(failed);
	reset_activity(1,0);
	event=NULL;
	failed=NULL;
	if(!check(
		boot->create_event(0,TPL_APPLICATION,NULL,NULL,&event)==EFI_SUCCESS&&
		state.protocol->startup_all_aps(state.protocol,ap_work,false,event,100000,&state,&failed)==EFI_SUCCESS,
		L"non-blocking StartupAllAPs starts a timed request",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	if(!check(
		state.protocol->startup_this_ap(state.protocol,ap_work,target,NULL,0,&state,&finished)==EFI_NOT_READY,
		L"a busy AP rejects another startup request",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	if(!check(
		boot->wait_for_event(1,&event,&index)==EFI_SUCCESS&&state.slow_started&&
		failed_list_valid(failed,state.count-1),
		L"non-blocking timeout signals its event and failed list",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	if(failed)(void)boot->free_pool(failed);
	(void)boot->close_event(event);
	reset_activity(0,10000);
	failed=NULL;
	if(!check(
		state.protocol->startup_all_aps(state.protocol,ap_work,false,NULL,0,&state,&failed)==EFI_SUCCESS&&
		state.arrivals==state.count-1&&failed_list_valid(failed,0),
		L"AP workers recover after a non-blocking timeout",EFI_COMPROMISED_DATA
	))return EFI_COMPROMISED_DATA;
	if(failed)(void)boot->free_pool(failed);
	print(L"EFI MP Services probe passed: 4 processors\r\n");
	return EFI_SUCCESS;
#endif
}
