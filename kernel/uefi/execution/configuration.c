/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include"service-time.h"
#include<kernel/core/reset-handoff.h>
#include<efi/guids/runtime_properties.h>
#include<efi/guids/memory_attributes.h>
#include<efi/guids/debug_image_info.h>
#include<libfdt.h>
#if defined(__aarch64__)
#include"vm-handoff.h"
#endif

#define EFI_CONFIGURATION_VIEW_LIMIT 64U

static int remove_host_initrd(void*tree){
	int chosen=fdt_path_offset(tree,"/chosen");
	if(chosen==-FDT_ERR_NOTFOUND)return 0;
	if(chosen<0)return EINVAL;
	const char*properties[]={"linux,initrd-start","linux,initrd-end"};
	for(size_t i=0;i<ARRAY_SIZE(properties);i++){
		int error=fdt_delprop(tree,chosen,properties[i]);
		if(error&&error!=-FDT_ERR_NOTFOUND)return EINVAL;
	}
	return 0;
}

static const efi_guid configuration_guids[]={
	{0xB1B621D5,0xF19C,0x41A5,{0x83,0x0B,0xD9,0x15,0x2C,0x69,0xAA,0xE0}},
	{0xEB9D2D31,0x2D88,0x11D3,{0x9A,0x16,0x00,0x90,0x27,0x3F,0xC1,0x4D}},
	{0xF2FD1544,0x9794,0x4A2C,{0x99,0x2E,0xE5,0xBB,0xCF,0x20,0xE3,0x94}},
};

static const efi_guid acpi_guid={0x8868E871,0xE4F1,0x11D3,{0xBC,0x22,0x00,0x80,0xC7,0x3C,0x88,0x81}};
static const efi_guid rt_properties_guid=EFI_RT_PROPERTIES_TABLE_GUID;
static const efi_guid memory_attributes_guid=EFI_MEMORY_ATTRIBUTES_TABLE_GUID;
static const efi_guid debug_image_guid=EFI_DEBUG_IMAGE_INFO_TABLE_GUID;

bool efi_configuration_reset_supported(const reset_handoff_state*reset){
	return reset&&(reset->conduit==RESET_HANDOFF_SMC||reset->conduit==RESET_HANDOFF_HVC)&&
		reset->cold&&reset->power_off;
}

static int publish_runtime_properties(efi_domain*domain,uintn_t*copies,size_t*pages){
	reset_handoff_state reset={0};
	bool reset_supported=!reset_handoff_capture(&reset)&&efi_configuration_reset_supported(&reset);
	pages[EFI_CONFIG_COPY_RUNTIME_PROPERTIES]=1;
	efi_status status=efi_allocate_locked(
		domain,allocate_any_pages,efi_rs_data,pages[EFI_CONFIG_COPY_RUNTIME_PROPERTIES],
		EFI_ALLOCATION_OWNED,VM_READ|VM_WRITE,&copies[EFI_CONFIG_COPY_RUNTIME_PROPERTIES]
	);
	if(status!=EFI_SUCCESS)return ENOMEM;
	efi_rt_properties_table*table=(void*)mm_phys_to_virt(copies[EFI_CONFIG_COPY_RUNTIME_PROPERTIES]);
	*table=(efi_rt_properties_table){
		.version=EFI_RT_PROPERTIES_TABLE_VERSION,
		.length=sizeof(*table),
		.runtime_services_supported=EFI_RT_SUPPORTED_GET_TIME|
			EFI_RT_SUPPORTED_GET_VARIABLE|EFI_RT_SUPPORTED_GET_NEXT_VARIABLE_NAME|
			EFI_RT_SUPPORTED_GET_NEXT_HIGH_MONOTONIC_COUNT|
			EFI_RT_SUPPORTED_QUERY_VARIABLE_INFO,
	};
	if(reset_supported)table->runtime_services_supported|=EFI_RT_SUPPORTED_RESET_SYSTEM;
	efi_clock_snapshot clock;
	efi_service_time_snapshot(&clock,EFI_CLOCK_VIRTUAL_COUNTER);
	if(!clock.valid)table->runtime_services_supported&=~EFI_RT_SUPPORTED_GET_TIME;
	return 0;
}

