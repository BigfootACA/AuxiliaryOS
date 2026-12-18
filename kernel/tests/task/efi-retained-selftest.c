/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-retained-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<kernel/mm/page-range.h>
#include<kernel/mm/pinned-range.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/page.h>
#include<kernel/mm/mempolicy.h>
#include<kernel/firmware/efi-variable.h>
#include"../../uefi/retained/retained-private.h"
#include"../../uefi/lib/time-conversion.h"
#include"../../uefi/execution/handoff-results.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<mmu.h>

static unsigned passed,failed;

static bool check(bool condition,const char*description){
	if(condition)passed++;
	else failed++,log_error("FAIL: %s",description);
	return condition;
}

typedef struct retained_variable_gap{
	size_t page,donor;
	uint64_t physical_page,physical_donor;
	uintn_t kernel_page,kernel_donor;
	uint8_t*contents;
	bool active;
}retained_variable_gap;

static uintn_t variable_kernel_page(const efi_retained_runtime*runtime,size_t index){
#if defined(EFI_RETAINED_VARIABLE_BLOCK_COUNT)
	return runtime->variable_kernel_pages[index];
#else
	return runtime->state->variable_kernel_pages[index];
#endif
}

static void variable_kernel_page_set(efi_retained_runtime*runtime,size_t index,uintn_t address){
#if defined(EFI_RETAINED_VARIABLE_BLOCK_COUNT)
	runtime->variable_kernel_pages[index]=address;
#else
	runtime->state->variable_kernel_pages[index]=address;
#endif
}

static void variable_storage_copy(efi_retained_runtime*runtime,void*output,size_t offset,size_t bytes){
	uint8_t*destination=output;
	while(bytes){
		size_t index=offset/EFI_RETAINED_PAGE_SIZE;
		size_t page_offset=offset%EFI_RETAINED_PAGE_SIZE;
		size_t count=MIN(bytes,EFI_RETAINED_PAGE_SIZE-page_offset);
		memcpy(destination,(void*)(variable_kernel_page(runtime,index)+page_offset),count);
		destination+=count;
		offset+=count;
		bytes-=count;
	}
}

