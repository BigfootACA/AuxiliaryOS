/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-binding-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include"../../uefi/execution/retained-binding-private.h"

static unsigned passed,failed;

static bool check(bool condition,const char*description){
	if(condition)passed++;
	else failed++,log_error("FAIL: %s",description);
	return condition;
}

typedef struct binding_map_check{
	uintn_t addresses[3];
	unsigned found;
}binding_map_check;

static int check_descriptor(const efi_memory_descriptor*descriptor,size_t index,void*context){
	(void)index;
	binding_map_check*map=context;
	for(unsigned i=0;i<ARRAY_SIZE(map->addresses);i++){
		uintn_t start=descriptor->physical_start.uintn;
		if(map->addresses[i]<start||map->addresses[i]-start>=descriptor->pages*PAGE_SIZE)continue;
		bool valid=(descriptor->attribute&EFI_MEMORY_RUNTIME)!=0;
		if(i==0)valid=valid&&descriptor->type==efi_rs_code&&(descriptor->attribute&EFI_MEMORY_RO)&&!(descriptor->attribute&EFI_MEMORY_XP);
		if(i==1)valid=valid&&descriptor->type==efi_rs_code&&!(descriptor->attribute&(EFI_MEMORY_RO|EFI_MEMORY_XP));
		if(i==2)valid=valid&&descriptor->type==efi_rs_data&&(descriptor->attribute&EFI_MEMORY_XP)&&!(descriptor->attribute&EFI_MEMORY_RO);
		if(valid)map->found|=BIT(i);
	}
	return 0;
}

static int binding_selftest(void){
	passed=failed=0;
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
	binding_map_check map={.addresses={mm_pinned_phys(binding->runtime->code),mm_pinned_phys(binding->runtime->thunks),mm_pinned_phys(binding->runtime->data)}};
	size_t count=0;
	uintn_t key=0;
	check(
		efi_domain_walk_memory_map(domain,check_descriptor,&map,&count,&key)==EFI_SUCCESS&&map.found==BITMASK(3),
		"the true physical memory map exports RX code, writable executable thunks and non-executable state"
	);
	check(
		efi_execution_retained_arm(binding,(kexec_execution_level)0,&key)==EFI_INVALID_PARAMETER,
		"an invalid destination level cannot arm or mutate retained service state"
	);
	check(
		efi_execution_retained_arm(binding,KEXEC_LEVEL_EL1,&key)==EFI_SUCCESS,
		"capture real tables and retained variables without replacing live service entries"
	);
	check(binding->runtime->state->clock.counter_source==EFI_CLOCK_VIRTUAL_COUNTER,"EL1 handoff retains its existing virtual counter domain");
	check(
		!mm_copy_from_user(domain->mm,after,original_stub,sizeof(after))&&!memcmp(instructions,after,sizeof(after)),
		"preparing and arming leave cached live SVC entry instructions intact"
	);
	efi_execution_retained_cancel(binding);
	check(
		binding->phase==EFI_RETAINED_BINDING_PREPARED&&binding->runtime->state->phase==EFI_RETAINED_PREPARED,
		"cancellation preserves the callable pre-handoff environment"
	);
	efi_execution_tables*tables=(void*)mm_phys_to_virt(domain->tables);
	efi_get_time saved=tables->runtime.get_time;
	tables->runtime.get_time=(void*)UINT64_C(0xdeadbeef);
	check(efi_execution_retained_arm(binding,KEXEC_LEVEL_EL1,&key)==EFI_NO_MAPPING,"reject a caller-patched function outside retained executable memory");
	tables->runtime.get_time=saved;
	check(efi_execution_retained_arm(binding,KEXEC_LEVEL_EL1,&key)==EFI_SUCCESS,"a corrected public table can reuse its existing prepared resources");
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
