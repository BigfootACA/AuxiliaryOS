/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-retained-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<kernel/firmware/efi-variable.h>
#include"../../uefi/retained/retained-private.h"
#include"../../uefi/lib/time-conversion.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static unsigned passed,failed;

static bool check(bool condition,const char*description){
	if(condition)passed++;
	else failed++,log_error("FAIL: %s",description);
	return condition;
}

typedef struct retained_monotonic_worker{
	efi_retained_runtime*runtime;
	uint32_t values[64];
}retained_monotonic_worker;

static int increment_monotonic(void*argument){
	retained_monotonic_worker*worker=argument;
	for(size_t i=0;i<ARRAY_SIZE(worker->values);i++){
		efi_status status=efi_retained_invoke(worker->runtime,EFI_RETAINED_HIGH_MONOTONIC,(uintn_t)&worker->values[i],0,0,0,0);
		if(status!=EFI_SUCCESS)return EIO;
	}
	return 0;
}

static bool test_monotonic(efi_retained_runtime*runtime){
	retained_monotonic_worker*workers=calloc(4,sizeof(*workers));
	if(!check(workers!=NULL,"allocate concurrent firmware callers"))return true;
	task*tasks[4]={0};
	for(unsigned i=0;i<ARRAY_SIZE(tasks);i++){
		workers[i].runtime=runtime;
		tasks[i]=task_create_kernel_ex("retained-monotonic",increment_monotonic,workers+i,TASK_PRIORITY_DEFAULT,false);
		if(!check(tasks[i]&&!task_start(tasks[i]),"start a real thread calling the copied runtime code")){
			if(tasks[i])task_free(tasks[i]);
			tasks[i]=NULL;
		}
	}
	bool seen[4*64+1]={0};
	unsigned count=0;
	bool joined=true;
	for(unsigned i=0;i<ARRAY_SIZE(tasks);i++)if(tasks[i]){
		int exit=0,r;
		do{
			r=task_join(tasks[i],&exit);
		}while(r==EINTR);
		check(!r&&!exit,"join firmware callers without an old-kernel service callback");
		if(r)joined=false;
		for(unsigned j=0;j<ARRAY_SIZE(workers[i].values);j++){
			uint32_t value=workers[i].values[j];
			if(value&&value<ARRAY_SIZE(seen)&&!seen[value])seen[value]=true,count++;
		}
	}
	check(count==4*64&&runtime->state->high_monotonic==4*64,"concurrent copied-code callers get unique consecutive counter values");
	/* An unexpected join refusal must never release arguments still in use. */
	if(joined)free(workers);
	return joined;
}

static void test_counter_midpoint(void){
	check(efi_clock_counter_midpoint(100,104)==102,"RTC sampling uses the midpoint of an ordinary counter interval");
	check(efi_clock_counter_midpoint(EFI_ARM64_COUNTER_MASK-1,2)==0,"a counter wrap during RTC sampling retains the correct midpoint");
	check(
		efi_clock_counter_midpoint(EFI_ARM64_COUNTER_MASK-4,EFI_ARM64_COUNTER_MASK-2)==EFI_ARM64_COUNTER_MASK-3,
		"sampling near the wrap preserves the full low56-bit counter value"
	);
}

static int64_t time_after_ns(const efi_time*value,const timespec*base){
	timespec actual;
	if(!efi_time_to_timespec(value,&actual))return INT64_MIN;
	return (actual.tv_sec-base->tv_sec)*INT64_C(1000000000)+(actual.tv_nsec-base->tv_nsec);
}

static void wait_counter(const efi_retained_runtime*runtime,uint64_t ticks){
	uint64_t start,now;
	if(!efi_clock_counter_read(runtime->state->clock.counter_source,&start))return;
	do{
		if(!efi_clock_counter_read(runtime->state->clock.counter_source,&now))return;
	}while(((now-start)&EFI_ARM64_COUNTER_MASK)<ticks);
}

/* An OS sets the clock after ExitBootServices and reads it back later in the
 * same boot, before or after SetVirtualAddressMap. */
