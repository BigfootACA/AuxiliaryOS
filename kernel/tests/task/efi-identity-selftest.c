/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "efi-identity-test"
#include"../../uefi/execution/arm64/cpu-state-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<errno.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static bool translated(efi_domain*domain,uintn_t address,arm64_stage1_access access){
	efi_arm64_cpu_state*state;
	if(efi_arm64_cpu_begin(domain,&state))return false;
	arm64_stage1_physical_ops operations=efi_arm64_physical_ops;
	operations.read_authorized=efi_arm64_table_read_locked;
	arm64_stage1_translation result={0};
	const arm64_stage1_context context={.level=ARM64_STAGE1_EL1};
	int error=arm64_stage1_translate(&state->translation,&operations,state,address,1,access,&context,&result);
	efi_arm64_cpu_end(state);
	return !error&&result.physical==address;
}

static int identity_selftest(void){
	passed=failed=0;
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL0),*foreign=efi_domain_create(2,EFI_EXECUTION_EL0);
	uintn_t memory[24]={0};
	uint64_t root=0,foreign_root=0;
	size_t tables=0;
	const size_t pages=2U*1024*1024/PAGE_SIZE;
	size_t allocated=0;
	if(!check(domain&&foreign,"create isolated owners for private identity tables"))goto done;
	if(!check(!efi_arm64_cpu_prepare(domain)&&!efi_arm64_cpu_prepare(foreign),"prepare real read-only firmware roots"))goto done;
	if(!check(
		!efi_arm64_cpu_read(domain,ARM64_STAGE1_TTBR0,&root)&&!efi_arm64_cpu_read(foreign,ARM64_STAGE1_TTBR0,&foreign_root),
		"read each Runtime's independent root"
	))goto done;
	for(;allocated<24;allocated++)
		if(efi_domain_allocate_owned(domain,efi_loader_data,pages,VM_READ|VM_WRITE,&memory[allocated])!=EFI_SUCCESS)break;
	if(!check(allocated==24,"add 48 MiB of owned identity mappings in 2 MiB extents"))goto done;
	bool split=true;
	for(size_t extent=0;extent<24;extent++)
		split&=efi_domain_protect_owned(
			domain,memory[extent]+PAGE_SIZE,1,efi_loader_data,VM_READ
		)==EFI_SUCCESS;
	if(!check(split,"split large identity blocks into distinct small-page tables"))goto done;
	check(
		translated(domain,memory[0],ARM64_STAGE1_WRITE)&&
		translated(domain,memory[23]+(pages-1)*PAGE_SIZE,ARM64_STAGE1_READ),
		"map both boundaries across 48 MiB of owned identity mappings"
	);
	efi_arm64_cpu_state*state;
	if(!check(!efi_arm64_cpu_begin(domain,&state),"retain the indexed table snapshot"))goto done;
	tables=state->table_index.count;
	check(state->root==root&&tables>EFI_ARM64_TABLE_CHUNK_PAGES,"growth preserves the root while allocating real additional table pages");
	bool indexed=true,unused=true;
	size_t used=0;
	for(list*node=list_first(state->chunks);node;node=list_next(node)){
		container_val(chunk,node,efi_arm64_table_chunk,node);
		uint64_t base=mm_pinned_phys(chunk->region->memory);
		for(unsigned index=0;index<chunk->used;index++){
			uint64_t address=base+(size_t)index*PAGE_SIZE;
			if(efi_arm64_table_pointer(state,address)!=mm_pinned_data(chunk->region->memory)+(size_t)index*PAGE_SIZE)indexed=false;
		}
		if(chunk->used<EFI_ARM64_TABLE_CHUNK_PAGES&&efi_arm64_table_pointer(state,base+(size_t)chunk->used*PAGE_SIZE))unused=false;
		used+=chunk->used;
	}
	check(indexed&&used==tables,"the grown index resolves every owned used page exactly once");
	check(unused&&!efi_arm64_table_pointer(state,root+1),"unused pages and unaligned keys cannot select private tables");
	check(!efi_arm64_table_pointer(state,foreign_root),"another Runtime's root is absent from the private index");
	uint64_t descriptor=0;
	check(
		efi_arm64_table_read_locked(state,foreign_root,&descriptor,sizeof(descriptor))==EFAULT,
		"physical reader fallback still rejects foreign memory"
	);
	state->sealed=true;
	check(efi_arm64_table_grow(state)==EAGAIN&&state->table_index.count==tables,"sealing refuses growth without changing owned backing");
	state->sealed=false;
	efi_arm64_cpu_end(state);
	uintn_t middle=memory[12]+(pages/2)*PAGE_SIZE;
	check(efi_domain_protect_owned(domain,middle,1,efi_loader_data,VM_READ)==EFI_SUCCESS,"make an existing middle leaf read-only");
	check(
		translated(domain,middle,ARM64_STAGE1_READ)&&!translated(domain,middle,ARM64_STAGE1_WRITE)&&
		translated(domain,middle-PAGE_SIZE,ARM64_STAGE1_WRITE),
		"refresh tightens one leaf while preserving its neighbor"
	);
	check(efi_domain_protect_owned(domain,middle,1,efi_loader_code,VM_READ|VM_EXEC)==EFI_SUCCESS,"publish read-only executable ownership");
	check(translated(domain,middle,ARM64_STAGE1_EXECUTE)&&!translated(domain,middle,ARM64_STAGE1_WRITE),"execute and write permissions remain independent");
	check(efi_domain_protect_owned(domain,middle,1,efi_loader_data,0)==EFI_SUCCESS,"remove access within an existing table branch");
	check(!translated(domain,middle,ARM64_STAGE1_READ)&&translated(domain,memory[0],ARM64_STAGE1_WRITE),"a new hole revokes only its actual leaf");
	check(efi_domain_protect_owned(domain,middle,1,efi_loader_data,VM_READ|VM_WRITE)==EFI_SUCCESS,"refill the hole in retained backing");
	check(translated(domain,middle,ARM64_STAGE1_WRITE)&&!translated(domain,middle,ARM64_STAGE1_EXECUTE),"refill installs current RW/NX rights");
	if(check(!efi_arm64_cpu_begin(domain,&state),"retain refreshed state after protection and hole changes")){
		check(state->root==root&&state->table_index.count==tables,"permission changes and refill reuse the original private tables");
		efi_arm64_cpu_end(state);
	}
done:
	if(domain){
		for(size_t extent=0;extent<allocated;extent++)
			(void)efi_domain_free_owned(domain,memory[extent],pages);
		check(!efi_domain_destroy(domain),"destroy the full identity map and its indexed table ownership");
	}
	if(foreign)(void)efi_domain_destroy(foreign);
	efi_domain_unref(foreign);
	efi_domain_unref(domain);
	log_info("EFI identity table self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_identity,"efi-identity","owned identity table growth, refresh and indexing",identity_selftest,SELFTEST_DEFAULT);