static bool variable_gap_set(
	efi_retained_runtime*runtime,const char16*name,const efi_guid*guid,retained_variable_gap*gap
){
	efi_retained_state*state=runtime->state;
	efi_retained_variable record;
	char16 record_name[EFI_RETAINED_NAME_CHARACTERS];
	size_t offset=0,data_offset=0,name_bytes=0;
	bool found=false;
	while(name_bytes<sizeof(record_name)&&name[name_bytes/sizeof(char16)])name_bytes+=sizeof(char16);
	if(name_bytes==sizeof(record_name))return false;
	name_bytes+=sizeof(char16);
	if(state->variable_bytes>EFI_RETAINED_VARIABLE_BYTES)return false;
	while(offset<state->variable_bytes){
		if(state->variable_bytes-offset<sizeof(record))return false;
		variable_storage_copy(runtime,&record,offset,sizeof(record));
		if(
			record.record_bytes<sizeof(record)||record.record_bytes>state->variable_bytes-offset||
			record.name_bytes<sizeof(char16)||record.name_bytes>sizeof(record_name)||
			record.data_bytes>EFI_RETAINED_VARIABLE_MAX
		)return false;
		variable_storage_copy(runtime,record_name,offset+sizeof(record),record.name_bytes);
		if(
			record.name_bytes==name_bytes&&
			!memcmp(&record.guid,guid,sizeof(*guid))&&!memcmp(record_name,name,record.name_bytes)
		){
			data_offset=offset+sizeof(record)+record.name_bytes;
			found=true;
			break;
		}
		offset+=record.record_bytes;
	}
	if(!found||!record.data_bytes||data_offset>EFI_RETAINED_VARIABLE_BYTES-record.data_bytes)return false;
	size_t boundary=(data_offset/EFI_RETAINED_PAGE_SIZE+1)*EFI_RETAINED_PAGE_SIZE;
	if(boundary>=data_offset+record.data_bytes)return false;
	size_t page=boundary/EFI_RETAINED_PAGE_SIZE,left=page-1;
	size_t first=offset/EFI_RETAINED_PAGE_SIZE;
	size_t last=(offset+record.record_bytes-1)/EFI_RETAINED_PAGE_SIZE;
	size_t donor;
	for(donor=0;donor<EFI_RETAINED_VARIABLE_PAGE_COUNT;donor++){
		if(donor==page||(donor>=first&&donor<=last))continue;
		if(state->variable_pages[left]+EFI_RETAINED_PAGE_SIZE!=state->variable_pages[donor])break;
	}
	if(donor==EFI_RETAINED_VARIABLE_PAGE_COUNT)return false;
	uintn_t kernel_page=variable_kernel_page(runtime,page);
	uintn_t kernel_donor=variable_kernel_page(runtime,donor);
	uint8_t*scratch=malloc(2*EFI_RETAINED_PAGE_SIZE);
	if(!scratch)return false;
	memcpy(scratch,(void*)kernel_page,EFI_RETAINED_PAGE_SIZE);
	memcpy(scratch+EFI_RETAINED_PAGE_SIZE,(void*)kernel_donor,EFI_RETAINED_PAGE_SIZE);
	memcpy((void*)kernel_page,(void*)kernel_donor,EFI_RETAINED_PAGE_SIZE);
	memcpy((void*)kernel_donor,scratch,EFI_RETAINED_PAGE_SIZE);
	gap->page=page;
	gap->donor=donor;
	gap->physical_page=state->variable_pages[page];
	gap->physical_donor=state->variable_pages[donor];
	gap->kernel_page=kernel_page;
	gap->kernel_donor=kernel_donor;
	gap->contents=scratch;
	state->variable_pages[page]=gap->physical_donor;
	state->variable_pages[donor]=gap->physical_page;
	variable_kernel_page_set(runtime,page,kernel_donor);
	variable_kernel_page_set(runtime,donor,kernel_page);
	gap->active=true;
	return state->variable_pages[left]+EFI_RETAINED_PAGE_SIZE!=state->variable_pages[page];
}

