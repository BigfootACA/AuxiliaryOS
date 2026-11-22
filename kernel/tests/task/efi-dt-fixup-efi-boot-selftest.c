#define TAG "efi-dt-fixup-efi-boot-test"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/providers/provider-private.h"
#include"../../uefi/providers/dt-fixup/reservations.h"
#include<efi/protocols/dt_fixup.h>
#include<kernel/core/fdt.h>
#include<kernel/tests/selftest.h>
#include<libfdt.h>

static bool ram_type(efi_memory_type type){
	switch(type){
		case efi_loader_code:case efi_loader_data:
		case efi_bs_code:case efi_bs_data:case efi_conventional_memory:
		case efi_rs_code:case efi_rs_data:
		case efi_acpi_reclaim_memory:case efi_acpi_memory_nvs:return true;
		default:return false;
	}
}

static int dt_fixup_efi_boot_selftest(void){
	const efi_guid guid=EFI_DT_FIXUP_PROTOCOL_GUID;
	efi_domain*domain=NULL;
	uintn_t handle=0,interface=0,page=0,size=16*PAGE_SIZE;
	void*tree=malloc(size);
	int result=EIO,index=0;
	if(!tree||!efi_rt.map.map||efi_rt.map.desc_size<sizeof(efi_memory_descriptor)||
		!efi_rt.map.map_size||efi_rt.map.map_size%efi_rt.map.desc_size){
		log_error("FAIL: EFI boot memory map unavailable");
		goto out;
	}
	domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!domain||efi_execution_tables_create(domain)||
		efi_protocol_first(domain,&guid,&handle)!=EFI_SUCCESS||
		efi_protocol_lookup(domain,handle,&guid,&interface)!=EFI_SUCCESS||
		efi_domain_allocate_owned(domain,efi_bs_data,17,VM_READ|VM_WRITE,&page)!=EFI_SUCCESS||
		fdt_create_empty_tree(tree,size)||fdt_setprop_u32(tree,0,"#address-cells",2)||
		fdt_setprop_u32(tree,0,"#size-cells",2)||
		mm_copy_to_user(domain->mm,page,&size,sizeof(size))||
		mm_copy_to_user(domain->mm,page+PAGE_SIZE,tree,size)){
		log_error("FAIL: EFI boot DT test setup");
		goto out;
	}
	uint64_t args[]={interface,page+PAGE_SIZE,page,EFI_DT_APPLY_FIXUPS};
	if(efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)!=EFI_SUCCESS||
		mm_copy_from_user(domain->mm,tree,page+PAGE_SIZE,size)||fdt_check_full(tree,size)){
		log_error("FAIL: DT fixup failed with EFI boot memory map");
		goto out;
	}
	efi_memory_descriptor*entry;
	FOREACH_MAP(entry,&efi_rt.map){
		if(!entry->pages||!ram_type(entry->type))continue;
		uint64_t base=0,length=0;
		if(!fdt_get_memory(tree,index++,&base,&length)||
			base!=entry->physical_start.uintn||length!=entry->pages*PAGE_SIZE){
			log_error("FAIL: DT RAM differs from EFI boot memory map");
			goto out;
		}
	}
	if(!index||fdt_get_memory(tree,index,NULL,NULL)){
		log_error("FAIL: DT RAM contains missing or extra EFI descriptors");
		goto out;
	}
	log_info("EFI DT boot memory self test done: 1 passed, 0 failed (%d banks)",index);
	result=0;
out:
	if(domain){
		if(page)(void)efi_domain_free_owned(domain,page,17);
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	free(tree);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_dt_fixup_efi_boot,"efi-dt-fixup-efi-boot",
	"EFI DT boot memory fixup",dt_fixup_efi_boot_selftest,SELFTEST_EXPLICIT);
