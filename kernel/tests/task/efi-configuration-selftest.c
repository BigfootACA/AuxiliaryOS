/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-config-test"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/domain/memory-arena.h"
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/firmware/smbios.h>
#include<kernel/core/reset-handoff.h>
#include<kernel/mm/unusable.h>
#include<kernel/tests/selftest.h>
#include<efi/guids/runtime_properties.h>
#include<efi/guids/memory_attributes.h>
#include<efi/guids/debug_image_info.h>

static unsigned passed,failed;

static int absent_reset_snapshot(reset_handoff_state*state){
	state->conduit=RESET_HANDOFF_UNAVAILABLE;
	return 0;
}

static reset_handoff_provider absent_reset_provider={
	.name="efi-config-absent-reset",
	.snapshot=absent_reset_snapshot,
};

static bool check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
	return success;
}

static efi_status efiapi table_stall(uintn_t usec){
	(void)usec;
	return EFI_SUCCESS;
}

static unsigned console_calls;
static efi_status efiapi table_output(efi_simple_text_output_protocol*output,char16*text){
	(void)output;(void)text;
	console_calls++;
	return EFI_SUCCESS;
}

static void configuration_tables(efi_domain*domain){
	const efi_guid rt_guid=EFI_RT_PROPERTIES_TABLE_GUID;
	const efi_guid memory_guid=EFI_MEMORY_ATTRIBUTES_TABLE_GUID;
	const efi_guid debug_guid=EFI_DEBUG_IMAGE_INFO_TABLE_GUID;
	efi_execution_tables*tables=(void*)mm_phys_to_virt(domain->tables);
	efi_configuration_table*configuration=(void*)mm_phys_to_virt((uintn_t)tables->system.cfg_table);
	size_t count=tables->system.entries;
	bool rt=false,memory=false,debug=false;
	for(size_t i=0;i<count;i++){
		if(!memcmp(&configuration[i].guid,&rt_guid,sizeof(rt_guid))){
			efi_rt_properties_table value={0};
			reset_handoff_state reset={0};
			bool reset_supported=!reset_handoff_capture(&reset)&&efi_configuration_reset_supported(&reset);
			uint32_t expected=EFI_RT_SUPPORTED_GET_TIME|EFI_RT_SUPPORTED_SET_TIME|EFI_RT_SUPPORTED_GET_VARIABLE|
				EFI_RT_SUPPORTED_GET_NEXT_VARIABLE_NAME|EFI_RT_SUPPORTED_GET_NEXT_HIGH_MONOTONIC_COUNT|
				EFI_RT_SUPPORTED_QUERY_VARIABLE_INFO;
			if(reset_supported)expected|=EFI_RT_SUPPORTED_RESET_SYSTEM;
			check(!mm_copy_from_user(domain->mm,&value,(uintn_t)configuration[i].table,sizeof(value))&&
				value.version==EFI_RT_PROPERTIES_TABLE_VERSION&&value.length==sizeof(value),"publish runtime properties table");
			check(!(value.runtime_services_supported&(EFI_RT_SUPPORTED_SET_VIRTUAL_ADDRESS_MAP|
				EFI_RT_SUPPORTED_CONVERT_POINTER|(!reset_supported?EFI_RT_SUPPORTED_RESET_SYSTEM:0)|
				EFI_RT_SUPPORTED_UPDATE_CAPSULE|EFI_RT_SUPPORTED_QUERY_CAPSULE_CAPABILITIES))&&
				value.runtime_services_supported==expected,
				"advertise only callable runtime services");
			rt=true;
		}else if(!memcmp(&configuration[i].guid,&memory_guid,sizeof(memory_guid))){
			efi_memory_attributes_table value={0};
			bool copied=!mm_copy_from_user(domain->mm,&value,(uintn_t)configuration[i].table,sizeof(value));
			check(copied&&value.version==EFI_MEMORY_ATTRIBUTES_TABLE_VERSION&&
				value.descriptor_size==sizeof(efi_memory_descriptor),"publish memory attributes table");
			if(copied&&value.entry_count&&value.entry_count<=domain->pages){
				size_t bytes=value.entry_count*sizeof(efi_memory_descriptor);
				efi_memory_descriptor*descriptors=malloc(bytes);
				bool valid=descriptors&&!mm_copy_from_user(
					domain->mm,descriptors,(uintn_t)configuration[i].table+sizeof(value),bytes
				);
				for(size_t j=0;valid&&j<value.entry_count;j++)valid=
					(descriptors[j].type==efi_rs_code||descriptors[j].type==efi_rs_data)&&
					(descriptors[j].attribute&EFI_MEMORY_RUNTIME)&&
					!(descriptors[j].attribute&~(EFI_MEMORY_RO|EFI_MEMORY_XP|EFI_MEMORY_RUNTIME));
				check(valid,"memory attributes describe only runtime code and data");
				free(descriptors);
			}else check(false,"memory attributes include runtime descriptors");
			memory=true;
		}else if(!memcmp(&configuration[i].guid,&debug_guid,sizeof(debug_guid))){
			efi_debug_image_info_table_header value={0};
			check(!mm_copy_from_user(domain->mm,&value,(uintn_t)configuration[i].table,sizeof(value))&&
				value.update_status==0&&value.table_size==0,"publish empty debug image info table");
			debug=true;
		}
	}
	check(rt&&memory&&debug,"publish all P0 configuration tables");
}

