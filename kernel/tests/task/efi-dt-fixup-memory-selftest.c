#define TAG "efi-dt-fixup-memory-test"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/providers/provider-private.h"
#include"../../uefi/providers/dt-fixup/reservations.h"
#include<efi/protocols/dt_fixup.h>
#include<kernel/core/fdt.h>
#include<kernel/core/sections.h>
#include<kernel/tests/selftest.h>
#include<libfdt.h>

static bool memory_matches_host(void*tree){
	for(int index=0;;index++){
		uint64_t expected_base=0,expected_size=0,actual_base=0,actual_size=0;
		bool expected=fdt_get_memory(fdt_address,index,&expected_base,&expected_size);
		bool actual=fdt_get_memory(tree,index,&actual_base,&actual_size);
		if(expected!=actual||(expected&&(expected_base!=actual_base||expected_size!=actual_size)))
			return false;
		if(!expected)return true;
	}
}

static int dt_fixup_memory_selftest(void){
	const efi_guid guid=EFI_DT_FIXUP_PROTOCOL_GUID;
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	uintn_t handle=0,interface=0,page=0,size=2*PAGE_SIZE;
	void*tree=malloc(size);
	void*before=malloc(size);
	void*host=malloc(PAGE_SIZE);
	uint64_t base=0,length=0;
	int result=EIO;
	if(!domain||!tree||!before||!host||!fdt_get_memory(fdt_address,0,&base,&length)||!length){
		log_error("FAIL: DT memory test requires a host RAM bank");
		goto out;
	}
	if(efi_execution_tables_create(domain)||
		efi_protocol_first(domain,&guid,&handle)!=EFI_SUCCESS||
		efi_protocol_lookup(domain,handle,&guid,&interface)!=EFI_SUCCESS||
		efi_domain_allocate_owned(domain,efi_bs_data,3,VM_READ|VM_WRITE,&page)!=EFI_SUCCESS||
		fdt_create_empty_tree(tree,size)||fdt_setprop_u32(tree,0,"#address-cells",2)||
		fdt_setprop_u32(tree,0,"#size-cells",2)){
		log_error("FAIL: DT memory test cannot prepare the protocol");
		goto out;
	}
	fdt64_t stale[]={cpu_to_fdt64(0),cpu_to_fdt64(PAGE_SIZE)};
	int memory=fdt_add_subnode(tree,0,"memory@0");
	if(memory<0||fdt_setprop_string(tree,memory,"device_type","memory")||
		fdt_setprop(tree,memory,"reg",stale,sizeof(stale))){
		log_error("FAIL: DT memory test cannot prepare the tree");
		goto out;
	}
	stale[0]=cpu_to_fdt64(PAGE_SIZE);
	memory=fdt_add_subnode(tree,0,"memory@1000");
	if(memory<0||fdt_setprop_string(tree,memory,"device_type","memory")||
		fdt_setprop(tree,memory,"reg",stale,sizeof(stale))||fdt_pack(tree)){
		log_error("FAIL: DT memory test cannot prepare the second bank");
		goto out;
	}
	uintn_t short_size=fdt_totalsize(tree),required=0;
	if(mm_copy_to_user(domain->mm,page,&short_size,sizeof(short_size))||
		mm_copy_to_user(domain->mm,page+PAGE_SIZE,tree,short_size))goto out;
	uint64_t args[]={interface,page+PAGE_SIZE,page,EFI_DT_APPLY_FIXUPS};
	if(efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)!=EFI_BUFFER_TOO_SMALL||
		mm_copy_from_user(domain->mm,&required,page,sizeof(required))||required<=short_size||
		mm_copy_from_user(domain->mm,before,page+PAGE_SIZE,short_size)||
		memcmp(before,tree,short_size)){
		log_error("FAIL: DT memory fixup does not negotiate growth atomically");
		goto out;
	}
	if(mm_copy_to_user(domain->mm,page,&size,sizeof(size)))goto out;
	if(efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)!=EFI_SUCCESS||
		mm_copy_from_user(domain->mm,tree,page+PAGE_SIZE,size)||fdt_check_full(tree,size)){
		log_error("FAIL: DT memory test cannot invoke fixup");
		goto out;
	}
	if(!memory_matches_host(tree)){
		log_error("FAIL: DT fixup does not reflect the host RAM banks");
		goto out;
	}
	if(fdt_create_empty_tree(tree,size)||fdt_setprop_u32(tree,0,"#address-cells",1)||
		fdt_setprop_u32(tree,0,"#size-cells",1)||
		mm_copy_to_user(domain->mm,page,&size,sizeof(size))||
		mm_copy_to_user(domain->mm,page+PAGE_SIZE,tree,size)||
		efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)!=EFI_SUCCESS||
		mm_copy_from_user(domain->mm,tree,page+PAGE_SIZE,size)||
		fdt_check_full(tree,size)||!memory_matches_host(tree)){
		log_error("FAIL: DT fixup cannot create one-cell RAM banks");
		goto out;
	}
	if(fdt_create_empty_tree(tree,size)||fdt_setprop_u32(tree,0,"#address-cells",3)||
		fdt_setprop_u32(tree,0,"#size-cells",1)||
		mm_copy_to_user(domain->mm,page+PAGE_SIZE,tree,size)||
		efi_provider_invoke(domain,EFI_PROVIDER_DT_FIXUP,0,args)!=EFI_INVALID_PARAMETER){
		log_error("FAIL: DT fixup accepts unsupported address cells");
		goto out;
	}
	efi_memory_descriptor descriptors[]={
		{.type=efi_conventional_memory,.physical_start.uintn=0x40000000,.pages=16},
		{.type=efi_mmio,.physical_start.uintn=0x45000000,.pages=16},
		{.type=efi_bs_data,.physical_start.uintn=0x50000000,.pages=32},
	};
	efi_boot_mem_map map={.map=descriptors,.map_size=sizeof(descriptors),
		.desc_size=sizeof(descriptors[0])};
	if(fdt_create_empty_tree(host,PAGE_SIZE)||fdt_create_empty_tree(tree,size)||
		fdt_setprop_u32(tree,0,"#address-cells",2)||fdt_setprop_u32(tree,0,"#size-cells",2)){
		log_error("FAIL: DT EFI memory test cannot prepare its fixture");
		goto out;
	}
	uint64_t first_base=0,first_size=0,second_base=0,second_size=0;
	if(dt_fixup_memory(tree,host,&map)!=EFI_SUCCESS||
		!fdt_get_memory(tree,0,&first_base,&first_size)||
		!fdt_get_memory(tree,1,&second_base,&second_size)||
		first_base!=0x40000000||first_size!=16*PAGE_SIZE||
		second_base!=0x50000000||second_size!=32*PAGE_SIZE||
		fdt_get_memory(tree,2,NULL,NULL)){
		log_error("FAIL: DT fixup does not use EFI RAM when host DT omits memory");
		goto out;
	}
	if(fdt_setprop_u32(host,0,"#address-cells",2)||fdt_setprop_u32(host,0,"#size-cells",2)||
		(memory=fdt_add_subnode(host,0,"memory@1000"))<0||
		fdt_setprop_string(host,memory,"device_type","memory")||
		fdt_setprop(host,memory,"reg",stale,sizeof(stale))||
		fdt_create_empty_tree(tree,size)||fdt_setprop_u32(tree,0,"#address-cells",2)||
		fdt_setprop_u32(tree,0,"#size-cells",2)||
		dt_fixup_memory(tree,host,&map)!=EFI_SUCCESS||
		!fdt_get_memory(tree,0,&first_base,&first_size)||first_base!=0x40000000){
		log_error("FAIL: DT fixup does not prefer the EFI memory map");
		goto out;
	}
	descriptors[1].physical_start.uintn=0x40008000;
	if(dt_fixup_memory(tree,host,&map)!=EFI_DEVICE_ERROR){
		log_error("FAIL: DT fixup accepts overlapping EFI memory descriptors");
		goto out;
	}
	descriptors[1].physical_start.uintn=0x45000000;
	map.desc_size=sizeof(descriptors[0])-1;
	if(dt_fixup_memory(tree,host,&map)!=EFI_DEVICE_ERROR){
		log_error("FAIL: DT fixup accepts short EFI memory descriptors");
		goto out;
	}
	map.desc_size=sizeof(descriptors[0]);
	descriptors[0].physical_start.uintn=UINT64_C(0x100000000);
	if(fdt_create_empty_tree(tree,size)||fdt_setprop_u32(tree,0,"#address-cells",1)||
		fdt_setprop_u32(tree,0,"#size-cells",1)||
		dt_fixup_memory(tree,host,&map)!=EFI_UNSUPPORTED){
		log_error("FAIL: DT fixup truncates an unrepresentable RAM address");
		goto out;
	}
	descriptors[0].physical_start.uintn=0x40000001;
	if(dt_fixup_memory(tree,host,&map)!=EFI_DEVICE_ERROR){
		log_error("FAIL: DT fixup accepts an unaligned EFI memory descriptor");
		goto out;
	}
	map.map=NULL;
	if(dt_fixup_memory(tree,host,&map)!=EFI_DEVICE_ERROR){
		log_error("FAIL: DT fixup accepts an invalid EFI memory map");
		goto out;
	}
	log_info("EFI DT memory fixup self test done: 11 passed, 0 failed");
	result=0;
out:
	if(domain){
		if(page)(void)efi_domain_free_owned(domain,page,3);
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	free(tree);
	free(before);
	free(host);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_dt_fixup_memory,"efi-dt-fixup-memory",
	"EFI DT memory fixup",dt_fixup_memory_selftest,SELFTEST_EXPLICIT);
