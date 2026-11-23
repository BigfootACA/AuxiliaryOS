/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-dt-fixup-test"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/providers/provider-private.h"
#include<efi/protocols/dt_fixup.h>
#include<kernel/tests/selftest.h>
#include<libfdt.h>

extern const efi_guid gFdtTableGuid;

static bool page_has_type(efi_domain*domain,uintn_t address,efi_memory_type type){
	size_t count=0;
	uint64_t generation;
	efi_status status=efi_domain_memory_snapshot(domain,NULL,&count,&generation);
	if(status!=EFI_BUFFER_TOO_SMALL||!count||count>SIZE_MAX/sizeof(efi_memory_descriptor))return false;
	efi_memory_descriptor*map=malloc(count*sizeof(*map));
	if(!map)return false;
	status=efi_domain_memory_snapshot(domain,map,&count,&generation);
	bool found=false;
	if(status==EFI_SUCCESS)for(size_t index=0;index<count;index++){
		uintn_t start=map[index].physical_start.uintn;
		if(address>=start&&(address-start)/PAGE_SIZE<map[index].pages){
			found=map[index].type==type;
			break;
		}
	}
	free(map);
	return found;
}

static bool reserved_page(efi_domain*domain,uintn_t address){
	return page_has_type(domain,address,efi_reserved_memory_type);
}