static void test_set_time(efi_retained_runtime*runtime){
	efi_retained_clock saved=runtime->state->clock;
	const int64_t second=INT64_C(1000000000);
	efi_time target={
		.year=2031,.month=5,.day=6,.hour=7,.minute=8,.second=9,.nanosecond=250000000,
		.timezone=-480,.daylight=EFI_TIME_ADJUST_DAYLIGHT,
	},value={0};
	timespec expected;
	efi_time_capabilities caps={0};
	int64_t first=INT64_MIN,later=INT64_MIN;
	if(!check(efi_time_to_timespec(&target,&expected),"convert the SetTime fixture"))return;
	check(
		efi_retained_invoke(runtime,EFI_RETAINED_SET_TIME,(uintn_t)&target,0,0,0,0)==EFI_SUCCESS,
		"SetTime after ExitBootServices accepts a valid time"
	);
	if(efi_retained_invoke(runtime,EFI_RETAINED_GET_TIME,(uintn_t)&value,(uintn_t)&caps,0,0,0)==EFI_SUCCESS)
		first=time_after_ns(&value,&expected);
	check(
		first>=0&&first<second&&value.timezone==target.timezone&&value.daylight==target.daylight&&caps.resolution==1,
		"GetTime after a runtime SetTime returns the set time and its timezone"
	);
	wait_counter(runtime,runtime->state->clock.frequency/50);
	if(efi_retained_invoke(runtime,EFI_RETAINED_GET_TIME,(uintn_t)&value,0,0,0,0)==EFI_SUCCESS)
		later=time_after_ns(&value,&expected);
	check(first!=INT64_MIN&&later>first&&later<5*second,"the runtime-set time keeps advancing with the counter");
	efi_time invalid=target;
	invalid.month=13;
	check(
		efi_retained_invoke(runtime,EFI_RETAINED_SET_TIME,(uintn_t)&invalid,0,0,0,0)==EFI_INVALID_PARAMETER&&
		efi_retained_invoke(runtime,EFI_RETAINED_SET_TIME,0,0,0,0,0)==EFI_INVALID_PARAMETER,
		"SetTime rejects an invalid or missing time"
	);
	later=INT64_MIN;
	if(efi_retained_invoke(runtime,EFI_RETAINED_GET_TIME,(uintn_t)&value,0,0,0,0)==EFI_SUCCESS)
		later=time_after_ns(&value,&expected);
	check(later>=first&&later<5*second,"a rejected SetTime keeps the runtime clock");
	/* No RTC time at ExitBootServices: the OS may still provide one. */
	runtime->state->clock.valid=false;
	runtime->state->clock.status=EFI_DEVICE_ERROR;
	check(
		efi_retained_invoke(runtime,EFI_RETAINED_GET_TIME,(uintn_t)&value,0,0,0,0)==EFI_DEVICE_ERROR,
		"an unset runtime clock reports its RTC error"
	);
	first=INT64_MIN;
	if(efi_retained_invoke(runtime,EFI_RETAINED_SET_TIME,(uintn_t)&target,0,0,0,0)==EFI_SUCCESS&&
		efi_retained_invoke(runtime,EFI_RETAINED_GET_TIME,(uintn_t)&value,0,0,0,0)==EFI_SUCCESS)
		first=time_after_ns(&value,&expected);
	check(first>=0&&first<second,"SetTime starts a runtime clock that had no RTC time");
	runtime->state->clock=saved;
}