static void variable_gap_restore(efi_retained_runtime*runtime,retained_variable_gap*gap){
	if(!gap->active)return;
	efi_retained_state*state=runtime->state;
	state->variable_pages[gap->page]=gap->physical_page;
	state->variable_pages[gap->donor]=gap->physical_donor;
	variable_kernel_page_set(runtime,gap->page,gap->kernel_page);
	variable_kernel_page_set(runtime,gap->donor,gap->kernel_donor);
	memcpy((void*)gap->kernel_page,gap->contents,EFI_RETAINED_PAGE_SIZE);
	memcpy((void*)gap->kernel_donor,gap->contents+EFI_RETAINED_PAGE_SIZE,EFI_RETAINED_PAGE_SIZE);
	free(gap->contents);
	gap->contents=NULL;
	gap->active=false;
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

/*
 * The handoff results reach the next OS: the variable is created before the
 * Runtime snapshot, the results are written into the retained copy after the
 * device stops, and the retained GetVariable returns them.
 */
static void test_handoff_results(void){
	efi_domain*domain=efi_domain_create(5,EFI_EXECUTION_EL0);
	efi_retained_runtime*runtime=efi_retained_create();
	uint8_t data[EFI_HANDOFF_RESULTS_SIZE];
	uintn_t size=sizeof(data);
	uint32_t attributes=0;
	if(!check(domain&&runtime,"set up a Runtime for the handoff results"))goto done;
	check(efi_handoff_results_reserve(domain)==EFI_SUCCESS,"create the handoff results variable before the snapshot");
	check(efi_retained_refresh(runtime,domain,EFI_CLOCK_VIRTUAL_COUNTER)==EFI_SUCCESS,"snapshot it into the retained Runtime");
	device_handoff_report("gpu-zap",true,EINVAL);
	device_handoff_report("not-attempted",false,0);
	check(efi_handoff_results_publish(runtime)==EFI_SUCCESS,"write the results into the retained copy after the stops");
	runtime->state->phase=EFI_RETAINED_PHYSICAL;
	efi_status status=efi_retained_invoke(runtime,EFI_RETAINED_GET_VARIABLE,(uintn_t)efi_handoff_results_name,
		(uintn_t)&efi_handoff_results_guid,(uintn_t)&attributes,(uintn_t)&size,(uintn_t)data);
	check(status==EFI_SUCCESS&&size==sizeof(data)&&attributes==EFI_VARIABLE_ATTRIBUTE_BS_RT&&
		data[0]=='A'&&data[1]=='X'&&data[2]=='H'&&data[3]=='R'&&data[4]==2&&!data[5]&&data[6]==2&&!data[7],
		"the next OS reads the results variable with both entries");
	check(!strcmp((const char*)data+8,"gpu-zap")&&data[8+24]==1&&data[8+28]==EINVAL&&
		!strcmp((const char*)data+40,"not-attempted")&&!data[40+24],
		"each entry carries its name, whether it was attempted and its result");
done:
	device_handoff_results_clear();
	efi_retained_destroy(runtime);
	if(domain){
		efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
}

/* Leave a pattern where the next report keeps its name copy. */
static __attribute__((noinline)) void dirty_stack(void){
	volatile uint8_t junk[512];
	for(size_t i=0;i<sizeof(junk);i++)junk[i]=0xa5;
}

static __attribute__((noinline)) void report_after_dirty(const char*name,bool attempted,int rc){
	dirty_stack();
	device_handoff_report(name,attempted,rc);
}

/* Every byte the next OS reads is defined: names NUL padded, reserved bytes and unused entries zero. */
static void test_handoff_results_padding(void){
	uint8_t data[EFI_HANDOFF_RESULTS_SIZE];
	const unsigned reports=DEVICE_HANDOFF_RESULT_MAX+6U;
	char name[40];
	bool clean=true;
	device_handoff_results_clear();
	report_after_dirty("gpu-zap",true,EINVAL);
	memset(name,'x',sizeof(name)-1U),name[sizeof(name)-1U]=0;
	report_after_dirty(name,false,0);
	/* reports names in all: the table keeps 16, the rest are dropped and counted. */
	for(unsigned i=0;i<reports-2U;i++){
		char extra[8];
		snprintf(extra,sizeof(extra),"r%u",i);
		report_after_dirty(extra,false,(int)i);
	}
	memset(data,0xa5,sizeof(data));
	size_t count=efi_handoff_results_encode(data,sizeof(data));
	check(count==DEVICE_HANDOFF_RESULT_MAX&&data[4]==2&&data[6]==DEVICE_HANDOFF_RESULT_MAX,"reports past the limit are dropped");
	check(data[7]==reports-DEVICE_HANDOFF_RESULT_MAX&&device_handoff_results_dropped()==reports-DEVICE_HANDOFF_RESULT_MAX,
		"the header counts every dropped report");
	for(size_t i=0;i<DEVICE_HANDOFF_RESULT_MAX;i++){
		const uint8_t*entry=data+8U+i*EFI_HANDOFF_RESULTS_ENTRY;
		size_t len=strnlen((const char*)entry,DEVICE_HANDOFF_RESULT_NAME);
		if(len==DEVICE_HANDOFF_RESULT_NAME)clean=false;
		for(size_t b=len;b<DEVICE_HANDOFF_RESULT_NAME;b++)if(entry[b])clean=false;
		for(size_t b=26;b<28;b++)if(entry[b])clean=false;
	}
	check(clean,"every name is NUL padded and every reserved byte is zero");
	check(strnlen((const char*)data+40,DEVICE_HANDOFF_RESULT_NAME)==DEVICE_HANDOFF_RESULT_NAME-1U&&
		!memcmp(data+40,name,DEVICE_HANDOFF_RESULT_NAME-1U),"a long name is truncated to fit with its NUL");
	clean=data[40+25]==1;
	for(size_t i=0;i<DEVICE_HANDOFF_RESULT_MAX;i++)if(i!=1&&data[8U+i*EFI_HANDOFF_RESULTS_ENTRY+25])clean=false;
	check(clean,"only the truncated name is marked truncated");
	device_handoff_results_clear();
	report_after_dirty("gpu-zap",true,0);
	memset(data,0xa5,sizeof(data));
	efi_handoff_results_encode(data,sizeof(data));
	clean=data[6]==1&&!data[7]&&!data[8+25];
	for(size_t b=8U+EFI_HANDOFF_RESULTS_ENTRY;b<sizeof(data);b++)if(data[b])clean=false;
	check(clean,"unused entries are all zero");
	device_handoff_results_clear();
}

typedef struct retained_fragment_job{
	mm_struct*mm;
	uintn_t minimum,maximum,address,physical;
	uint64_t marker;
	efi_retained_runtime*runtime;
	volatile bool done;
	int result;
}retained_fragment_job;

static int retained_fragment_worker(void*argument){
	retained_fragment_job*job=argument;
	job->runtime=efi_retained_create_range(job->minimum,job->maximum);
	if(!job->runtime)job->result=ENOMEM;
	uint64_t value=0;
	if(!job->result&&
		(mm_copy_from_user(job->mm,&value,job->address,sizeof(value))||value!=job->marker))
		job->result=EIO;
	if(!job->result){
		uint8_t level=0;
		table_desc*pte=mmu_lookup_map_in(job->mm->root,job->address,&level);
		if(!pte||!pte->valid||level!=MMU_LAST_LEVEL||ADDR_FROM_PAGE(pte->page)==job->physical)
			job->result=EIO;
	}
	__atomic_store_n(&job->done,true,__ATOMIC_RELEASE);
	return job->result;
}

static bool retained_fragment_prepare(retained_fragment_job*job){
	size_t data_pages=round_up(sizeof(efi_retained_state)+PAGE_SIZE,PAGE_SIZE)/PAGE_SIZE;
	size_t pages=MIN((size_t)4096,mm_page_free_count()/8);
	pages=MAX(pages,data_pages*4);
	if(!check(data_pages&&pages>data_pages,"reserve bounded space to populate movable user pages"))return false;
	job->mm=mm_new();
	if(!check(job->mm!=NULL,"create the user address space for the fragmented retained range"))return false;
	uintn_t base=VIRT_USER_MMAP_BASE;
	size_t bytes=pages*PAGE_SIZE;
	if(!check(!mm_map_area(job->mm,base,bytes,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0),
		"map anonymous user pages for compaction"))return false;
	vm_area*area=mm_find_area(job->mm,base);
	if(!check(area!=NULL,"find the user range to populate"))return false;
	size_t run=0;
	uintn_t previous=0,run_physical=0,run_address=0;
	for(size_t i=0;i<pages;i++){
		uintn_t address=base+i*PAGE_SIZE;
		if(mm_populate_page(job->mm,area,address))break;
		uint8_t level=0;
		table_desc*pte=mmu_lookup_map_in(job->mm->root,address,&level);
		if(!pte||!pte->valid||level!=MMU_LAST_LEVEL)break;
		uintn_t physical=ADDR_FROM_PAGE(pte->page);
		if(run&&physical==previous+PAGE_SIZE)run++;
		else run=1,run_physical=physical,run_address=address;
		if(run>=data_pages)break;
		previous=physical;
	}
	if(!check(run>=data_pages,"populate one contiguous movable user run as large as retained state"))return false;
	uintn_t maximum=run_physical+data_pages*PAGE_SIZE-1;
	if(!check(run_physical>=VIRT_USER_START&&maximum<VIRT_USER_END,"keep the fragmented physical run in the EFI user range"))return false;
	job->marker=UINT64_C(0x21a7d83c5e9046bf);
	if(!check(!mm_copy_to_user(job->mm,run_address,&job->marker,sizeof(job->marker)),
		"write a marker into the user page to be migrated"))return false;
	mm_page_range_request request={
		.pages=data_pages,
		.minimum=run_physical,
		.maximum=maximum,
		.alignment_pages=1,
		.policy=MM_PAGE_RANGE_FIRST,
	};
	mm_page_range*plain=mm_page_range_alloc(&request);
	int plain_error=errno;
	mm_page_range_unref(plain);
	if(!check(!plain&&plain_error==ENOMEM,"plain FIRST cannot allocate the fully mapped retained-state window"))return false;
	job->minimum=run_physical;
	job->maximum=maximum;
	job->address=run_address;
	job->physical=run_physical;
	return true;
}

static int retained_fragmentation_selftest(void){
	passed=failed=0;
	retained_fragment_job job={0};
	if(retained_fragment_prepare(&job)){
		task*worker=task_create_kernel_ex(
			"retained-fragment",retained_fragment_worker,&job,TASK_PRIORITY_DEFAULT,false
		);
		if(check(worker!=NULL,"create the current-task compaction caller")){
			worker->mm=mm_ref(job.mm);
			if(check(!task_start(worker),"start the retained allocation from its owning user mm")){
				int exit=EINTR,result;
				do result=task_join(worker,&exit);while(result==EINTR);
				check(!result&&!exit&&job.runtime,
					"retained allocation compacts the fragmented window without deadlock");
			}else task_free(worker);
		}else if(worker)task_free(worker);
	}
	if(job.runtime)efi_retained_destroy(job.runtime);
	if(job.mm)mm_unref(job.mm);
	log_info("EFI retained fragmentation self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

#if defined(CONFIG_MM_SELFTEST)
typedef struct retained_migration_contention{
	volatile bool lock_held,release_lock,waiter_entered,done;
	int error;
}retained_migration_contention;

static retained_migration_contention*retained_migration_active;
static retained_fragment_job retained_contention_job;

static void retained_migration_wait_start(void){
	retained_migration_contention*fixture=retained_migration_active;
	if(fixture)__atomic_store_n(&fixture->waiter_entered,true,__ATOMIC_RELEASE);
}

static int retained_migration_holder(void*argument){
	retained_migration_contention*fixture=argument;
	fixture->error=mm_migration_test_lock();
	if(!fixture->error){
		__atomic_store_n(&fixture->lock_held,true,__ATOMIC_RELEASE);
		while(!__atomic_load_n(&fixture->release_lock,__ATOMIC_ACQUIRE))task_msleep(1);
		mm_migration_test_unlock();
	}
	__atomic_store_n(&fixture->done,true,__ATOMIC_RELEASE);
	return fixture->error;
}

static bool retained_wait_flag(volatile bool*flag){
	for(unsigned i=0;i<1000;i++){
		if(__atomic_load_n(flag,__ATOMIC_ACQUIRE))return true;
		task_msleep(1);
	}
	return __atomic_load_n(flag,__ATOMIC_ACQUIRE);
}

static int retained_fragmentation_contention_selftest(void){
	passed=failed=0;
	retained_migration_contention fixture={0};
	retained_fragment_job*job=&retained_contention_job;
	memzero(job,sizeof(*job));
	retained_migration_active=&fixture;
	task*holder=NULL,*worker=NULL;
	bool holder_started=false,worker_started=false,worker_done=false;
	int holder_code=-1,worker_code=-1;
	if(!retained_fragment_prepare(job))goto cleanup;
	holder=task_create_kernel_ex(
		"retained-lock-holder",retained_migration_holder,&fixture,TASK_PRIORITY_DEFAULT,false
	);
	if(!check(holder!=NULL,"create the migration-lock holder"))goto cleanup;
	if(!check(!task_start(holder),"start the task that holds migration_lock"))goto cleanup;
	holder_started=true;
	bool lock_held=retained_wait_flag(&fixture.lock_held);
	check(lock_held,"the holder owns migration_lock before retained compaction starts");
	if(!lock_held)goto cleanup;
	mm_migration_test_set_wait_hook(retained_migration_wait_start);
	worker=task_create_kernel_ex(
		"retained-contended",retained_fragment_worker,job,TASK_PRIORITY_DEFAULT,false
	);
	if(!check(worker!=NULL,"create the fragmented retained compaction caller"))goto cleanup;
	worker->mm=mm_ref(job->mm);
	if(!check(!task_start(worker),"start retained compaction while migration_lock is held"))goto cleanup;
	worker_started=true;
	bool waiting=retained_wait_flag(&fixture.waiter_entered);
	check(waiting,"the retained compaction reaches migration_lock while it is held");
	if(waiting)task_msleep(50);
	__atomic_store_n(&fixture.release_lock,true,__ATOMIC_RELEASE);
	bool holder_done=retained_wait_flag(&fixture.done);
	check(holder_done&&!fixture.error,"the holder releases migration_lock after the contention window");
	worker_done=retained_wait_flag(&job->done);
	check(worker_done&&job->result==0&&job->runtime,
		"retained compaction resumes after migration_lock contention");
	if(worker_done)check(!task_join(worker,&worker_code)&&!worker_code,
		"the retained compaction worker exits after the lock is released");
cleanup:
	__atomic_store_n(&fixture.release_lock,true,__ATOMIC_RELEASE);
	mm_migration_test_set_wait_hook(NULL);
	retained_migration_active=NULL;
	if(holder_started)check(!task_join(holder,&holder_code)&&!holder_code,
		"the migration-lock holder exits");
	else if(holder)task_free(holder);
	if(worker_started&&!worker_done)
		log_warn("EFI retained contention worker remains blocked; stopping this QEMU test guest");
	else if(worker&&!worker_started)task_free(worker);
	if(job->runtime)efi_retained_destroy(job->runtime);
	if(job->mm)mm_unref(job->mm);
	log_info("EFI retained contention self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
#endif

static int retained_selftest(void){
	passed=failed=0;
	test_counter_midpoint();
	test_handoff_results();
	test_handoff_results_padding();
	uint8_t*large_value=malloc(8192),*large_output=malloc(8192);
	efi_domain*domain=efi_domain_create(5,EFI_EXECUTION_EL0);
	efi_retained_runtime*runtime=efi_retained_create();
	if(!check(domain&&runtime&&large_value&&large_output,"load a separately linked runtime image and variable buffers"))goto done;
	if(runtime){
		check(efi_retained_vectors(runtime)==mm_pinned_phys(runtime->code)+
			EFI_RETAINED_CODE_VECTORS_OFFSET+EFI_RETAINED_VECTOR_TABLE_OFFSET&&
			!(efi_retained_vectors(runtime)&0x7ff),"fault vectors use the aligned retained code page");
		runtime->state->fault.reset=EFI_RETAINED_RESET_SMC;
		runtime->state->fault.cold_reset=UINT64_C(0x84000009);
		runtime->state->fault.park=1;
		efi_retained_fault_sync(runtime);
		uint8_t*policy=(uint8_t*)mm_pinned_data(runtime->image)+
			EFI_RETAINED_CODE_VECTORS_OFFSET;
		check(
			*(uint64_t*)(policy+EFI_RETAINED_VECTOR_RESET_OFFSET)==EFI_RETAINED_RESET_SMC&&
			*(uint64_t*)(policy+EFI_RETAINED_VECTOR_COLD_RESET_OFFSET)==UINT64_C(0x84000009)&&
			*(uint64_t*)(policy+EFI_RETAINED_VECTOR_PARK_OFFSET)==1,
			"retained vector-page policy literals mirror the fault configuration"
		);
		runtime->state->fault.reset=EFI_RETAINED_RESET_UNAVAILABLE;
		runtime->state->fault.cold_reset=0;
		runtime->state->fault.park=0;
		efi_retained_fault_sync(runtime);
	}
	efi_guid guid={.data1=UINT32_C(0x7abe5310)};
	efi_guid large_guid={.data1=UINT32_C(0x8d2e4631)};
	const char16 runtime_name[]=L"runtime",boot_name[]=L"boot";
	const char16 large_name[]=L"large-runtime";
	uint32_t value=UINT32_C(0x713a9825),attributes=EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS;
	for(size_t i=0;i<8192;i++)large_value[i]=(uint8_t)(i*37+11);
	check(efi_variable_set(domain,runtime_name,&guid,attributes,sizeof(value),&value)==EFI_SUCCESS,"create a real Runtime-accessible variable");
	check(efi_variable_set(domain,boot_name,&guid,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(value),&value)==EFI_SUCCESS,"create a Boot-only variable");
	check(efi_variable_set(domain,large_name,&large_guid,attributes,8192,large_value)==EFI_SUCCESS,"create a multi-page Runtime variable");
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
	efi_time disabled_time={0};
	runtime->state->disabled=1;
	runtime->state->lock=1;
	check(
		efi_retained_invoke(
			runtime,EFI_RETAINED_GET_TIME,(uintn_t)&disabled_time,0,0,0,0
		)==EFI_NOT_READY&&runtime->state->lock==1,
		"a disabled Runtime does not spin on a held state lock"
	);
	runtime->state->lock=0;
	check(
		efi_retained_invoke(
			runtime,EFI_RETAINED_GET_TIME,(uintn_t)&disabled_time,0,0,0,0
		)==EFI_NOT_READY,
		"a disabled retained Runtime rejects service calls even with a free lock"
	);
	runtime->state->disabled=0;
	check(
		efi_retained_invoke(
			runtime,EFI_RETAINED_GET_TIME,(uintn_t)&disabled_time,0,0,0,0
		)==EFI_SUCCESS,
		"clearing the disabled flag restores retained Runtime calls"
	);
	check(efi_variable_set(domain,runtime_name,&guid,attributes,0,NULL)==EFI_SUCCESS,"remove the original variable after taking its snapshot");
	check(efi_variable_set(domain,large_name,&large_guid,attributes,0,NULL)==EFI_SUCCESS,"remove the multi-page variable after taking its snapshot");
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
	size=0;
	retained_variable_gap gap={0};
	bool discontiguous=variable_gap_set(runtime,large_name,&large_guid,&gap);
	check(discontiguous&&gap.active,
		"the multi-page variable crosses a non-adjacent retained page boundary");
	efi_status large_status=efi_retained_invoke(
		runtime,EFI_RETAINED_GET_VARIABLE,(uintn_t)large_name,(uintn_t)&large_guid,0,(uintn_t)&size,0
	);
	if(large_status==EFI_BUFFER_TOO_SMALL&&size==8192){
		large_status=efi_retained_invoke(
			runtime,EFI_RETAINED_GET_VARIABLE,(uintn_t)large_name,(uintn_t)&large_guid,0,(uintn_t)&size,(uintn_t)large_output
		);
	}
	check(large_status==EFI_SUCCESS&&size==8192&&!memcmp(large_output,large_value,8192),
		"retained variable storage reads a record spanning non-adjacent pages");
	variable_gap_restore(runtime,&gap);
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
	free(large_output);
	free(large_value);
	efi_retained_destroy(runtime);
	if(domain){
		efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	log_info("EFI retained runtime self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_retained,"efi-retained","independent retained Runtime Services",retained_selftest,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(efi_retained_fragmentation,"efi-retained-fragmentation",
	"retained state compacts a fragmented movable user range",retained_fragmentation_selftest,SELFTEST_EXPLICIT);
#if defined(CONFIG_MM_SELFTEST)
REGISTER_DRIVER_SELFTEST(efi_retained_contention,"efi-retained-contention",
	"retained compaction resumes after migration-lock contention",
	retained_fragmentation_contention_selftest,SELFTEST_EXPLICIT);
#endif
