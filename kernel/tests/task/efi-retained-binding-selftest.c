/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-binding-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<stdlib.h>
#include<string.h>
#include"../../uefi/execution/retained-binding-private.h"

static unsigned passed,failed;

static bool check(bool condition,const char*description){
	if(condition)passed++;
	else failed++,log_error("FAIL: %s",description);
	return condition;
}

typedef struct binding_map_check{
	uintn_t addresses[4];
	unsigned found;
}binding_map_check;

static int check_descriptor(const efi_memory_descriptor*descriptor,size_t index,void*context){
	(void)index;
	binding_map_check*map=context;
	for(unsigned i=0;i<ARRAY_SIZE(map->addresses);i++){
		uintn_t start=descriptor->physical_start.uintn;
		if(map->addresses[i]<start||map->addresses[i]-start>=descriptor->pages*PAGE_SIZE)continue;
		bool valid=(descriptor->attribute&EFI_MEMORY_RUNTIME)!=0;
		if(i==0||i==2)valid=valid&&descriptor->type==efi_rs_code&&(descriptor->attribute&EFI_MEMORY_RO)&&!(descriptor->attribute&EFI_MEMORY_XP);
		if(i==1||i==3)valid=valid&&descriptor->type==efi_rs_data&&(descriptor->attribute&EFI_MEMORY_XP)&&!(descriptor->attribute&EFI_MEMORY_RO);
		if(valid)map->found|=BIT(i);
	}
	return 0;
}

static uint64_t descriptor_offset(const efi_retained_state*state,const efi_memory_descriptor*descriptor){
	uint64_t start=descriptor->physical_start.uintn,bytes=descriptor->pages*PAGE_SIZE;
	if(descriptor->type==efi_rs_code)
		return state->code>=start&&state->code-start<bytes?UINT64_C(0x100000000):UINT64_C(0x200000000);
	if(state->dispatch_state>=descriptor->physical_start.uintn&&
		state->dispatch_state-descriptor->physical_start.uintn<descriptor->pages*PAGE_SIZE)
		return UINT64_C(0x100000000);
	return UINT64_C(0x300000000);
}

static bool offset_for(const efi_retained_state*state,uintn_t address,uint64_t*offset){
	for(size_t i=0;i<state->memory_count;i++){
		const efi_memory_descriptor*descriptor=state->memory+i;
		if(address>=descriptor->physical_start.uintn&&
			address-descriptor->physical_start.uintn<descriptor->pages*EFI_RETAINED_PAGE_SIZE){
			*offset=descriptor_offset(state,descriptor);
			return true;
		}
	}
	return false;
}

static efi_memory_descriptor*virtual_map_create(const efi_retained_state*state){
	efi_memory_descriptor*map=calloc(state->memory_count,sizeof(*map));
	if(!map)return NULL;
	memcpy(map,state->memory,state->memory_count*sizeof(*map));
	for(size_t i=0;i<state->memory_count;i++)
		map[i].virtual_start.uintn=map[i].physical_start.uintn+descriptor_offset(state,map+i);
	return map;
}

static efi_status convert_pointer(efi_retained_runtime*runtime,uintn_t disposition,void**address){
	return efi_retained_invoke(
		runtime,EFI_RETAINED_CONVERT_POINTER,disposition,(uintn_t)address,0,0,0
	);
}