static efi_status memory_attributes_locked(efi_domain*domain){
	size_t capacity=0,actual;
	uint64_t generation;
	efi_memory_attributes_table*table;
	efi_memory_descriptor*descriptors;
	for(unsigned attempt=0;attempt<4;attempt++){
		size_t count=0;
		efi_status status=efi_domain_runtime_memory_snapshot_locked(domain,NULL,&count,&generation);
		if(status!=EFI_SUCCESS&&status!=EFI_BUFFER_TOO_SMALL)return status;
		if(count>(SIZE_MAX-sizeof(*table)-PAGE_SIZE)/sizeof(*descriptors)-4)return EFI_OUT_OF_RESOURCES;
		capacity=domain->memory_attributes_pages?
			(domain->memory_attributes_pages*PAGE_SIZE-sizeof(*table))/sizeof(*descriptors):0;
		if(capacity<count){
			size_t bytes=sizeof(*table)+(count+4)*sizeof(*descriptors);
			size_t allocated=round_up(bytes,PAGE_SIZE)/PAGE_SIZE;
			uintn_t address=0;
			/* Keep metadata outside the runtime ranges it describes. */
			status=efi_allocate_locked(domain,allocate_any_pages,efi_bs_data,allocated,
				EFI_ALLOCATION_OWNED,VM_READ|VM_WRITE,&address);
			if(status!=EFI_SUCCESS)return status;
			if(domain->memory_attributes_table)(void)efi_release_owned_locked(
				domain,domain->memory_attributes_table,domain->memory_attributes_pages);
			domain->memory_attributes_table=address;
			domain->memory_attributes_pages=allocated;
			continue;
		}
		if(generation==domain->memory_attributes_generation)return EFI_SUCCESS;
		table=(void*)mm_phys_to_virt(domain->memory_attributes_table);
		descriptors=(void*)(table+1);
		actual=capacity;
		status=efi_domain_runtime_memory_snapshot_locked(domain,descriptors,&actual,&generation);
		if(status!=EFI_SUCCESS)return status;
		if(generation!=domain->memory_generation)return EFI_NOT_READY;
		*table=(efi_memory_attributes_table){.version=EFI_MEMORY_ATTRIBUTES_TABLE_VERSION,
			.entry_count=0,.descriptor_size=sizeof(efi_memory_descriptor),.flags=0};
		for(size_t index=0;index<actual;index++){
			descriptors[index].attribute&=EFI_MEMORY_RO|EFI_MEMORY_XP|EFI_MEMORY_RUNTIME;
			descriptors[table->entry_count++]=descriptors[index];
		}
		memzero(descriptors+table->entry_count,(capacity-table->entry_count)*sizeof(*descriptors));
		domain->memory_attributes_generation=generation;
		return EFI_SUCCESS;
	}
	return EFI_OUT_OF_RESOURCES;
}

