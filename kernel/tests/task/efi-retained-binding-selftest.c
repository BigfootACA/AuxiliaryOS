/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-binding-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/firmware/efi-memory-attribute.h>
#include<stdlib.h>
#include<string.h>
#include<arch/arm64/uaccess.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/pinned-views.h>
#include<kernel/task/task.h>
#include"../../uefi/execution/retained-binding-private.h"
#include"../../uefi/execution/arm64/cpu-state.h"
#include"../../uefi/execution/boot-exit-private.h"
#include"../../uefi/domain/domain-private.h"

static unsigned passed,failed;

static bool check(bool condition,const char*description){
	if(condition)passed++;
	else failed++,log_error("FAIL: %s",description);
	return condition;
}

typedef struct binding_map_check{
	uintn_t addresses[5];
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
		if(i==1)valid=valid&&descriptor->type==efi_rs_code&&(descriptor->attribute&EFI_MEMORY_XP)&&!(descriptor->attribute&EFI_MEMORY_RO);
		if(i==3)valid=valid&&descriptor->type==efi_rs_data&&(descriptor->attribute&EFI_MEMORY_XP)&&!(descriptor->attribute&EFI_MEMORY_RO);
		if(i==4)valid=valid&&descriptor->type==efi_rs_code&&(descriptor->attribute&EFI_MEMORY_XP)&&!(descriptor->attribute&EFI_MEMORY_RO);
		if(valid)map->found|=BIT(i);
	}
	return 0;
}