static int dt_fixup_selftest(void){
	const efi_guid guid=EFI_DT_FIXUP_PROTOCOL_GUID;
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!domain)return ENOMEM;
	int result=efi_execution_tables_create(domain);
	uintn_t handle=0,interface=0,page=0,reserved=0,readonly=0,readonly_reserved=0;
	if(!result&&efi_protocol_first(domain,&guid,&handle)!=EFI_SUCCESS)result=ENOENT;
	if(!result&&!handle)result=EIO;
	if(result){
		log_error("FAIL: Runtime does not publish the EFI DT fixup protocol");
		goto out;
	}
	if(efi_protocol_lookup(domain,handle,&guid,&interface)!=EFI_SUCCESS||!interface||
		efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&page)!=EFI_SUCCESS){
		result=EIO;
		goto out;
	}
	efi_dt_fixup_protocol protocol;
	uint8_t tree[512]={0};
	uintn_t size=sizeof(tree);
	uint64_t args[]={interface,page+512,page,EFI_DT_APPLY_FIXUPS|EFI_DT_RESERVE_MEMORY};
	if(mm_copy_from_user(domain->mm,&protocol,interface,sizeof(protocol))||
		protocol.revision!=EFI_DT_FIXUP_PROTOCOL_REVISION||!protocol.fixup||
		fdt_create_empty_tree(tree,sizeof(tree))||fdt_pack(tree)||
		mm_copy_to_user(domain->mm,page,&size,sizeof(size))||
		mm_copy_to_user(domain->mm,page+512,tree,sizeof(tree))){
		result=EIO;
		goto out;
	}
	if(efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)!=EFI_SUCCESS){
		log_error("FAIL: DT fixup cannot process a valid tree without reservations");
		result=EIO;
		goto out;
	}
	if(efi_domain_allocate_pages(domain,allocate_any_pages,efi_bs_data,1,&readonly_reserved)!=EFI_SUCCESS||
		fdt_create_empty_tree(tree,sizeof(tree))||
		fdt_add_mem_rsv(tree,readonly_reserved,PAGE_SIZE)||fdt_pack(tree)||
		efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&readonly)!=EFI_SUCCESS||
		mm_copy_to_user(domain->mm,readonly,tree,sizeof(tree))||
		efi_domain_protect_owned(domain,readonly,1,efi_bs_data,VM_READ)!=EFI_SUCCESS||
		mm_copy_to_user(domain->mm,page,&size,sizeof(size))){
		log_error("FAIL: DT test cannot prepare a readonly tree");
		result=EIO;
		goto out;
	}
	args[1]=readonly;
	args[3]=EFI_DT_RESERVE_MEMORY;
	if(efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)!=EFI_SUCCESS||
		!reserved_page(domain,readonly_reserved)){
		log_error("FAIL: DT fixup rejects readonly reservation input");
		result=EIO;
		goto out;
	}
	args[3]=EFI_DT_APPLY_FIXUPS;
	if(efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)!=EFI_INVALID_PARAMETER){
		log_error("FAIL: DT fixup writes to a readonly tree");
		result=EIO;
		goto out;
	}
	args[1]=page+512;
	args[3]=EFI_DT_APPLY_FIXUPS|EFI_DT_RESERVE_MEMORY;
	if(fdt_create_empty_tree(tree,sizeof(tree))||fdt_pack(tree)){
		result=EIO;
		goto out;
	}
	uintn_t short_size=sizeof(struct fdt_header),required=0;
	if(mm_copy_to_user(domain->mm,page,&short_size,sizeof(short_size))||
		efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)!=EFI_BUFFER_TOO_SMALL||
		mm_copy_from_user(domain->mm,&required,page,sizeof(required))||
		required<fdt_totalsize(tree)){
		log_error("FAIL: DT fixup does not report the required buffer size");
		result=EIO;
		goto out;
	}
	if(mm_copy_to_user(domain->mm,page,&size,sizeof(size))){
		result=EIO;
		goto out;
	}
	uintn_t table_page=0,installed=0;
	if(efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&table_page)!=EFI_SUCCESS||
		mm_copy_to_user(domain->mm,table_page,tree,sizeof(tree))){
		result=EIO;
		goto out;
	}
	args[1]=table_page;
	args[3]=EFI_DT_INSTALL_TABLE;
	if(efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)!=EFI_SUCCESS){
		log_error("FAIL: DT fixup rejects install-table-only action");
		result=EIO;
		goto out;
	}
	mutex_lock_uninterruptible(&domain->lock);
	for(size_t index=0;index<domain->configuration_count;index++)
		if(!memcmp(&domain->configuration_guids[index],&gFdtTableGuid,sizeof(gFdtTableGuid)))
			installed=domain->configuration_addresses[index];
	mutex_unlock(&domain->lock);
	struct fdt_header installed_header;
	if(!installed||mm_copy_from_user(domain->mm,&installed_header,installed,sizeof(installed_header))||
		fdt32_to_cpu(installed_header.magic)!=FDT_MAGIC){
		log_error("FAIL: DT fixup does not publish a valid configuration table");
		result=EIO;
		goto out;
	}
	args[1]=page+512;
	args[3]=0;
	if(efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)!=EFI_INVALID_PARAMETER){
		log_error("FAIL: DT fixup accepts zero flags");
		result=EIO;
		goto out;
	}
	args[3]=EFI_DT_APPLY_FIXUPS;
	args[0]=0;
	if(efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)!=EFI_INVALID_PARAMETER){
		log_error("FAIL: DT fixup accepts an invalid protocol instance");
		result=EIO;
		goto out;
	}
	uint32_t marker=0x5a5a963c,observed=0;
	if(efi_domain_allocate_pages(domain,allocate_any_pages,efi_bs_data,1,&reserved)!=EFI_SUCCESS||
		mm_copy_to_user(domain->mm,reserved,&marker,sizeof(marker))||
		fdt_create_empty_tree(tree,sizeof(tree))||fdt_add_mem_rsv(tree,reserved,PAGE_SIZE)||
		fdt_pack(tree)||mm_copy_to_user(domain->mm,page+512,tree,sizeof(tree))||
		mm_copy_to_user(domain->mm,page,&size,sizeof(size))){
		result=EIO;
		goto out;
	}
	args[0]=interface;
	args[3]=EFI_DT_RESERVE_MEMORY;
	efi_status reserve_status=efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args);
	int observed_status=mm_copy_from_user(domain->mm,&observed,reserved,sizeof(observed));
	bool reserved_type=reserved_page(domain,reserved);
	if(reserve_status!=EFI_SUCCESS||observed_status||observed!=marker||!reserved_type){
		log_error("FAIL: DT reservation status=%zx copy=%d value=%08x type=%d",
			  reserve_status,observed_status,observed,reserved_type);
		log_error("FAIL: DT reservation does not preserve data and reserve the page");
		result=EIO;
		goto out;
	}
	if(efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)!=EFI_SUCCESS||
		efi_domain_free_pages(domain,reserved,1)!=EFI_NOT_FOUND){
		log_error("FAIL: DT reserved pages can be released or cannot be reserved again");
		result=EIO;
		goto out;
	}
	uintn_t node_page=0;
	if(efi_domain_allocate_pages(domain,allocate_any_pages,efi_bs_data,1,&node_page)!=EFI_SUCCESS||
		fdt_create_empty_tree(tree,sizeof(tree))||
		fdt_setprop_u32(tree,0,"#address-cells",2)||
		fdt_setprop_u32(tree,0,"#size-cells",2)){
		result=EIO;
		goto out;
	}
	int parent=fdt_add_subnode(tree,0,"reserved-memory");
	if(parent<0||fdt_setprop_u32(tree,parent,"#address-cells",2)||
		fdt_setprop_u32(tree,parent,"#size-cells",2)||
		fdt_setprop(tree,parent,"ranges",NULL,0)){
		result=EIO;
		goto out;
	}
	int node=fdt_add_subnode(tree,parent,"test-reservation");
	fdt64_t reg[]={cpu_to_fdt64(node_page),cpu_to_fdt64(PAGE_SIZE)};
	if(node<0||fdt_setprop(tree,node,"reg",reg,sizeof(reg))||
		fdt_setprop(tree,node,"no-map",NULL,0)){
		result=EIO;
		goto out;
	}
	int disabled=fdt_add_subnode(tree,parent,"disabled-reservation");
	fdt64_t foreign[]={cpu_to_fdt64(0),cpu_to_fdt64(PAGE_SIZE)};
	if(disabled<0||fdt_setprop(tree,disabled,"reg",foreign,sizeof(foreign))||
		fdt_setprop_string(tree,disabled,"status","disabled")||fdt_pack(tree)||
		mm_copy_to_user(domain->mm,page+512,tree,sizeof(tree))||
		mm_copy_to_user(domain->mm,page,&size,sizeof(size))){
		result=EIO;
		goto out;
	}
	if(efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)!=EFI_SUCCESS||
		!reserved_page(domain,node_page)){
		log_error("FAIL: DT reserved-memory no-map node is not reserved");
		result=EIO;
		goto out;
	}
	uintn_t rollback_page=0,protected_page=0,guest_runtime=0;
	if(efi_domain_allocate_pages(domain,allocate_any_pages,efi_bs_data,1,&rollback_page)!=EFI_SUCCESS||
		efi_domain_allocate_owned(domain,efi_rs_data,1,VM_READ|VM_WRITE,&protected_page)!=EFI_SUCCESS||
		efi_domain_allocate_pages(domain,allocate_any_pages,efi_rs_data,1,&guest_runtime)!=EFI_SUCCESS||
		fdt_create_empty_tree(tree,sizeof(tree))||
		fdt_add_mem_rsv(tree,rollback_page,PAGE_SIZE)||
		fdt_add_mem_rsv(tree,guest_runtime,PAGE_SIZE)||fdt_pack(tree)||
		mm_copy_to_user(domain->mm,page+512,tree,sizeof(tree))||
		mm_copy_to_user(domain->mm,page,&size,sizeof(size))){
		result=EIO;
		goto out;
	}
	if(efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)==EFI_SUCCESS||
		reserved_page(domain,rollback_page)||
		!page_has_type(domain,guest_runtime,efi_rs_data)){
		log_error("FAIL: DT reservation changes protected memory or leaves a partial change");
		result=EIO;
		goto out;
	}
	if(fdt_create_empty_tree(tree,sizeof(tree))||fdt_add_mem_rsv(tree,protected_page,PAGE_SIZE)||
		fdt_pack(tree)||mm_copy_to_user(domain->mm,page+512,tree,sizeof(tree))||
		mm_copy_to_user(domain->mm,page,&size,sizeof(size))||
		efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)==EFI_SUCCESS||
		!page_has_type(domain,protected_page,efi_rs_data)||
		efi_domain_free_pages(domain,rollback_page,1)!=EFI_SUCCESS||
		efi_domain_free_pages(domain,guest_runtime,1)!=EFI_SUCCESS){
		log_error("FAIL: DT reservation changes provider-owned runtime memory");
		result=EIO;
		goto out;
	}
	args[3]=EFI_DT_RESERVE_MEMORY|EFI_DT_INSTALL_TABLE;
	if(efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)==EFI_SUCCESS){
		log_error("FAIL: DT table installation accepts a protected reservation");
		result=EIO;
		goto out;
	}
	uintn_t after_failure=0;
	mutex_lock_uninterruptible(&domain->lock);
	for(size_t index=0;index<domain->configuration_count;index++)
		if(!memcmp(&domain->configuration_guids[index],&gFdtTableGuid,sizeof(gFdtTableGuid)))
			after_failure=domain->configuration_addresses[index];
	mutex_unlock(&domain->lock);
	if(after_failure!=installed){
		log_error("FAIL: failed DT reservation changed the configuration table");
		result=EIO;
		goto out;
	}
	uintn_t atomic_page=0;
	if(efi_domain_allocate_pages(domain,allocate_any_pages,efi_bs_data,1,&atomic_page)!=EFI_SUCCESS||
		fdt_create_empty_tree(tree,sizeof(tree))||fdt_add_mem_rsv(tree,atomic_page,PAGE_SIZE)||
		fdt_pack(tree)||mm_copy_to_user(domain->mm,page+512,tree,sizeof(tree))){
		result=EIO;
		goto out;
	}
	uintn_t view=domain->configuration_view;
	size_t view_count=domain->configuration_view_count;
	bool updated=true;
	for(size_t attempt=0;attempt<128;attempt++){
		if(efi_configuration_install(domain,&gFdtTableGuid,table_page)!=EFI_SUCCESS){
			updated=false;
			break;
		}
	}
	if(!updated||domain->configuration_view!=view||domain->configuration_view_count!=view_count){
		log_error("FAIL: repeated DT table replacement reallocates its configuration view");
		result=EIO;
		goto out;
	}
	args[3]=EFI_DT_RESERVE_MEMORY|EFI_DT_INSTALL_TABLE;
	if(efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)!=EFI_SUCCESS||
		!reserved_page(domain,atomic_page)){
		log_error("FAIL: DT table installation does not reserve memory after replacements");
		result=EIO;
		goto out;
	}
	tree[0]=0;
	if(mm_copy_to_user(domain->mm,page+512,tree,sizeof(tree))||
		efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)!=EFI_INVALID_PARAMETER){
		log_error("FAIL: DT fixup accepts a malformed tree");
		result=EIO;
		goto out;
	}
	log_info("EFI DT fixup self test done: 16 passed, 0 failed");
out:
	if(readonly)(void)efi_domain_free_owned(domain,readonly,1);
	if(page)(void)efi_domain_free_owned(domain,page,1);
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_dt_fixup,"efi-dt-fixup","EFI device tree fixup protocol",dt_fixup_selftest,SELFTEST_EXPLICIT);