efi_status efi_configuration_refresh_memory_attributes(efi_domain*domain){
	if(!domain)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status=EFI_SUCCESS;
	if(!domain->tables){status=memory_attributes_locked(domain);goto done;}
	if(domain->memory_attributes_generation==domain->memory_generation)goto done;
	size_t count=0;
	uint64_t generation;
	status=efi_domain_memory_snapshot_locked(domain,NULL,&count,&generation);
	if(status!=EFI_SUCCESS&&status!=EFI_BUFFER_TOO_SMALL)goto done;
	if(count>(SIZE_MAX-sizeof(efi_memory_attributes_table)-PAGE_SIZE)/sizeof(efi_memory_descriptor)-8){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	size_t view_bytes=round_up(EFI_CONFIGURATION_CAPACITY*sizeof(efi_configuration_table),16);
	size_t capacity=count+8;
	size_t attribute_bytes=sizeof(efi_memory_attributes_table)+capacity*sizeof(efi_memory_descriptor);
	size_t bytes=round_up(view_bytes+attribute_bytes,16);
	if(bytes>domain->configuration_snapshot_capacity-domain->configuration_snapshot_used){
		size_t pages=MAX((size_t)16,round_up(bytes,PAGE_SIZE)/PAGE_SIZE);
		uintn_t pool=0;
		status=efi_allocate_locked(domain,allocate_any_pages,efi_rs_data,pages,
			EFI_ALLOCATION_OWNED,VM_READ|VM_WRITE,&pool);
		if(status!=EFI_SUCCESS)goto done;
		domain->configuration_snapshot_pool=pool;
		domain->configuration_snapshot_capacity=pages*PAGE_SIZE;
		domain->configuration_snapshot_used=0;
	}
	uintn_t view=domain->configuration_snapshot_pool+domain->configuration_snapshot_used;
	uintn_t address=view+view_bytes;
	efi_memory_attributes_table*table=(void*)mm_phys_to_virt(address);
	efi_memory_descriptor*descriptors=(void*)(table+1);
	size_t actual=capacity;
	status=efi_domain_memory_snapshot_locked(domain,descriptors,&actual,&generation);
	if(status!=EFI_SUCCESS)goto done;
	if(generation!=domain->memory_generation){status=EFI_NOT_READY;goto done;}
	*table=(efi_memory_attributes_table){.version=EFI_MEMORY_ATTRIBUTES_TABLE_VERSION,
		.entry_count=0,.descriptor_size=sizeof(efi_memory_descriptor),.flags=0};
	for(size_t index=0;index<actual;index++){
		if(descriptors[index].type!=efi_rs_code&&descriptors[index].type!=efi_rs_data)continue;
		descriptors[index].attribute&=EFI_MEMORY_RO|EFI_MEMORY_XP|EFI_MEMORY_RUNTIME;
		descriptors[table->entry_count++]=descriptors[index];
	}
	memzero(descriptors+table->entry_count,(capacity-table->entry_count)*sizeof(*descriptors));
	efi_execution_tables*tables=(void*)mm_phys_to_virt(domain->tables);
	efi_configuration_table*configuration=(void*)mm_phys_to_virt(view);
	for(size_t index=0;index<domain->configuration_count;index++){
		if(!memcmp(&domain->configuration_guids[index],&memory_attributes_guid,sizeof(memory_attributes_guid)))
			domain->configuration_addresses[index]=address;
		configuration[index]=(efi_configuration_table){.guid=domain->configuration_guids[index],
			.table=(void*)domain->configuration_addresses[index]};
	}
	domain->configuration_snapshot_used+=bytes;
	domain->memory_attributes_table=address;
	domain->memory_attributes_pages=round_up(attribute_bytes,PAGE_SIZE)/PAGE_SIZE;
	domain->memory_attributes_generation=generation;
	domain->configuration_view=view;
	__atomic_store_n(&tables->system.cfg_table,(void*)view,__ATOMIC_RELEASE);
	tables->system.header.crc32=0;
	tables->system.header.crc32=crc32(&tables->system,sizeof(tables->system));
done:
	mutex_unlock(&domain->lock);
	return status;
}

static int publish_debug_image_info(efi_domain*domain,uintn_t*copies,size_t*pages){
	pages[EFI_CONFIG_COPY_DEBUG_IMAGE_INFO]=1;
	efi_status status=efi_allocate_locked(
		domain,allocate_any_pages,efi_rs_data,pages[EFI_CONFIG_COPY_DEBUG_IMAGE_INFO],
		EFI_ALLOCATION_OWNED,VM_READ|VM_WRITE,&copies[EFI_CONFIG_COPY_DEBUG_IMAGE_INFO]
	);
	if(status!=EFI_SUCCESS)return ENOMEM;
	if(!domain->debug_image_entries){
		status=efi_allocate_locked(
			domain,allocate_any_pages,efi_rs_data,1,EFI_ALLOCATION_OWNED,VM_READ|VM_WRITE,
			&domain->debug_image_entries
		);
		if(status!=EFI_SUCCESS)return ENOMEM;
	}
	size_t entries=PAGE_SIZE/sizeof(efi_debug_image_info);
	size_t records_pages=round_up(entries*sizeof(efi_debug_image_info_normal),PAGE_SIZE)/PAGE_SIZE;
	if(!domain->debug_image_records){
		status=efi_allocate_locked(
			domain,allocate_any_pages,efi_rs_data,records_pages,EFI_ALLOCATION_OWNED,VM_READ|VM_WRITE,
			&domain->debug_image_records
		);
		if(status!=EFI_SUCCESS){
			(void)efi_release_owned_locked(domain,domain->debug_image_entries,1);
			domain->debug_image_entries=0;
			return ENOMEM;
		}
	}
	efi_debug_image_info_table_header*table=(void*)mm_phys_to_virt(copies[EFI_CONFIG_COPY_DEBUG_IMAGE_INFO]);
	*table=(efi_debug_image_info_table_header){.efi_debug_image_info_table=domain->debug_image_entries};
	domain->debug_image_table=copies[EFI_CONFIG_COPY_DEBUG_IMAGE_INFO];
	domain->debug_image_capacity=entries;
	return 0;
}

static int populate_acpi(efi_domain*domain,uintn_t*copies,size_t*pages){
	acpi_snapshot*source;
	if(domain->handoff==EFI_HANDOFF_VM){
#if defined(__aarch64__)
		source=efi_vm_acpi_snapshot(domain->generation);
		if(!source)return errno?:EINVAL;
#else
		return ENOTSUP;
#endif
	}else source=acpi_snapshot_get(NULL);
	if(!source)return 0;
	acpi_region regions[ACPI_REGION_COUNT]={0};
	int error=0;
	for(unsigned kind=0;kind<ACPI_REGION_COUNT;kind++){
		size_t size=acpi_snapshot_size(source,kind);
		if(!size)continue;
		unsigned index=EFI_CONFIG_COPY_ACPI_RECLAIM+kind;
		pages[index]=round_up(size,PAGE_SIZE)/PAGE_SIZE;
		efi_memory_type type=kind==ACPI_REGION_NVS?efi_acpi_memory_nvs:efi_acpi_reclaim_memory;
		efi_status status=efi_allocate_locked(domain,allocate_any_pages,type,pages[index],EFI_ALLOCATION_OWNED,VM_READ|VM_WRITE,&copies[index]);
		if(status!=EFI_SUCCESS){
			error=ENOMEM;
			goto done;
		}
		regions[kind]=(acpi_region){.data=(void*)mm_phys_to_virt(copies[index]),.size=size,.physical=copies[index]};
	}
	error=acpi_snapshot_materialize(source,regions);
done:
	acpi_snapshot_unref(source);
	return error;
}

/* ACPI 6.6 table 5.22: the SPCR base address GAS starts at byte 40. */
#define SPCR_BASE_ADDRESS (40U+4U)

/* Under domain->lock: an ACPI table this Runtime publishes, or NULL. */
static const acpi_header*published_table_locked(efi_domain*domain,const char signature[4]){
	const efi_execution_tables*tables=domain->tables?(void*)mm_phys_to_virt(domain->tables):NULL;
	for(size_t i=0;tables&&i<domain->configuration_count;i++){
		if(memcmp(&tables->configuration[i].guid,&acpi_guid,sizeof(acpi_guid)))continue;
		const acpi_rsdp*rsdp=(void*)mm_phys_to_virt((uintn_t)tables->configuration[i].table);
		if(memcmp(rsdp->signature,"RSD PTR ",8)||rsdp->revision<2||!rsdp->xsdt)return NULL;
		const acpi_header*xsdt=(void*)mm_phys_to_virt(rsdp->xsdt);
		size_t count=xsdt->length>sizeof(*xsdt)?(xsdt->length-sizeof(*xsdt))/sizeof(uint64_t):0;
		for(size_t j=0;j<count;j++){
			uint64_t entry;
			memcpy(&entry,(const uint8_t*)(xsdt+1)+j*sizeof(entry),sizeof(entry));
			const acpi_header*table=(void*)mm_phys_to_virt(entry);
			if(!memcmp(table->signature,signature,4))return table;
		}
		return NULL;
	}
	return NULL;
}

int efi_configuration_console(efi_domain*domain,uint64_t*address){
	int error=ENOENT;
	mutex_lock_uninterruptible(&domain->lock);
	const acpi_header*table=published_table_locked(domain,"SPCR");
	if(table&&table->length<SPCR_BASE_ADDRESS+sizeof(uint64_t))error=EINVAL;
	else if(table){
		memcpy(address,(const uint8_t*)table+SPCR_BASE_ADDRESS,sizeof(*address));
		error=0;
	}
	mutex_unlock(&domain->lock);
	return error;
}

/* ACPI DBG2: device information starts at the offset at byte 36, count at 40;
 * each entry names its register GAS array (offset 18) and sizes (offset 20). */
#define DBG2_INFO_OFFSET 36U
#define DBG2_INFO_COUNT 40U
#define DBG2_GAS_BYTES 12U

static uint16_t get16(const uint8_t*at){return (uint16_t)(at[0]|at[1]<<8);}
static uint32_t get32(const uint8_t*at){return get16(at)|(uint32_t)get16(at+2)<<16;}

bool efi_dbg2_describes(const acpi_header*table,uint64_t base,uint64_t size){
	const uint8_t*bytes=(const uint8_t*)table;
	uint32_t length=table?table->length:0,offset=0,count=0;
	if(!size||base>UINT64_MAX-size||length<DBG2_INFO_COUNT+4U)return false;
	offset=get32(bytes+DBG2_INFO_OFFSET);
	count=get32(bytes+DBG2_INFO_COUNT);
	for(uint32_t i=0;i<count&&offset<length&&length-offset>=22U;i++){
		const uint8_t*entry=bytes+offset;
		uint16_t entry_length=get16(entry+1),gas=get16(entry+18),sizes=get16(entry+20);
		unsigned registers=entry[3];
		if(entry_length<22U||entry_length>length-offset)return false;
		if((uint32_t)gas+registers*DBG2_GAS_BYTES>entry_length||(uint32_t)sizes+registers*4U>entry_length)return false;
		for(unsigned r=0;r<registers;r++){
			const uint8_t*address=entry+gas+r*DBG2_GAS_BYTES;
			uint64_t start=(uint64_t)get32(address+4)|(uint64_t)get32(address+8)<<32;
			uint64_t extent=get32(entry+sizes+r*4U);
			/* Windows are mapped in whole pages; so is a register block. */
			uint64_t first=start&~(uint64_t)(PAGE_SIZE-1),end=start+extent;
			if(address[0]!=0||!extent||end<start||end>UINT64_MAX-(PAGE_SIZE-1))continue;
			if(base>=first&&base+size<=round_up(end,PAGE_SIZE))return true;
		}
		offset+=entry_length;
	}
	return false;
}

int efi_configuration_debug_port(efi_domain*domain,uint64_t base,uint64_t size){
	if(!size||base>UINT64_MAX-size)return EINVAL;
	mutex_lock_uninterruptible(&domain->lock);
	bool described=efi_dbg2_describes(published_table_locked(domain,"DBG2"),base,size);
	mutex_unlock(&domain->lock);
	return described?0:EACCES;
}

int efi_configuration_populate_locked(efi_domain*domain,efi_execution_tables*tables,uintn_t physical,uintn_t*copies,size_t*pages){
	size_t count=0;
	efi_configuration_table entries[FIRMWARE_TABLE_FORMAT_COUNT+4]={0};
	_Static_assert(ARRAY_SIZE(configuration_guids)==FIRMWARE_TABLE_FORMAT_COUNT,"firmware configuration GUIDs");
#if defined(__aarch64__)
	if(domain->handoff==EFI_HANDOFF_VM){
		int error=efi_vm_fdt_locked(domain,copies+FIRMWARE_TABLE_FDT,pages+FIRMWARE_TABLE_FDT);
		if(error)return error;
		entries[count++]=(efi_configuration_table){.guid=configuration_guids[FIRMWARE_TABLE_FDT],.table=(void*)copies[FIRMWARE_TABLE_FDT]};
	}
#endif
	for(unsigned format=0;format<ARRAY_SIZE(configuration_guids);format++){
		if(domain->handoff==EFI_HANDOFF_VM)break;
		firmware_table*source=firmware_table_get(format);
		size_t size;
		int r;
		if(!source)continue;
		size=firmware_table_size(source);
		pages[format]=round_up(size,PAGE_SIZE)/PAGE_SIZE;
		/* The SMBIOS 2.x entry point holds a 32-bit table address. */
		bool low=format==FIRMWARE_TABLE_SMBIOS2;
		if(low)copies[format]=UINT32_MAX;
		efi_status status=efi_allocate_locked(
			domain,low?allocate_max_address:allocate_any_pages,efi_acpi_reclaim_memory,pages[format],
			EFI_ALLOCATION_OWNED,VM_READ|VM_WRITE,&copies[format]
		);
		if(status!=EFI_SUCCESS&&low){
			/* A Runtime above 4 GiB still has the SMBIOS 3.0 entry point. */
			copies[format]=0;
			pages[format]=0;
			firmware_table_unref(source);
			continue;
		}
		if(status!=EFI_SUCCESS){
			firmware_table_unref(source);
			return ENOMEM;
		}
		r=firmware_table_materialize(source,(void*)mm_phys_to_virt(copies[format]),size,copies[format]);
		if(!r&&format==FIRMWARE_TABLE_FDT)r=remove_host_initrd((void*)mm_phys_to_virt(copies[format]));
		firmware_table_unref(source);
		if(r)return r;
		entries[count]=(efi_configuration_table){.guid=configuration_guids[format],.table=(void*)copies[format]};
		count++;
	}
	int error=populate_acpi(domain,copies,pages);
	if(error)return error;
	if((error=publish_runtime_properties(domain,copies,pages))||
		(error=publish_debug_image_info(domain,copies,pages)))return error;
	if(memory_attributes_locked(domain)!=EFI_SUCCESS)return ENOMEM;
	copies[EFI_CONFIG_COPY_MEMORY_ATTRIBUTES]=domain->memory_attributes_table;
	pages[EFI_CONFIG_COPY_MEMORY_ATTRIBUTES]=domain->memory_attributes_pages;
	entries[count++]=(efi_configuration_table){.guid=rt_properties_guid,.table=(void*)copies[EFI_CONFIG_COPY_RUNTIME_PROPERTIES]};
	entries[count++]=(efi_configuration_table){.guid=memory_attributes_guid,.table=(void*)copies[EFI_CONFIG_COPY_MEMORY_ATTRIBUTES]};
	entries[count++]=(efi_configuration_table){.guid=debug_image_guid,.table=(void*)copies[EFI_CONFIG_COPY_DEBUG_IMAGE_INFO]};
	if(copies[EFI_CONFIG_COPY_ACPI_RECLAIM])entries[count++]=(efi_configuration_table){
		.guid=acpi_guid,
		.table=(void*)copies[EFI_CONFIG_COPY_ACPI_RECLAIM],
	};
	_Static_assert(ARRAY_SIZE(domain->configuration_guids)==EFI_CONFIGURATION_CAPACITY,"configuration metadata capacity");
	domain->configuration_count=count;
	for(size_t i=0;i<count;i++){
		tables->configuration[i]=entries[i];
		domain->configuration_guids[i]=entries[i].guid;
		domain->configuration_addresses[i]=(uintn_t)entries[i].table;
	}
	tables->system.entries=count;
	domain->configuration_view=physical+offsetof(efi_execution_tables,configuration);
	tables->system.cfg_table=(void*)domain->configuration_view;
	return 0;
}

efi_status efi_configuration_replace_many(efi_domain*domain,const efi_guid*guids,
	const uintn_t*expected,const uintn_t*addresses,size_t count){
	size_t indices[EFI_CONFIGURATION_CAPACITY];
	efi_status status=EFI_SUCCESS;
	uint8_t byte;
	if(!domain||!guids||!expected||!addresses||!count||count>ARRAY_SIZE(indices))return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE||!domain->tables){
		status=EFI_ABORTED;
		goto done;
	}
	for(size_t i=0;i<count;i++){
		if(!addresses[i]||mm_copy_from_user(domain->mm,&byte,addresses[i],sizeof(byte))){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
		for(size_t j=0;j<i;j++)if(!memcmp(&guids[i],&guids[j],sizeof(guids[i]))){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
		for(indices[i]=0;indices[i]<domain->configuration_count;indices[i]++)
			if(!memcmp(&guids[i],&domain->configuration_guids[indices[i]],sizeof(guids[i])))break;
		if(indices[i]==domain->configuration_count){
			status=EFI_NOT_FOUND;
			goto done;
		}
		if(domain->configuration_addresses[indices[i]]!=expected[i]){
			status=EFI_ABORTED;
			goto done;
		}
	}
	if(domain->configuration_view_count>=EFI_CONFIGURATION_VIEW_LIMIT){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	uintn_t view=0;
	_Static_assert(EFI_CONFIGURATION_CAPACITY*sizeof(efi_configuration_table)<=PAGE_SIZE,
		"configuration view fits in one page");
	status=efi_allocate_locked(domain,allocate_any_pages,efi_rs_data,1,
		EFI_ALLOCATION_OWNED,VM_READ|VM_WRITE,&view);
	if(status!=EFI_SUCCESS)goto done;
	for(size_t i=0;i<count;i++)domain->configuration_addresses[indices[i]]=addresses[i];
	efi_execution_tables*tables=(void*)mm_phys_to_virt(domain->tables);
	efi_configuration_table*configuration=(void*)mm_phys_to_virt(view);
	memset(configuration,0,PAGE_SIZE);
	for(size_t i=0;i<domain->configuration_count;i++)configuration[i]=(efi_configuration_table){
		.guid=domain->configuration_guids[i],
		.table=(void*)domain->configuration_addresses[i],
	};
	domain->configuration_view=view;
	domain->configuration_view_count++;
	__atomic_store_n(&tables->system.cfg_table,(void*)view,__ATOMIC_RELEASE);
	tables->system.header.crc32=0;
	tables->system.header.crc32=crc32(&tables->system,sizeof(tables->system));
	mm_inventory_write_begin();
	domain->memory_generation++;
	mm_inventory_write_end();
done:
	mutex_unlock(&domain->lock);
	if(status==EFI_SUCCESS)for(size_t i=0;i<count;i++)efi_events_signal_group(domain,&guids[i]);
	return status;
}

efi_status efi_configuration_install_prepared(
	efi_domain*domain,const efi_guid*input,uintn_t address,
	efi_status(*prepare)(efi_domain*domain,void*data),void*data
){
	if(!domain||!input)return EFI_INVALID_PARAMETER;
	efi_guid guid=*input;
	size_t index;
	uint8_t byte;
	efi_status status=EFI_SUCCESS;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE||!domain->tables){
		status=EFI_ABORTED;
		goto done;
	}
	if(address&&mm_copy_from_user(domain->mm,&byte,address,sizeof(byte))){
		status=EFI_INVALID_PARAMETER;
		goto done;
	}
	for(index=0;index<domain->configuration_count;index++)if(!memcmp(&guid,&domain->configuration_guids[index],sizeof(guid)))break;
	if(!address&&index==domain->configuration_count){
		status=EFI_NOT_FOUND;
		goto done;
	}
	if(address&&index==domain->configuration_count&&index==EFI_CONFIGURATION_CAPACITY){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	if(address&&domain->configuration_view_count>=EFI_CONFIGURATION_VIEW_LIMIT){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	uintn_t view=0;
	status=efi_allocate_locked(domain,allocate_any_pages,efi_rs_data,1,
		EFI_ALLOCATION_OWNED,VM_READ|VM_WRITE,&view);
	if(status!=EFI_SUCCESS)goto done;
	if(prepare&&(status=prepare(domain,data))!=EFI_SUCCESS){
		(void)efi_release_owned_locked(domain,view,1);
		goto done;
	}
	if(!address){
		for(size_t i=index+1;i<domain->configuration_count;i++){
			domain->configuration_guids[i-1]=domain->configuration_guids[i];
			domain->configuration_addresses[i-1]=domain->configuration_addresses[i];
		}
		domain->configuration_count--;
	}else{
		if(index==domain->configuration_count)
			domain->configuration_count++;
		domain->configuration_guids[index]=guid;
		domain->configuration_addresses[index]=address;
	}
	efi_execution_tables*tables=(void*)mm_phys_to_virt(domain->tables);
	efi_configuration_table*configuration=(void*)mm_phys_to_virt(view);
	memset(configuration,0,PAGE_SIZE);
	for(size_t i=0;i<domain->configuration_count;i++)configuration[i]=(efi_configuration_table){
		.guid=domain->configuration_guids[i],
		.table=(void*)domain->configuration_addresses[i],
	};
	domain->configuration_view=view;
	domain->configuration_view_count++;
	__atomic_store_n(&tables->system.cfg_table,(void*)domain->configuration_view,__ATOMIC_RELEASE);
	tables->system.entries=domain->configuration_count;
	tables->system.header.crc32=0;
	tables->system.header.crc32=crc32(&tables->system,sizeof(tables->system));
	mm_inventory_write_begin();
	domain->memory_generation++;
	mm_inventory_write_end();
done:
	mutex_unlock(&domain->lock);
	if(status==EFI_SUCCESS)efi_events_signal_group(domain,&guid);
	return status;
}

efi_status efi_configuration_install(efi_domain*domain,const efi_guid*guid,uintn_t address){
	return efi_configuration_install_prepared(domain,guid,address,NULL,NULL);
}

efi_status efi_service_configuration(efi_execution*image,const uint64_t*args){
	efi_guid guid;
	if(args[1]>UINTN_MAX||mm_copy_from_user(image->domain->mm,&guid,args[0],sizeof(guid)))return EFI_INVALID_PARAMETER;
	return efi_configuration_install(image->domain,&guid,args[1]);
}