static void reset_configuration_tests(void){
	reset_handoff_state absent={0};
	reset_handoff_state partial={.conduit=RESET_HANDOFF_SMC,.cold=1,.power_off=0};
	reset_handoff_state present={.conduit=RESET_HANDOFF_HVC,.cold=1,.power_off=1};
	reset_handoff_state invalid={.conduit=(reset_handoff_conduit)99,.cold=1,.power_off=1};
	check(!efi_configuration_reset_supported(&absent),
		"an absent reset conduit does not advertise RESET_SYSTEM");
	check(!efi_configuration_reset_supported(&partial),
		"an incomplete reset conduit does not advertise RESET_SYSTEM");
	check(efi_configuration_reset_supported(&present),
		"a complete reset conduit advertises RESET_SYSTEM");
	check(!efi_configuration_reset_supported(&invalid),
		"an unknown reset conduit does not advertise RESET_SYSTEM");
}

static void reset_configuration_publication_test(void){
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	bool registered=!reset_handoff_register(&absent_reset_provider);
	check(registered,"install an absent reset provider for configuration publication");
	if(registered&&domain){
		check(!efi_execution_tables_create(domain),
			"publish runtime properties with an absent reset provider");
		if(domain->tables){
			efi_execution_tables*tables=(void*)mm_phys_to_virt(domain->tables);
			const efi_guid guid=EFI_RT_PROPERTIES_TABLE_GUID;
			for(size_t i=0;i<tables->system.entries;i++)if(!memcmp(&tables->configuration[i].guid,&guid,sizeof(guid))){
				efi_rt_properties_table value={0};
				check(!mm_copy_from_user(domain->mm,&value,(uintn_t)tables->configuration[i].table,sizeof(value))&&
					!(value.runtime_services_supported&EFI_RT_SUPPORTED_RESET_SYSTEM),
					"an absent reset provider omits RESET_SYSTEM from the published table");
				break;
			}
		}
	}
	if(registered)check(!reset_handoff_unregister(&absent_reset_provider),
		"remove the absent reset provider after configuration publication");
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
}
static void entry_table_tests(void){
	efi_system_table system={.header={.sign=EFI_SYSTEM_TABLE_SIGNATURE,
		.revision=EFI_SPECIFICATION_VERSION,.header_size=sizeof(system)},
		.con_stdout=(void*)(uintptr_t)1U};
	efi_boot_services boot={.header={.sign=EFI_BOOT_SERVICES_SIGNATURE,
		.revision=EFI_SPECIFICATION_VERSION,.header_size=sizeof(boot)}};
	efi_runtime_services runtime={.header={.sign=EFI_RUNTIME_SERVICES_SIGNATURE,
		.revision=EFI_SPECIFICATION_VERSION,.header_size=sizeof(runtime)}};
	efi_simple_text_output_protocol console={.output_string=table_output};
	console_calls=0;
	check(efi_validate_boot_tables(NULL)==efi_invalid_parameter,"reject absent system table without console");
	system.header.sign=0;
	check(efi_validate_boot_tables(&system)==efi_invalid_parameter,"reject signature with poisoned console");
	system.header.sign=EFI_SYSTEM_TABLE_SIGNATURE,system.header.header_size--;
	check(efi_validate_boot_tables(&system)==efi_invalid_parameter,"reject size with poisoned console");
	system.header.header_size=sizeof(system),system.header.revision=0;
	check(efi_validate_boot_tables(&system)==efi_invalid_parameter,"reject revision with poisoned console");
	system.header.revision=EFI_SPECIFICATION_VERSION;
	system.header.crc32=crc32(&system,sizeof(system))^1U;
	check(efi_validate_boot_tables(&system)==efi_invalid_parameter&&!console_calls,
		"reject checksum with poisoned console without calling firmware");
	system.con_stdout=&console;
	system.header.crc32=0,system.header.crc32=crc32(&system,sizeof(system));
	check(efi_validate_boot_tables(&system)==efi_invalid_parameter&&console_calls==1U,
		"diagnose invalid boot services only through a validated system table");
	system.boot_services=&boot;
	system.header.crc32=0,system.header.crc32=crc32(&system,sizeof(system));
	check(efi_validate_boot_tables(&system)==efi_invalid_parameter&&console_calls==2U,
		"diagnose invalid runtime services through a validated system table");
	runtime.header.crc32=crc32(&runtime,sizeof(runtime));
	system.runtime_services=&runtime;
	system.header.crc32=0,system.header.crc32=crc32(&system,sizeof(system));
	check(efi_validate_boot_tables(&system)==EFI_SUCCESS&&console_calls==2U,
		"accept validated boot tables without diagnostic calls");
}