static uint64_t descriptor_offset(const efi_retained_state*state,const efi_memory_descriptor*descriptor){
	uint64_t start=descriptor->physical_start.uintn,bytes=descriptor->pages*PAGE_SIZE;
	if(descriptor->type==efi_rs_code)
		return (state->code>=start&&state->code-start<bytes)||
			(state->dispatch_state>=start&&state->dispatch_state-start<bytes)?
			UINT64_C(0x100000000):UINT64_C(0x200000000);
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

static bool loader_map_extends(const efi_memory_descriptor*left,const efi_memory_descriptor*right){
	uint64_t bytes;
	if(!left->pages||left->pages>UINT64_MAX/PAGE_SIZE)return false;
	bytes=left->pages*PAGE_SIZE;
	return left->type==right->type&&left->attribute==right->attribute&&
		left->physical_start.uintn<=UINT64_MAX-bytes&&
		left->physical_start.uintn+bytes==right->physical_start.uintn;
}

/* Model Linux efi_get_virtmap: merge the loader-visible map first, then give
 * each run a 64 KiB slot while preserving its physical low 16-bit offset. */
static efi_memory_descriptor*loader_virtual_map_create(const efi_retained_state*state,size_t*count_out){
	const uint64_t alignment=UINT64_C(0x10000);
	efi_memory_descriptor*map=calloc(state->memory_count,sizeof(*map));
	uint64_t cursor=UINT64_C(0x500000000);
	size_t count=0;
	if(!map||!count_out){
		free(map);
		return NULL;
	}
	for(size_t i=0;i<state->memory_count;i++){
		efi_memory_descriptor visible=state->memory[i];
		efi_memory_descriptor_loader_view(&visible);
		if(count&&loader_map_extends(map+count-1,&visible))
			map[count-1].pages+=visible.pages;
		else map[count++]=visible;
	}
	for(size_t i=0;i<count;i++){
		uint64_t physical=map[i].physical_start.uintn;
		uint64_t bytes=map[i].pages*PAGE_SIZE;
		cursor=round_up(cursor,alignment);
		if(cursor>UINT64_MAX-(physical&(alignment-1))||
			bytes>UINT64_MAX-(cursor+(physical&(alignment-1)))){
			free(map);
			return NULL;
		}
		map[i].virtual_start.uintn=cursor+(physical&(alignment-1));
		cursor=round_up(map[i].virtual_start.uintn+bytes,alignment);
	}
	*count_out=count;
	return map;
}

/* UEFI calls SetVirtualAddressMap while firmware memory is still identity
 * mapped. A kernel task has no low mappings, so lend it the physical view. */
static efi_status set_virtual_map(
	efi_domain*domain,efi_retained_runtime*runtime,uintn_t bytes,uintn_t stride,uint32_t version,const efi_memory_descriptor*map
){
	mm_struct*previous=task_current()->mm;
	uaccess_scope scope=uaccess_enter();
	mm_activate(domain->physical_mm);
	efi_status status=efi_retained_invoke(runtime,EFI_RETAINED_SET_VIRTUAL_MAP,bytes,stride,version,(uintn_t)map,0);
	if(previous)mm_activate(previous);
	else mm_deactivate();
	uaccess_exit(scope);
	return status;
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

static bool retained_test_protect(efi_domain*domain,uintn_t address,uint32_t prot){
	const mm_pinned_view views[2]={
		{.mm=domain->mm,.address=address,.size=PAGE_SIZE,.prot=prot},
		{.mm=domain->physical_mm,.address=address,.size=PAGE_SIZE,.prot=prot},
	};
	mutex_lock_uninterruptible(&domain->lock);
	int error=domain->state==EFI_DOMAIN_LIVE?
		mm_pinned_views_apply(views,ARRAY_SIZE(views),MM_PINNED_VIEWS_PROTECT):EINVAL;
	if(!error)efi_domain_memory_changed_locked(domain,EFI_MEMORY_MAPPING_UPDATED);
	mutex_unlock(&domain->lock);
	return !error;
}

static void test_retained_verification(efi_domain*domain,efi_retained_binding*binding){
	efi_retained_state*state=binding->runtime->state;
	efi_execution*image=zalloc(sizeof(*image));
	if(image)image->domain=domain;
	if(!check(image&&!efi_arm64_cpu_prepare(domain)&&!efi_arm64_cpu_bind(image),
		"prepare an active EL1 translation for retained span verification")){
		free(image);
		return;
	}
	efi_boot_exit exit={
		.image=image,
		.runtime=binding,
		.target={.level=KEXEC_LEVEL_EL1},
		.mmu={.vbar=efi_execution_retained_vectors(binding)},
	};
	const char*reason=NULL;
	check(
		efi_boot_exit_verify_retained(&exit,&reason)&&!reason,
		"retained verification checks complete RX code, RW NX dispatch and RW NX state spans"
	);
	uint64_t state_phys=mm_pinned_phys(binding->runtime->data);
	uint64_t interior=state_phys+(((sizeof(*state)/2)/PAGE_SIZE)*PAGE_SIZE);
	if(interior==state_phys)interior+=PAGE_SIZE;
	check(retained_test_protect(domain,state_phys,VM_READ|VM_WRITE|VM_EXEC),
		"make the retained state span executable for the NX rejection check");
	check(efi_arm64_cpu_probe_level(image,ARM64_STAGE1_EL1,state_phys,PAGE_SIZE,VM_READ|VM_WRITE|VM_EXEC)==0,
		"the executable retained state page appears in the active EL1 tables");
	reason=NULL;
	check(!efi_boot_exit_verify_retained(&exit,&reason)&&reason&&strstr(reason,"executable"),
		"retained verification rejects an executable state span");
	check(retained_test_protect(domain,state_phys,VM_READ|VM_WRITE),
		"restore the retained state span NX permissions");
	reason=NULL;
	check(efi_boot_exit_verify_retained(&exit,&reason),
		"the restored retained state span verifies again");
	check(retained_test_protect(domain,interior,0),
		"remove an interior retained state page for the span check");
	reason=NULL;
	check(!efi_boot_exit_verify_retained(&exit,&reason)&&reason&&strstr(reason,"state"),
		"retained verification rejects a missing interior state page");
	check(retained_test_protect(domain,interior,VM_READ|VM_WRITE),
		"restore the interior retained state page");
	reason=NULL;
	check(efi_boot_exit_verify_retained(&exit,&reason),
		"the restored interior page verifies again");
	uint64_t variable_page=state->variable_pages[0];
	check(retained_test_protect(domain,variable_page,0),"remove a retained variable page");
	reason=NULL;
	check(!efi_boot_exit_verify_retained(&exit,&reason)&&reason&&strstr(reason,"variable page"),
		"ExitBootServices verification rejects an unmapped retained variable page by name");
	check(retained_test_protect(domain,variable_page,VM_READ|VM_WRITE),"restore a retained variable page");
	check(retained_test_protect(domain,variable_page,VM_READ|VM_WRITE|VM_EXEC),
		"make a retained variable page executable");
	reason=NULL;
	check(!efi_boot_exit_verify_retained(&exit,&reason)&&reason&&
		strstr(reason,"variable page")&&strstr(reason,"executable"),
		"ExitBootServices verification rejects an executable retained variable page by name");
	check(retained_test_protect(domain,variable_page,VM_READ|VM_WRITE),"restore a retained variable page to NX");
	reason=NULL;
	check(efi_boot_exit_verify_retained(&exit,&reason),"the restored retained variable page verifies again");
	if(check(state->code_bytes>2*PAGE_SIZE,"retained code spans multiple interior pages")){
		uint64_t code_interior=state->code+2*PAGE_SIZE;
		check(retained_test_protect(domain,code_interior,0),
			"remove an interior retained code page for the span check");
		reason=NULL;
		check(!efi_boot_exit_verify_retained(&exit,&reason)&&reason&&strstr(reason,"code"),
			"retained verification rejects a missing interior code page");
		check(retained_test_protect(domain,code_interior,VM_READ|VM_EXEC),
			"restore the interior retained code page");
		reason=NULL;
		check(efi_boot_exit_verify_retained(&exit,&reason),
			"the restored interior code page verifies again");
	}
	free(image);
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
		mm_pinned_phys(binding->runtime->thunks),mm_pinned_phys(binding->runtime->data),domain->stubs+PAGE_SIZE,
	}};
	size_t count=0;
	uintn_t key=0;
	check(
		efi_domain_walk_memory_map(domain,check_descriptor,&map,&count,&key)==EFI_SUCCESS&&map.found==BITMASK(5),
		"the physical map keeps the RuntimeCode stub target RW/NX beside its RX stubs"
	);
	check(
		efi_execution_retained_arm(binding,(kexec_execution_level)0,&key)==EFI_INVALID_PARAMETER,
		"an invalid destination level cannot arm or mutate retained service state"
	);
	binding->runtime->state->disabled=1;
	binding->runtime->state->reason=EFI_RETAINED_REASON_RTCODE_RTDATA_OFFSET;
	binding->runtime->state->diagnostic.reason=EFI_RETAINED_REASON_RTCODE_RTDATA_OFFSET;
	binding->runtime->state->diagnostic.attempts=7;
	check(
		efi_execution_retained_arm(binding,KEXEC_LEVEL_EL1,&key)==EFI_SUCCESS&&
		binding->runtime->state->disabled==0&&
		binding->runtime->state->reason==EFI_RETAINED_REASON_NONE&&
		binding->runtime->state->diagnostic.reason==EFI_RETAINED_REASON_NONE&&
		binding->runtime->state->diagnostic.attempts==0,
		"arming clears retained disable/reason/diagnostic state and captures real tables"
	);
	check(binding->runtime->state->phase==EFI_RETAINED_EXITING,
		"a successful arm enters the EXITING phase");
	uintn_t vector_page=efi_execution_retained_vectors(binding)&~(uintn_t)(EFI_RETAINED_PAGE_SIZE-1);
	uintn_t wrapper_page=binding->runtime->state->wrappers&~(uintn_t)(PAGE_SIZE-1);
	uint8_t*policy=(uint8_t*)mm_pinned_data(binding->runtime->image)+
		EFI_RETAINED_CODE_VECTORS_OFFSET;
	check(
		*(uint64_t*)(policy+EFI_RETAINED_VECTOR_RESET_OFFSET)==binding->runtime->state->fault.reset&&
		*(uint64_t*)(policy+EFI_RETAINED_VECTOR_COLD_RESET_OFFSET)==binding->runtime->state->fault.cold_reset&&
		*(uint64_t*)(policy+EFI_RETAINED_VECTOR_PARK_OFFSET)==binding->runtime->state->fault.park,
		"the retained vector page mirrors the configured fault reset and park policy"
	);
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
	efi_retained_state*state=binding->runtime->state;
	uint64_t saved_variable_page=state->variable_pages[0];
	uintn_t executable_variable_page=0;
	if(check(
		efi_domain_allocate_pages(domain,allocate_any_pages,efi_rs_data,1,&executable_variable_page)==EFI_SUCCESS,
		"allocate a Runtime data page for arm-time variable validation"
	)){
		state->variable_pages[0]=0;
		check(efi_execution_retained_arm(binding,KEXEC_LEVEL_EL1,&key)==EFI_NO_MAPPING,
			"arm rejects an unmapped retained variable page");
		state->variable_pages[0]=executable_variable_page;
		check(
			efi_domain_update_memory_attributes(
				domain,executable_variable_page,PAGE_SIZE,EFI_MEMORY_XP,EFI_MEMORY_ATTRIBUTE_CLEAR
			)==EFI_SUCCESS,
			"make the test Runtime data page executable"
		);
		check(efi_execution_retained_arm(binding,KEXEC_LEVEL_EL1,&key)==EFI_NO_MAPPING,
			"arm rejects an executable retained variable page");
		state->variable_pages[0]=saved_variable_page;
		check(efi_execution_retained_arm(binding,KEXEC_LEVEL_EL1,&key)==EFI_SUCCESS,
			"the restored retained variable page arms successfully");
		efi_execution_retained_cancel(binding);
		check(efi_domain_free_pages(domain,executable_variable_page,1)==EFI_SUCCESS,
			"release the Runtime data page used by arm-time validation");
	}
	efi_execution_tables*tables=(void*)mm_phys_to_virt(domain->tables);
	efi_get_time saved=tables->runtime.get_time;
	tables->runtime.get_time=(void*)UINT64_C(0xdeadbeef);
	check(efi_execution_retained_arm(binding,KEXEC_LEVEL_EL1,&key)==EFI_NO_MAPPING,"reject a caller-patched function outside retained executable memory");
	tables->runtime.get_time=saved;
	check(efi_execution_retained_arm(binding,KEXEC_LEVEL_EL1,&key)==EFI_SUCCESS,"a corrected public table can reuse its existing prepared resources");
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
		set_virtual_map(domain,binding->runtime,map_bytes,sizeof(*virtual_map),2,virtual_map)==EFI_INVALID_PARAMETER&&
		state->phase==EFI_RETAINED_PHYSICAL&&tables->runtime.get_time==before,
		"a bad descriptor version leaves the physical Runtime and table intact"
	);
	check(
		set_virtual_map(domain,binding->runtime,map_bytes,sizeof(*virtual_map)-1,1,virtual_map)==EFI_INVALID_PARAMETER&&
		state->phase==EFI_RETAINED_PHYSICAL,
		"a misaligned descriptor stride is rejected before conversion"
	);
	check(
		set_virtual_map(
			domain,binding->runtime,map_bytes-sizeof(*virtual_map),sizeof(*virtual_map),1,virtual_map
		)==EFI_NO_MAPPING&&state->phase==EFI_RETAINED_PHYSICAL&&tables->runtime.get_time==before,
		"an incomplete virtual map cannot publish a partial conversion"
	);
	uint64_t saved_second_virtual=virtual_map[1].virtual_start.uintn;
	virtual_map[1].virtual_start.uintn=virtual_map[0].virtual_start.uintn;
	check(
		set_virtual_map(domain,binding->runtime,map_bytes,sizeof(*virtual_map),1,virtual_map)==EFI_INVALID_PARAMETER&&
		state->phase==EFI_RETAINED_PHYSICAL&&tables->runtime.get_time==before,
		"overlapping virtual ranges are rejected without changing the table"
	);
	virtual_map[1].virtual_start.uintn=saved_second_virtual;
	virtual_map[0].attribute^=EFI_MEMORY_WB|EFI_MEMORY_UC;
	check(
		set_virtual_map(domain,binding->runtime,map_bytes,sizeof(*virtual_map),1,virtual_map)==EFI_NOT_FOUND&&
		state->phase==EFI_RETAINED_PHYSICAL&&tables->runtime.get_time==before,
		"a map proposal cannot change firmware cacheability"
	);
	virtual_map[0].attribute^=EFI_MEMORY_WB|EFI_MEMORY_UC;
	uint64_t code_virtual=0,dispatch_virtual=0;
	uint64_t code_offset=0,dispatch_offset=0;
	size_t dispatch_index=state->memory_count;
	for(size_t i=0;i<state->memory_count;i++){
		const efi_memory_descriptor*d=virtual_map+i;
		uint64_t start=d->physical_start.uintn,bytes=d->pages*PAGE_SIZE;
		if(state->code>=start&&state->code-start<bytes){
			code_offset=d->virtual_start.uintn-start;
			code_virtual=d->virtual_start.uintn+(state->code-start);
		}
		if(state->dispatch_state>=start&&state->dispatch_state-start<bytes){
			dispatch_index=i;
			dispatch_offset=d->virtual_start.uintn-start;
			dispatch_virtual=d->virtual_start.uintn+(state->dispatch_state-start);
		}
	}
	if(check(dispatch_index<state->memory_count&&code_virtual&&dispatch_virtual,
		"locate the retained code and dispatch descriptors in the virtual map")){
		check(code_offset==dispatch_offset,
			"retained code and dispatch data use one image virtual offset");
		uint64_t saved_virtual=virtual_map[dispatch_index].virtual_start.uintn;
		uint64_t dispatch_start=virtual_map[dispatch_index].physical_start.uintn;
		virtual_map[dispatch_index].virtual_start.uintn=dispatch_start+UINT64_C(0x400000000);
		uint64_t mismatch_dispatch=virtual_map[dispatch_index].virtual_start.uintn+
			(state->dispatch_state-dispatch_start);
		check(
			set_virtual_map(domain,binding->runtime,map_bytes,sizeof(*virtual_map),1,virtual_map)==EFI_NO_MAPPING&&
			state->phase==EFI_RETAINED_PHYSICAL&&tables->runtime.get_time==before&&
			state->reason==EFI_RETAINED_REASON_RTCODE_RTDATA_OFFSET&&
			state->diagnostic.reason==EFI_RETAINED_REASON_RTCODE_RTDATA_OFFSET&&
			state->diagnostic.attempts==1&&state->diagnostic.code==state->code&&
			state->diagnostic.dispatch==state->dispatch_state&&
			state->diagnostic.code_virtual==code_virtual&&
			state->diagnostic.dispatch_virtual==mismatch_dispatch,
			"an RtCode/RtData offset mismatch latches a diagnostic without publishing conversion"
		);
		check(
			set_virtual_map(domain,binding->runtime,map_bytes,sizeof(*virtual_map),1,virtual_map)==EFI_NO_MAPPING&&
			state->phase==EFI_RETAINED_PHYSICAL&&tables->runtime.get_time==before&&
			state->reason==EFI_RETAINED_REASON_RTCODE_RTDATA_OFFSET&&
			state->diagnostic.attempts==2&&state->diagnostic.code_virtual==code_virtual&&
			state->diagnostic.dispatch_virtual==mismatch_dispatch,
			"a failed SVAM retry keeps the latched offset diagnostic and physical table"
		);
		virtual_map[dispatch_index].virtual_start.uintn=saved_virtual;
	}
	test_retained_verification(domain,binding);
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
		set_virtual_map(
			domain,binding->runtime,(state->memory_count+1)*sizeof(*virtual_map),sizeof(*virtual_map),1,virtual_map
		)==EFI_NOT_FOUND&&state->phase==EFI_RETAINED_PHYSICAL,
		"a runtime data window outside the firmware snapshot still rejects the map"
	);
	virtual_map[state->memory_count].type=efi_mmio;
	check(
		set_virtual_map(
			domain,binding->runtime,(state->memory_count+1)*sizeof(*virtual_map),sizeof(*virtual_map),1,virtual_map
		)==EFI_SUCCESS&&state->phase==EFI_RETAINED_VIRTUAL&&state->reason==EFI_RETAINED_REASON_NONE,
		"a corrected map converts after every rejection and skips a runtime MMIO window outside the snapshot"
	);
	free(virtual_map);
	virtual_map=NULL;
	runtime_fixture loader={0};
	if(check(runtime_fixture_prepare(&loader),"prepare a fresh binding for the loader virtual map")){
		uintn_t loader_key=0;
		if(check(efi_execution_retained_arm(loader.binding,KEXEC_LEVEL_EL1,&loader_key)==EFI_SUCCESS,
			"arm the fresh loader-map binding")){
			efi_execution_retained_cancel(loader.binding);
			efi_retained_state*loader_state=loader.binding->runtime->state;
			loader_state->phase=EFI_RETAINED_PHYSICAL;
			size_t loader_count=0;
			virtual_map=loader_virtual_map_create(loader_state,&loader_count);
			if(check(virtual_map!=NULL,"build independently aligned loader virtual mappings")){
				bool aligned=true;
				for(size_t i=0;i<loader_count;i++)aligned&=
					!(virtual_map[i].virtual_start.uintn&(EFI_RETAINED_PAGE_SIZE-1));
				efi_time time={0};
				efi_time_capabilities capabilities={0};
				efi_status svam=aligned?set_virtual_map(
					loader.domain,loader.binding->runtime,loader_count*sizeof(*virtual_map),sizeof(*virtual_map),1,virtual_map
				):EFI_INVALID_PARAMETER;
				efi_status get_time=svam==EFI_SUCCESS?efi_retained_invoke(
					loader.binding->runtime,EFI_RETAINED_GET_TIME,(uintn_t)&time,(uintn_t)&capabilities,0,0,0
				):EFI_ABORTED;
				efi_status second=svam==EFI_SUCCESS?set_virtual_map(
					loader.domain,loader.binding->runtime,loader_count*sizeof(*virtual_map),sizeof(*virtual_map),1,virtual_map
				):EFI_ABORTED;
				check(aligned&&svam==EFI_SUCCESS&&get_time==EFI_SUCCESS&&time.year>=1900&&
					second==EFI_UNSUPPORTED,
					"a Linux-style loader map publishes SVAM once, calls Runtime GetTime, then rejects a second SVAM");
			}
			free(virtual_map);
			virtual_map=NULL;
		}
	}
	runtime_fixture_release(&loader);
	free(virtual_map);
	virtual_map=NULL;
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