static int retained_selftest(void){
	passed=failed=0;
	test_counter_midpoint();
	efi_domain*domain=efi_domain_create(5,EFI_EXECUTION_EL0);
	efi_retained_runtime*runtime=efi_retained_create();
	if(!check(domain&&runtime,"load a separately linked runtime image into owned executable memory"))goto done;
	efi_guid guid={.data1=UINT32_C(0x7abe5310)};
	const char16 runtime_name[]=L"runtime",boot_name[]=L"boot";
	uint32_t value=UINT32_C(0x713a9825),attributes=EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS;
	check(efi_variable_set(domain,runtime_name,&guid,attributes,sizeof(value),&value)==EFI_SUCCESS,"create a real Runtime-accessible variable");
	check(efi_variable_set(domain,boot_name,&guid,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(value),&value)==EFI_SUCCESS,"create a Boot-only variable");
	check(
		efi_retained_refresh(runtime,domain,(efi_clock_counter)UINT_MAX)==EFI_INVALID_PARAMETER&&!runtime->state->variable_bytes,
		"an invalid counter source leaves the prepared variable snapshot intact"
	);
	check(efi_retained_refresh(runtime,domain,EFI_CLOCK_VIRTUAL_COUNTER)==EFI_SUCCESS,"snapshot actual variables and RTC into independent state");
	check(runtime->state->clock.counter_mask==EFI_ARM64_COUNTER_MASK,"RTC snapshots use the architectural minimum counter wrap domain");
	uint32_t counter=0;
	check(efi_retained_invoke(runtime,EFI_RETAINED_HIGH_MONOTONIC,(uintn_t)&counter,0,0,0,0)==EFI_UNSUPPORTED,"prepared runtime does not replace live services");
	runtime->state->phase=EFI_RETAINED_EXITING;
	check(
		efi_retained_invoke(runtime,EFI_RETAINED_HIGH_MONOTONIC,(uintn_t)&counter,0,0,0,0)==EFI_UNSUPPORTED,
		"services remain unavailable throughout the EXITING phase"
	);
	check(
		efi_retained_invoke(runtime,EFI_RETAINED_RESET_SYSTEM,RESET_COLD,0,0,0,0)==EFI_UNSUPPORTED,
		"ResetSystem cannot escape from a pre-Runtime phase"
	);
	runtime->state->phase=EFI_RETAINED_PHYSICAL;
	check(efi_variable_set(domain,runtime_name,&guid,attributes,0,NULL)==EFI_SUCCESS,"remove the original variable after taking its snapshot");
	uintn_t size=0;
	uint32_t read_attributes=0,read_value=0;
	check(
		efi_retained_invoke(runtime,EFI_RETAINED_GET_VARIABLE,(uintn_t)runtime_name,(uintn_t)&guid,(uintn_t)&read_attributes,(uintn_t)&size,0)
		==EFI_BUFFER_TOO_SMALL&&size==sizeof(value)&&read_attributes==attributes,
		"copied code reports the retained value's true size and attributes"
	);
	check(
		efi_retained_invoke(
			runtime,EFI_RETAINED_GET_VARIABLE,(uintn_t)runtime_name,(uintn_t)&guid,(uintn_t)&read_attributes,(uintn_t)&size,(uintn_t)&read_value
		)==EFI_SUCCESS&&read_value==value,
		"retained variable access no longer depends on the original domain storage"
	);
	check(
		efi_retained_invoke(runtime,EFI_RETAINED_GET_VARIABLE,(uintn_t)boot_name,(uintn_t)&guid,0,(uintn_t)&size,(uintn_t)&read_value)==EFI_NOT_FOUND,
		"Boot-only variables are absent after retirement"
	);
	char16 name[16]={0};
	size=sizeof(name);
	check(
		efi_retained_invoke(runtime,EFI_RETAINED_NEXT_VARIABLE,(uintn_t)&size,(uintn_t)name,(uintn_t)&guid,0,0)==EFI_SUCCESS&&
		!memcmp(name,runtime_name,sizeof(runtime_name)),"enumerate real retained Runtime variables"
	);
	check(
		efi_retained_invoke(runtime,EFI_RETAINED_SET_VARIABLE,(uintn_t)runtime_name,(uintn_t)&guid,attributes,0,0)==EFI_WRITE_PROTECTED,
		"variable writes are protected"
	);
	efi_time time={0};
	efi_time_capabilities caps={0};
	check(
		efi_retained_invoke(runtime,EFI_RETAINED_GET_TIME,(uintn_t)&time,(uintn_t)&caps,0,0,0)==EFI_SUCCESS&&time.year>=1900&&caps.resolution==1,
		"copied code reads time from an actual RTC and counter snapshot"
	);
	test_set_time(runtime);
	efi_time saved=time;
	runtime->state->clock.counter_source=(efi_clock_counter)UINT_MAX;
	check(
		efi_retained_invoke(
			runtime,EFI_RETAINED_GET_TIME,(uintn_t)&time,0,0,0,0
		)==EFI_DEVICE_ERROR&&!memcmp(&time,&saved,sizeof(time)),
		"an invalid retained counter source reports an error without partial time output"
	);
	runtime->state->clock.counter_source=EFI_CLOCK_VIRTUAL_COUNTER;
	check(efi_retained_invoke(runtime,EFI_RETAINED_SET_VIRTUAL_MAP,0,0,0,0,0)==EFI_INVALID_PARAMETER,"invalid virtual maps do not advance runtime state");
	check(
		efi_retained_invoke(runtime,EFI_RETAINED_UPDATE_CAPSULE,0,0,0,0,0)==EFI_UNSUPPORTED,
		"an absent capsule backend is reported as unsupported"
	);
	check(
		efi_retained_invoke(runtime,EFI_RETAINED_RESET_SYSTEM,RESET_SHUTDOWN,0,0,0,0)==EFI_UNSUPPORTED,
		"an absent reset conduit cannot spin as if reset were implemented"
	);
	check(
		efi_retained_invoke(runtime,EFI_RETAINED_RESET_SYSTEM,RESET_PLATFORM_SPECIFIC,0,0,0,0)==EFI_UNSUPPORTED,
		"a valid but unimplemented platform reset type is unsupported"
	);
	check(
		efi_retained_invoke(runtime,EFI_RETAINED_RESET_SYSTEM,4,0,0,0,0)==EFI_INVALID_PARAMETER,
		"an out-of-range reset type is rejected as invalid"
	);
	if(!test_monotonic(runtime))runtime=NULL;
	if(runtime){
		runtime->state->phase=EFI_RETAINED_VIRTUAL;
		check(
			efi_retained_invoke(runtime,EFI_RETAINED_SET_VIRTUAL_MAP,0,0,0,0,0)==EFI_UNSUPPORTED,
			"virtual Runtime state rejects another address-map transition"
		);
		void*pointer=(void*)(uintn_t)runtime->state->code;
		check(
			efi_retained_invoke(runtime,EFI_RETAINED_CONVERT_POINTER,0,(uintn_t)&pointer,0,0,0)==EFI_NOT_FOUND,
			"post-transition pointer conversion is rejected"
		);
		check(
			efi_retained_invoke(runtime,EFI_RETAINED_GET_TIME,(uintn_t)&time,0,0,0,0)==EFI_SUCCESS,
			"post-transition reads keep using the retained clock snapshot"
		);
		test_set_time(runtime);
	}
done:
	efi_retained_destroy(runtime);
	if(domain){
		efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	log_info("EFI retained runtime self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_retained,"efi-retained","independent retained Runtime Services",retained_selftest,SELFTEST_DEFAULT);