static void boot_table_tests(void){
	efi_boot_services table={.header={
		.sign=EFI_BOOT_SERVICES_SIGNATURE,.revision=EFI_SPECIFICATION_VERSION,
		.header_size=sizeof(table),
	}};
	table.header.crc32=crc32(&table,sizeof(table));
	check(efi_check_bs(&table),"accept a valid boot-services table");
	table.stall=table_stall;
	check(efi_check_bs(&table),"firmware service hooks can leave a stale boot-services CRC");
	table.header.sign=0;
	check(!efi_check_bs(&table),"reject a boot-services table with the wrong signature");
	table.header.sign=EFI_BOOT_SERVICES_SIGNATURE;
	table.header.header_size--;
	check(!efi_check_bs(&table),"reject a truncated boot-services table");
	table.header.header_size=sizeof(table);
	table.header.revision=0;
	check(!efi_check_bs(&table)&&!efi_check_bs(NULL),"reject invalid boot-services revisions and absent tables");
}

static uintn_t config_address(efi_domain*domain,const efi_guid*guid){
	efi_execution_tables*tables=(void*)mm_phys_to_virt(domain->tables);
	efi_configuration_table*configuration=(void*)mm_phys_to_virt((uintn_t)tables->system.cfg_table);
	for(size_t i=0;i<tables->system.entries;i++)if(!memcmp(&configuration[i].guid,guid,sizeof(*guid)))
		return (uintn_t)configuration[i].table;
	return 0;
}

static bool attributes_boot_data(efi_domain*domain){
	efi_arena_view view;
	if(!efi_arena_find_locked(domain,domain->memory_attributes_table,&view))return false;
	size_t first=(domain->memory_attributes_table-mm_pinned_phys(view.memory))/PAGE_SIZE;
	for(size_t page=0;page<domain->memory_attributes_pages;page++){
		efi_page_record*record=efi_arena_record(&view,first+page);
		if(record->source!=EFI_ALLOCATION_OWNED||record->type!=efi_bs_data)return false;
	}
	return true;
}