static void test_pointer_conversion(efi_retained_runtime*runtime){
	efi_retained_state*state=runtime->state;
	memcpy(state->proposed,state->memory,state->memory_count*sizeof(*state->proposed));
	for(size_t i=0;i<state->memory_count;i++)
		state->proposed[i].virtual_start.uintn=state->proposed[i].physical_start.uintn+descriptor_offset(state,state->proposed+i);
	uint64_t offset=0;
	bool mapped=offset_for(state,state->runtime,&offset);
	void*address=(void*)(uintn_t)state->runtime;
	void*optional=NULL;
	state->phase=EFI_RETAINED_CONVERTING;
	check(
		mapped&&convert_pointer(runtime,0,&address)==EFI_SUCCESS&&
		(uintn_t)address==state->runtime+offset,
		"ConvertPointer translates a retained Runtime pointer during conversion"
	);
	check(
		convert_pointer(runtime,0,&optional)==EFI_INVALID_PARAMETER&&
		convert_pointer(runtime,EFI_RETAINED_OPTIONAL_POINTER,&optional)==EFI_SUCCESS,
		"ConvertPointer distinguishes mandatory and optional NULL pointers"
	);
	check(
		convert_pointer(runtime,2,&address)==EFI_INVALID_PARAMETER,
		"ConvertPointer rejects unknown disposition bits"
	);
	address=(void*)(uintn_t)0x10;
	check(convert_pointer(runtime,0,&address)==EFI_NOT_FOUND,"ConvertPointer rejects unmapped pointers");
	uint32_t counter=0;
	check(
		efi_retained_invoke(runtime,EFI_RETAINED_HIGH_MONOTONIC,(uintn_t)&counter,0,0,0,0)==EFI_NOT_READY,
		"other Runtime services stay out of the converting notification window"
	);
	state->phase=EFI_RETAINED_PHYSICAL;
}

typedef struct runtime_fixture{
	efi_domain*domain;
	kexec_plan*plan;
	efi_retained_binding*binding;
}runtime_fixture;

static void runtime_fixture_release(runtime_fixture*fixture){
	if(fixture->binding)efi_execution_retained_release(fixture->binding);
	if(fixture->plan)check(!kexec_plan_destroy(fixture->plan),"release a parallel Runtime's kexec resources");
	if(fixture->domain){
		check(!efi_domain_destroy(fixture->domain),"tear down a parallel Runtime");
		efi_domain_unref(fixture->domain);
	}
	*fixture=(runtime_fixture){0};
}

static bool runtime_fixture_prepare(runtime_fixture*fixture){
	kexec_target target={.kind=KEXEC_ENTRY_ARM64_CONTINUATION,.level=KEXEC_LEVEL_EL1,.pc=UINT64_C(0x40000000),.sp=UINT64_C(0x40010000)};
	fixture->domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	if(!check(fixture->domain!=NULL,"create an independent Runtime"))return false;
	if(!check(!efi_execution_tables_create(fixture->domain),"create independent Runtime tables"))return false;
	if(!check(efi_execution_retained_prepare(fixture->domain)==EFI_SUCCESS,"prepare independent retained services"))return false;
	fixture->plan=kexec_plan_create(&target);
	if(!check(fixture->plan!=NULL,"create a plan for each Runtime"))return false;
	return check(
		efi_execution_retained_hold(fixture->domain,fixture->plan,&fixture->binding)==EFI_SUCCESS,
		"hold both Runtime bindings concurrently"
	);
}

static void test_parallel_runtimes(void){
	runtime_fixture fixture[2]={{0}};
	efi_domain_info info[2];
	uintn_t key[2];
	if(!runtime_fixture_prepare(&fixture[0])||!runtime_fixture_prepare(&fixture[1]))goto done;
	check(
		!efi_domain_query(fixture[0].domain,&info[0])&&!efi_domain_query(fixture[1].domain,&info[1])&&
		info[0].runtime_phase==EFI_DOMAIN_BOOT_SERVICES&&info[1].runtime_phase==EFI_DOMAIN_BOOT_SERVICES,
		"each Runtime starts independently in BOOT_SERVICES"
	);
	check(
		efi_domain_runtime_phase_enter(fixture[0].domain,EFI_DOMAIN_BOOT_SERVICES,EFI_DOMAIN_EXITING)&&
		!efi_domain_runtime_phase_enter(fixture[0].domain,EFI_DOMAIN_BOOT_SERVICES,EFI_DOMAIN_EXITING)&&
		efi_domain_runtime_phase_enter(fixture[1].domain,EFI_DOMAIN_BOOT_SERVICES,EFI_DOMAIN_EXITING),
		"one Runtime arbitrates one EXITING transition without blocking another Runtime"
	);
	efi_domain_runtime_phase_restore(fixture[0].domain,EFI_DOMAIN_BOOT_SERVICES);
	efi_domain_runtime_phase_restore(fixture[1].domain,EFI_DOMAIN_BOOT_SERVICES);
	check(
		efi_execution_retained_arm(fixture[0].binding,KEXEC_LEVEL_EL1,&key[0])==EFI_SUCCESS&&
		efi_execution_retained_arm(fixture[1].binding,KEXEC_LEVEL_EL1,&key[1])==EFI_SUCCESS&&
		fixture[0].binding->runtime->state->phase==EFI_RETAINED_EXITING&&
		fixture[1].binding->runtime->state->phase==EFI_RETAINED_EXITING,
		"both Runtime snapshots reach EXITING with independent retained state"
	);
	efi_execution_retained_cancel(fixture[0].binding);
	check(
		fixture[0].binding->runtime->state->phase==EFI_RETAINED_BOOT_SERVICES&&
		fixture[1].binding->runtime->state->phase==EFI_RETAINED_EXITING,
		"canceling one Runtime leaves its sibling handoff intact"
	);
	runtime_fixture_release(&fixture[0]);
	check(
		fixture[1].binding->runtime->state->phase==EFI_RETAINED_EXITING,
		"teardown of one Runtime does not disturb another"
	);
done:
	runtime_fixture_release(&fixture[0]);
	runtime_fixture_release(&fixture[1]);
}