static bool attributes_separate(efi_domain*domain){
	efi_memory_attributes_table*table=(void*)mm_phys_to_virt(domain->memory_attributes_table);
	uintn_t first=domain->memory_attributes_table,end=first+domain->memory_attributes_pages*PAGE_SIZE;
	for(size_t index=0;index<table->entry_count;index++){
		efi_memory_descriptor descriptor;
		memcpy(&descriptor,(uint8_t*)(table+1)+index*table->descriptor_size,sizeof(descriptor));
		uintn_t start=descriptor.physical_start.uintn,last=start+descriptor.pages*PAGE_SIZE;
		if(first<last&&start<end)return false;
	}
	return true;
}

static void memory_attributes_tests(efi_domain*domain,efi_domain*other){
	const efi_guid guid=EFI_MEMORY_ATTRIBUTES_TABLE_GUID;
	uintn_t allocation=0,foreign=0,growth=0,boot=0;
	if(!check(efi_domain_allocate_owned(domain,efi_rs_data,3,VM_READ|VM_WRITE,&allocation)==EFI_SUCCESS,
		"allocate new runtime descriptors after table publication"))return;
	check(efi_domain_protect_owned(domain,allocation+PAGE_SIZE,1,efi_rs_data,VM_READ)==EFI_SUCCESS,
		"split a runtime descriptor by page protection");
	check(efi_domain_allocate_owned(other,efi_rs_code,1,VM_READ|VM_EXEC,&foreign)==EFI_SUCCESS,
		"change a separate Runtime memory generation");
	check(efi_configuration_refresh_memory_attributes(domain)==EFI_SUCCESS&&
		domain->memory_attributes_generation==domain->memory_generation,
		"refresh attributes against one locked stable generation");
	efi_memory_attributes_table*table=(void*)mm_phys_to_virt(config_address(domain,&guid));
	mutex_lock_uninterruptible(&domain->lock);
	check(attributes_boot_data(domain),"memory attributes metadata remains boot-services data outside runtime mappings");
	check(attributes_separate(domain),"runtime attribute ranges never describe the table being consumed");
	mutex_unlock(&domain->lock);
	size_t count=domain->pages+64;
	efi_memory_descriptor*map=calloc(count,sizeof(*map));
	uint64_t generation;
	if(!check(map&&efi_domain_memory_snapshot(domain,map,&count,&generation)==EFI_SUCCESS,
		"snapshot the generation used by memory attributes")){free(map);goto done;}
	size_t matched=0;
	uintn_t last=0;
	bool valid=table->descriptor_size==sizeof(*map)&&table->entry_count<=count;
	for(size_t index=0;valid&&index<count;index++){
		if(map[index].type!=efi_rs_code&&map[index].type!=efi_rs_data)continue;
		if(matched>=table->entry_count){valid=false;break;}
		efi_memory_descriptor descriptor;
		memcpy(&descriptor,(uint8_t*)(table+1)+matched*table->descriptor_size,sizeof(descriptor));
		valid=descriptor.type==map[index].type&&descriptor.physical_start.uintn==map[index].physical_start.uintn&&
			descriptor.pages==map[index].pages&&descriptor.pages&&!(descriptor.physical_start.uintn%PAGE_SIZE)&&
			descriptor.physical_start.uintn>=last&&descriptor.pages<=(UINTN_MAX-descriptor.physical_start.uintn)/PAGE_SIZE&&
			descriptor.attribute==(map[index].attribute&(EFI_MEMORY_RO|EFI_MEMORY_XP|EFI_MEMORY_RUNTIME));
		last=descriptor.physical_start.uintn+descriptor.pages*PAGE_SIZE;
		matched++;
	}
	check(valid&&matched==table->entry_count&&generation==domain->memory_attributes_generation,
		"descriptor stride count physical ranges and protection match the stable snapshot exactly");
	uint64_t before=domain->memory_generation;
	check(efi_configuration_refresh_memory_attributes(domain)==EFI_SUCCESS&&domain->memory_generation==before,
		"refresh without map changes neither allocates nor invalidates GetMemoryMap keys");
	free(map);
	uintn_t previous_table=domain->memory_attributes_table;
	size_t previous_pages=domain->memory_attributes_pages;
	uint32_t previous_count=table->entry_count;
	if(check(efi_domain_allocate_owned(domain,efi_bs_data,160,VM_READ|VM_WRITE,&boot)==EFI_SUCCESS,
		"fragment boot-services storage after publishing runtime attributes")){
		bool protected=true;
		for(size_t index=0;index<160;index+=2)if(efi_domain_protect_owned(
			domain,boot+index*PAGE_SIZE,1,efi_bs_data,VM_READ)!=EFI_SUCCESS)protected=false;
		check(protected&&efi_configuration_refresh_memory_attributes(domain)==EFI_SUCCESS&&
			domain->memory_attributes_table==previous_table&&domain->memory_attributes_pages==previous_pages&&
			table->entry_count==previous_count,"boot-services fragmentation never relocates a live runtime attributes table");
	}
	if(check(efi_domain_allocate_owned(domain,efi_rs_data,160,VM_READ|VM_WRITE,&growth)==EFI_SUCCESS,
		"create enough runtime protection boundaries to outgrow one attributes page")){
		bool protected=true;
		for(size_t index=0;index<160;index+=2)if(efi_domain_protect_owned(
			domain,growth+index*PAGE_SIZE,1,efi_rs_data,VM_READ)!=EFI_SUCCESS)protected=false;
		check(protected&&efi_configuration_refresh_memory_attributes(domain)==EFI_SUCCESS&&
			domain->memory_attributes_pages>previous_pages&&domain->memory_attributes_generation==domain->memory_generation,
			"bounded regeneration grows descriptor capacity and publishes the new stable generation");
		mutex_lock_uninterruptible(&domain->lock);
		check(attributes_boot_data(domain),"grown memory attributes metadata keeps its boot-services allocation type");
		check(attributes_separate(domain),"growing the table does not add a self-referential runtime descriptor");
		mutex_unlock(&domain->lock);
	}
	uintn_t attributes=domain->memory_attributes_table,view=domain->configuration_view;
	bool reused=true;
	for(unsigned index=0;index<4;index++){
		uintn_t temporary=0;
		if(efi_domain_allocate_owned(domain,efi_rs_data,1,VM_READ|VM_WRITE,&temporary)!=EFI_SUCCESS){
			reused=false;
			break;
		}
		if(efi_configuration_refresh_memory_attributes(domain)!=EFI_SUCCESS||
			efi_domain_free_owned(domain,temporary,1)!=EFI_SUCCESS||
			efi_configuration_refresh_memory_attributes(domain)!=EFI_SUCCESS)reused=false;
	}
	check(reused&&domain->memory_attributes_table==attributes&&domain->configuration_view==view,
		"reuse memory attributes and configuration table pages across map generations");
done:
	if(growth)efi_domain_free_owned(domain,growth,160);
	if(boot)efi_domain_free_owned(domain,boot,160);
	if(foreign)efi_domain_free_owned(other,foreign,1);
	efi_domain_free_owned(domain,allocation,3);
}

static int read_acpi(void*context,uint64_t address,void*buffer,size_t size){
	efi_domain*domain=context;
	if(address>UINTN_MAX-size)return EOVERFLOW;
	return mm_copy_from_user(domain->mm,buffer,address,size);
}

/* Tables an image wrote over the published ones are not what the kernel goes by. */
static void forged_acpi_tests(efi_domain*domain,uintn_t root){
	struct{
		acpi_header xsdt;
		uint64_t entry;
		uint8_t spcr[80];
	}__attribute__((packed)) forged={0};
	const uint64_t port=UINT64_C(0x123456789000);
	acpi_rsdp original,changed;
	uint64_t before=0,after=0;
	uintn_t page=0;
	int had=efi_configuration_console(domain,&before);
	if(!check(!mm_copy_from_user(domain->mm,&original,root,sizeof(original))&&
		efi_domain_allocate_pages(domain,allocate_any_pages,efi_loader_data,1,&page)==EFI_SUCCESS,"prepare forged ACPI tables"))return;
	acpi_header spcr={.signature={'S','P','C','R'},.length=sizeof(forged.spcr)};
	memcpy(forged.xsdt.signature,"XSDT",4);
	forged.xsdt.length=sizeof(forged.xsdt)+sizeof(forged.entry);
	forged.entry=page+sizeof(forged.xsdt)+sizeof(forged.entry);
	memcpy(forged.spcr,&spcr,sizeof(spcr));
	memcpy(forged.spcr+44,&port,sizeof(port));
	changed=original;
	changed.xsdt=page;
	check(!mm_copy_to_user(domain->mm,page,&forged,sizeof(forged))&&!mm_copy_to_user(domain->mm,root,&changed,sizeof(changed)),
		"an image replaces its ACPI root");
	check(efi_configuration_console(domain,&after)==had&&after==before,"the kernel keeps to the console it published");
	check(!mm_copy_to_user(domain->mm,root,&original,sizeof(original)),"restore the replaced ACPI root");
	(void)efi_domain_free_pages(domain,page,1);
}