static int binding_selftest(void){
	passed=failed=0;
	test_parallel_runtimes();
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL0);
	kexec_plan*plan=NULL;
	efi_retained_binding*binding=NULL;
	mm_struct*mm=NULL;
	if(!check(domain!=NULL,"create a real Runtime for production service resource binding"))goto done;
	if(!check(!efi_execution_tables_create(domain),"create genuine writable system/runtime tables and original SVC stubs"))goto done;
	uint32_t instructions[4],after[4];
	uintn_t original_stub=efi_stub_address(domain,EFI_SVC_GET_TIME);
	if(!check(!mm_copy_from_user(domain->mm,instructions,original_stub,sizeof(instructions)),"read the original cached Runtime entry"))goto done;
	if(!check(efi_execution_retained_prepare(domain)==EFI_SUCCESS,"publish the independent services before obtaining a final memory map"))goto done;
	uint64_t generation=domain->memory_generation;
	size_t mapped=domain->mm->mapped_pages;
	check(
		efi_execution_retained_prepare(domain)==EFI_SUCCESS&&generation==domain->memory_generation&&mapped==domain->mm->mapped_pages,
		"repeated preparation leaves the domain map and allocations unchanged"
	);
	kexec_target target={.kind=KEXEC_ENTRY_ARM64_CONTINUATION,.level=KEXEC_LEVEL_EL1,.pc=UINT64_C(0x40000000),.sp=UINT64_C(0x40010000)};
	plan=kexec_plan_create(&target);
	if(!check(plan&&efi_execution_retained_hold(domain,plan,&binding)==EFI_SUCCESS,"the actual kexec plan retains service and table backing"))goto done;
	check(efi_domain_destroy(domain)==EBUSY,"a borrowed handoff attachment prevents Runtime teardown");
	check(!efi_execution_retained_activate(binding),"activation refuses a transaction without its final snapshot");
	check(efi_domain_free_pool(domain,mm_pinned_phys(binding->runtime->data))==EFI_INVALID_PARAMETER,"FreePool cannot release object-owned Runtime state");
	check(efi_domain_free_pages(domain,mm_pinned_phys(binding->runtime->code),1)==EFI_NOT_FOUND,"FreePages cannot release object-owned Runtime code");
	binding_map_check map={.addresses={
		mm_pinned_phys(binding->runtime->code),mm_pinned_phys(binding->runtime->dispatch),
		mm_pinned_phys(binding->runtime->thunks),mm_pinned_phys(binding->runtime->data),
	}};
	size_t count=0;
	uintn_t key=0;
	check(
		efi_domain_walk_memory_map(domain,check_descriptor,&map,&count,&key)==EFI_SUCCESS&&map.found==BITMASK(4),
		"the physical map exports RX code and stubs, non-executable RW dispatch data and state"
	);
	check(
		efi_execution_retained_arm(binding,(kexec_execution_level)0,&key)==EFI_INVALID_PARAMETER,
		"an invalid destination level cannot arm or mutate retained service state"
	);
	check(
		efi_execution_retained_arm(binding,KEXEC_LEVEL_EL1,&key)==EFI_SUCCESS,
		"capture real tables and retained variables without replacing live service entries"
	);
	check(binding->runtime->state->phase==EFI_RETAINED_EXITING,
		"a successful arm enters the EXITING phase");
	uintn_t vector_page=efi_execution_retained_vectors(binding)&~(uintn_t)(EFI_RETAINED_PAGE_SIZE-1);
	uintn_t wrapper_page=binding->runtime->state->wrappers&~(uintn_t)(PAGE_SIZE-1);
	uint64_t dispatch_value=*(uint64_t*)((uint8_t*)mm_pinned_data(binding->runtime->image)+
		(binding->runtime->state->dispatch_state-mm_pinned_phys(binding->runtime->image)));
	check(
		mm_copy_to_user(domain->physical_mm,vector_page+EFI_RETAINED_VECTOR_STATE_OFFSET,&(uint32_t){0},sizeof(uint32_t))==EFAULT&&
		mm_copy_to_user(domain->physical_mm,vector_page+EFI_RETAINED_VECTOR_HANDLER_OFFSET,&(uint32_t){0},sizeof(uint32_t))==EFAULT&&
		mm_copy_to_user(domain->physical_mm,vector_page+EFI_RETAINED_VECTOR_TABLE_OFFSET,&(uint32_t){0},sizeof(uint32_t))==EFAULT&&
		mm_copy_to_user(domain->physical_mm,wrapper_page,&(uint32_t){0},sizeof(uint32_t))==EFAULT&&
		!mm_copy_to_user(domain->physical_mm,binding->runtime->state->dispatch_state,&dispatch_value,sizeof(dispatch_value))&&
		mm_copy_to_user(domain->physical_mm,original_stub,&(uint32_t){0},sizeof(uint32_t))==EFAULT,
		"the Runtime physical view denies writes to vectors, wrappers and stubs but permits dispatch-data updates"
	);
	check(binding->runtime->state->clock.counter_source==EFI_CLOCK_VIRTUAL_COUNTER,"EL1 handoff retains its existing virtual counter domain");
	check(
		!mm_copy_from_user(domain->mm,after,original_stub,sizeof(after))&&!memcmp(instructions,after,sizeof(after)),
		"preparing and arming leave cached live SVC entry instructions intact"
	);
	efi_execution_retained_cancel(binding);
	check(
		binding->phase==EFI_RETAINED_BINDING_PREPARED&&binding->runtime->state->phase==EFI_RETAINED_BOOT_SERVICES,
		"cancellation preserves the callable pre-handoff environment"
	);
	efi_execution_tables*tables=(void*)mm_phys_to_virt(domain->tables);
	efi_get_time saved=tables->runtime.get_time;
	tables->runtime.get_time=(void*)UINT64_C(0xdeadbeef);
	check(efi_execution_retained_arm(binding,KEXEC_LEVEL_EL1,&key)==EFI_NO_MAPPING,"reject a caller-patched function outside retained executable memory");
	tables->runtime.get_time=saved;
	check(efi_execution_retained_arm(binding,KEXEC_LEVEL_EL1,&key)==EFI_SUCCESS,"a corrected public table can reuse its existing prepared resources");
	efi_retained_state*state=binding->runtime->state;
	state->phase=EFI_RETAINED_PHYSICAL;
	test_pointer_conversion(binding->runtime);
	efi_memory_descriptor*virtual_map=virtual_map_create(state);
	if(!check(virtual_map!=NULL,"build the runtime's complete virtual map"))goto done;
	if(!check(state->memory_count>=2,"the runtime map has independently convertible regions")){
		free(virtual_map);
		goto done;
	}
	efi_get_time before=tables->runtime.get_time;
	uintn_t map_bytes=state->memory_count*sizeof(*virtual_map);
	check(
		efi_retained_invoke(
			binding->runtime,EFI_RETAINED_SET_VIRTUAL_MAP,map_bytes,sizeof(*virtual_map),2,(uintn_t)virtual_map,0
		)==EFI_INVALID_PARAMETER&&
		state->phase==EFI_RETAINED_PHYSICAL&&tables->runtime.get_time==before,
		"a bad descriptor version leaves the physical Runtime and table intact"
	);
	check(
		efi_retained_invoke(
			binding->runtime,EFI_RETAINED_SET_VIRTUAL_MAP,map_bytes,sizeof(*virtual_map)-1,1,(uintn_t)virtual_map,0
		)==EFI_INVALID_PARAMETER&&
		state->phase==EFI_RETAINED_PHYSICAL,
		"a misaligned descriptor stride is rejected before conversion"
	);
	check(
		efi_retained_invoke(
			binding->runtime,EFI_RETAINED_SET_VIRTUAL_MAP,map_bytes-sizeof(*virtual_map),sizeof(*virtual_map),1,(uintn_t)virtual_map,0
		)==EFI_NO_MAPPING&&state->phase==EFI_RETAINED_PHYSICAL&&tables->runtime.get_time==before,
		"an incomplete virtual map cannot publish a partial conversion"
	);
	virtual_map[1].virtual_start.uintn=virtual_map[0].virtual_start.uintn;
	check(
		efi_retained_invoke(
			binding->runtime,EFI_RETAINED_SET_VIRTUAL_MAP,map_bytes,sizeof(*virtual_map),1,(uintn_t)virtual_map,0
		)==EFI_INVALID_PARAMETER&&
		state->phase==EFI_RETAINED_PHYSICAL&&tables->runtime.get_time==before,
		"overlapping virtual ranges are rejected without changing the table"
	);
	virtual_map[1].virtual_start.uintn=virtual_map[1].physical_start.uintn;
	virtual_map[0].attribute^=EFI_MEMORY_WB|EFI_MEMORY_UC;
	check(
		efi_retained_invoke(
			binding->runtime,EFI_RETAINED_SET_VIRTUAL_MAP,map_bytes,sizeof(*virtual_map),1,(uintn_t)virtual_map,0
		)==EFI_NOT_FOUND&&
		state->phase==EFI_RETAINED_PHYSICAL&&tables->runtime.get_time==before,
		"a map proposal cannot change firmware cacheability"
	);
	free(virtual_map);
	virtual_map=calloc(state->memory_count+1,sizeof(*virtual_map));
	if(!check(virtual_map!=NULL,"build a virtual map with a runtime MMIO window"))goto done;
	memcpy(virtual_map,state->memory,state->memory_count*sizeof(*virtual_map));
	for(size_t i=0;i<state->memory_count;i++)virtual_map[i].virtual_start.uintn=virtual_map[i].physical_start.uintn;
	virtual_map[state->memory_count]=(efi_memory_descriptor){
		.physical_start.uintn=UINT64_C(0xfe000000),
		.virtual_start.uintn=UINT64_C(0xfe000000),
		.pages=1,
		.type=efi_rs_data,
		.attribute=EFI_MEMORY_RUNTIME|EFI_MEMORY_UC,
	};
	check(
		efi_retained_invoke(
			binding->runtime,EFI_RETAINED_SET_VIRTUAL_MAP,(state->memory_count+1)*sizeof(*virtual_map),
			sizeof(*virtual_map),1,(uintn_t)virtual_map,0
		)==EFI_NOT_FOUND&&state->phase==EFI_RETAINED_PHYSICAL,
		"a runtime data window outside the firmware snapshot still rejects the map"
	);
	virtual_map[state->memory_count].type=efi_mmio;
	check(
		efi_retained_invoke(
			binding->runtime,EFI_RETAINED_SET_VIRTUAL_MAP,(state->memory_count+1)*sizeof(*virtual_map),
			sizeof(*virtual_map),1,(uintn_t)virtual_map,0
		)!=EFI_NOT_FOUND,
		"a runtime MMIO window outside the firmware snapshot is skipped"
	);
	free(virtual_map);
	mm=mm_ref(domain->mm);
done:
	if(binding)efi_execution_retained_release(binding);
	if(plan)check(!kexec_plan_destroy(plan),"release canceled kexec resource references");
	if(domain){
		check(!efi_domain_destroy(domain),"destroy a Runtime with prepared independent service resources");
		if(mm)check(!mm->mapped_pages&&!mm->areas,"Runtime teardown removes every adopted pinned mapping");
		efi_domain_unref(domain);
	}
	mm_unref(mm);
	log_info("EFI retained binding self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_retained_binding,"efi-binding","production retained Runtime binding",binding_selftest,SELFTEST_DEFAULT);