static void acpi_tests(efi_domain*a,efi_domain*b){
	const efi_guid guid={0x8868E871,0xE4F1,0x11D3,{0xBC,0x22,0x00,0x80,0xC7,0x3C,0x88,0x81}};
	acpi_snapshot*source=acpi_snapshot_get(NULL);
	uintn_t first=config_address(a,&guid),second=config_address(b,&guid);
	if(!source){
		check(!first&&!second,"do not advertise absent ACPI firmware");
		return;
	}
	acpi_snapshot_unref(source);
	check(first&&second&&first!=second,"each Runtime owns an independent ACPI root");
	if(!first||!second)return;
	check(
		!acpi_source_walk(first,read_acpi,NULL,a)&&!acpi_source_walk(second,read_acpi,NULL,b),
		"all nested ACPI references resolve inside the corresponding Runtime"
	);
	acpi_rsdp original,other;
	check(!mm_copy_from_user(a->mm,&original,first,sizeof(original)),"read the physical EFI ACPI root");
	uint8_t changed='X';
	check(!mm_copy_to_user(a->mm,first+offsetof(acpi_rsdp,oem_id),&changed,sizeof(changed)),"allow an EFI consumer to patch its ACPI copy");
	check(!mm_copy_from_user(b->mm,&other,second,sizeof(other))&&!memcmp(other.oem_id,original.oem_id,6),"ACPI patches cannot modify another Runtime's root");
	check(mm_copy_from_user(b->mm,&other,first,sizeof(other))==EFAULT,"foreign ACPI physical pages are inaccessible");
	check(!mm_copy_to_user(a->mm,first,&original,sizeof(original)),"restore the patched ACPI root");
	check(efi_domain_free_pages(a,first,1)==EFI_NOT_FOUND,"FreePages cannot release provider-owned ACPI pages");
	forged_acpi_tests(a,first);
}

/* Counts the tables of the Runtime's XSDT, and those that are an AXRM. False without ACPI. */
static bool count_tables(efi_domain*domain,size_t*tables,size_t*axrm){
	const efi_guid guid={0x8868E871,0xE4F1,0x11D3,{0xBC,0x22,0x00,0x80,0xC7,0x3C,0x88,0x81}};
	uintn_t root=config_address(domain,&guid);
	const acpi_rsdp*rsdp=root?(void*)mm_phys_to_virt(root):NULL;
	*tables=*axrm=0;
	if(!rsdp||rsdp->revision<2||!rsdp->xsdt)return false;
	const acpi_header*xsdt=(void*)mm_phys_to_virt(rsdp->xsdt);
	*tables=(xsdt->length-sizeof(*xsdt))/sizeof(uint64_t);
	for(size_t i=0;i<*tables;i++){
		uint64_t entry;
		memcpy(&entry,(const uint8_t*)(xsdt+1)+i*sizeof(entry),sizeof(entry));
		if(!memcmp(((const acpi_header*)mm_phys_to_virt(entry))->signature,"AXRM",4))++*axrm;
	}
	return true;
}

static void axrm_tests(efi_domain*with){
	size_t tables,axrm,tables_without,axrm_without;
	efi_domain*without;
	int error;
	if(!count_tables(with,&tables,&axrm))return;
	check(axrm==(mm_unusable_active()?1U:0U)&&!with->deferred_ram==!axrm,"only a fragmented handover publishes an AXRM table");
	if(!check((without=efi_domain_create(8,EFI_EXECUTION_EL0))!=NULL,"create a Runtime without an AXRM table"))return;
	efi_configuration_axrm=false;
	error=efi_execution_tables_create(without);
	efi_configuration_axrm=true;
	check(!error&&count_tables(without,&tables_without,&axrm_without)&&!axrm_without&&!without->deferred_ram&&
		tables_without==tables-axrm,"efi_axrm=0 leaves out that table and no other");
	(void)efi_domain_destroy(without);
	efi_domain_unref(without);
}

static int efi_configuration_selftest(void){
	efi_domain*a=efi_domain_create(8,EFI_EXECUTION_EL0),*b=efi_domain_create(8,EFI_EXECUTION_EL0);
	const efi_guid fdt_guid={0xB1B621D5,0xF19C,0x41A5,{0x83,0x0B,0xD9,0x15,0x2C,0x69,0xAA,0xE0}};
	const efi_guid smbios_guid={0xF2FD1544,0x9794,0x4A2C,{0x99,0x2E,0xE5,0xBB,0xCF,0x20,0xE3,0x94}};
	uintn_t fdt_a=0,fdt_b=0,smbios_a=0,smbios_b=0;
	uint32_t host_checksum=crc32(fdt_address,fdt_totalsize(fdt_address));
	passed=failed=0;
	boot_table_tests();
	entry_table_tests();
	reset_configuration_tests();
	reset_configuration_publication_test();
	check(a&&b,"create two EFI Runtime table consumers");
	if(!a||!b)goto done;
	int first_result=efi_execution_tables_create(a),second_result=efi_execution_tables_create(b);
	check(!first_result&&!second_result,"publish configuration tables before either Runtime executes");
	if(!a->tables||!b->tables)goto done;
	acpi_tests(a,b);
	axrm_tests(a);
	efi_execution_tables*first=(void*)mm_phys_to_virt(a->tables);
	efi_execution_tables*second=(void*)mm_phys_to_virt(b->tables);
	efi_configuration_table entry;
	check(
		first->system.cfg_table==(void*)a->configuration_view&&
		!mm_copy_from_user(a->mm,&entry,(uintn_t)first->system.cfg_table,sizeof(entry))&&
		mm_copy_from_user(b->mm,&entry,(uintn_t)first->system.cfg_table,sizeof(entry))==EFAULT,
		"configuration array pointers use actual physical identity addresses"
	);
	check(efi_check_st(&first->system)&&efi_check_st(&second->system),"system table CRCs include populated configuration entries");
	configuration_tables(a);
	memory_attributes_tests(a,b);
	fdt_a=config_address(a,&fdt_guid),fdt_b=config_address(b,&fdt_guid);
	check(fdt_a&&fdt_b&&fdt_a!=fdt_b,"every Runtime receives an independent FDT copy");
	if(fdt_a&&fdt_b){
		void*copy=(void*)mm_phys_to_virt(fdt_a);
		int chosen=of_path_offset(copy,"/chosen");
		check(chosen<0||!fdt_getprop(copy,chosen,"linux,initrd-start",NULL),"an EFI FDT copy does not advertise the host's old initrd start");
		check(chosen<0||!fdt_getprop(copy,chosen,"linux,initrd-end",NULL),"an EFI FDT copy does not advertise the host's old initrd end");
		check(crc32(fdt_address,fdt_totalsize(fdt_address))==host_checksum,"removing boot-specific initrd properties preserves every host FDT byte");
		uint32_t original=0,changed=0;
		uint32_t host_before=*(uint32_t*)fdt_address;
		check(!mm_copy_from_user(a->mm,&original,fdt_a,sizeof(original)),"read the EFI-visible device tree");
		check(fdt_a!=(uintn_t)fdt_phy_address&&fdt_a!=(uintn_t)fdt_address,"EFI does not receive a writable alias to the private host FDT");
		check(!mm_copy_to_user(a->mm,fdt_a,&changed,sizeof(changed)),"the EFI FDT copy remains writable");
		check(!mm_copy_from_user(b->mm,&changed,fdt_b,sizeof(changed))&&changed==original,"one Runtime's FDT modification does not change the other copy");
		check(*(uint32_t*)fdt_address==host_before,"EFI FDT modification cannot change host driver description bytes");
		check(!mm_copy_to_user(a->mm,fdt_a,&original,sizeof(original)),"restore the test Runtime's modified FDT header");
		check(mm_copy_from_user(b->mm,&changed,fdt_a,sizeof(changed))==EFAULT,"foreign configuration-table physical pages are not mapped");
		check(
			efi_domain_free_pages(a,fdt_a,1)==EFI_NOT_FOUND&&efi_domain_free_pool(a,fdt_a)==EFI_INVALID_PARAMETER,
			"standard free services cannot release provider-owned table copies"
		);
		/* A typed pool cannot contain more descriptors than physical pages. */
		size_t capacity=a->pages,count=capacity;
		efi_memory_descriptor*map=calloc(capacity,sizeof(*map));
		uint64_t generation;
		bool reclaim=false;
		efi_status status=EFI_OUT_OF_RESOURCES;
		if(map)status=efi_domain_memory_snapshot(a,map,&count,&generation);
		check(status==EFI_SUCCESS&&count<=capacity,"snapshot memory attributes for published table copies");
		if(status==EFI_SUCCESS&&count<=capacity)for(size_t i=0;i<count;i++)
			if(map[i].physical_start.uintn<=fdt_a&&fdt_a-map[i].physical_start.uintn<map[i].pages*PAGE_SIZE)
				reclaim=map[i].type==efi_acpi_reclaim_memory&&(map[i].attribute&EFI_MEMORY_XP);
		check(reclaim,"published FDT uses ACPI reclaim memory with no executable mapping");
		free(map);
	}
	smbios_a=config_address(a,&smbios_guid),smbios_b=config_address(b,&smbios_guid);
	check(smbios_a&&smbios_b&&smbios_a!=smbios_b,"each Runtime receives its own SMBIOS entry point");
	if(smbios_a&&smbios_b){
		smbios3_entry left={0},right={0};
		check(!mm_copy_from_user(a->mm,&left,smbios_a,sizeof(left))&&!mm_copy_from_user(b->mm,&right,smbios_b,sizeof(right)),"read copied SMBIOS entry points");
		check(left.address==smbios_a+32&&right.address==smbios_b+32,"SMBIOS embedded addresses refer to the corresponding Runtime payload");
		uint8_t*copy=malloc(left.maximum_size);
		if(copy){
			size_t used,count;
			check(
				!mm_copy_from_user(a->mm,copy,left.address,left.maximum_size)&&!smbios_validate_records(copy,left.maximum_size,&used,&count),
				"the copied SMBIOS payload has complete strings and handle references"
			);
			free(copy);
		}else check(false,"allocate SMBIOS payload validation storage");
	}
done:
	if(a){
		(void)efi_domain_destroy(a);
		efi_domain_unref(a);
	}
	if(b){
		(void)efi_domain_destroy(b);
		efi_domain_unref(b);
	}
	log_info("EFI configuration self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_configuration,"efi-config","EFI configuration copy self test",efi_configuration_selftest,SELFTEST_DEFAULT);
