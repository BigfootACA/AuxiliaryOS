/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include"service-time.h"
#include<kernel/core/reset-handoff.h>
#include<efi/guids/runtime_properties.h>
#include<efi/guids/memory_attributes.h>
#include<efi/guids/debug_image_info.h>
#include<libfdt.h>
#include<kernel/mm/unusable.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#if defined(__aarch64__)
#include"vm-handoff.h"
#endif

#define EFI_CONFIGURATION_VIEW_LIMIT 64U

bool efi_configuration_axrm=true;

REGISTER_CMDLINE(efi_axrm){
	.key="efi_axrm",
	.type=cmd_cb_bool,
	.target.boolean=&efi_configuration_axrm,
	.val_len=sizeof(efi_configuration_axrm),
};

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
	/* Runtime SetTime only needs the counter the snapshot anchors to. */
	if(clock.frequency&&clock.counter_mask)table->runtime_services_supported|=EFI_RT_SUPPORTED_SET_TIME;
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
		if(generation!=domain->memory_generation)continue;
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

#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
/* Private, side-effect-free GDB stop point for the EFI ACPI evidence path. */
__attribute__((noinline, used, externally_visible))
void efi_acpi_test_observe(const efi_domain *domain,
	const acpi_snapshot *snapshot,
	uint64_t generation,
	const acpi_region regions[ACPI_REGION_COUNT])
{
	asm volatile ("" : : "r" (domain), "r" (snapshot),
		      "r" (generation), "r" (regions) : "memory");
}

__attribute__((noinline, used, externally_visible))
void efi_acpi_test_observe_ebs(const efi_domain *domain, uint64_t key)
{
	asm volatile ("" : : "r" (domain), "r" (key) : "memory");
}
#endif

efi_status efi_configuration_refresh_memory_attributes(efi_domain*domain){
	if(!domain)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status=memory_attributes_locked(domain);
	if(status==EFI_SUCCESS&&domain->tables){
		efi_execution_tables*tables=(void*)mm_phys_to_virt(domain->tables);
		efi_configuration_table*configuration=(void*)mm_phys_to_virt(domain->configuration_view);
		for(size_t index=0;index<domain->configuration_count;index++){
			if(memcmp(&domain->configuration_guids[index],&memory_attributes_guid,sizeof(memory_attributes_guid)))continue;
			domain->configuration_addresses[index]=domain->memory_attributes_table;
			__atomic_store_n(&configuration[index].table,(void*)domain->memory_attributes_table,__ATOMIC_RELEASE);
		}
		tables->system.header.crc32=0;
		tables->system.header.crc32=crc32(&tables->system,sizeof(tables->system));
	}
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

static uint8_t table_sum(const void*ptr,size_t length){
	const uint8_t*bytes=ptr;
	uint8_t sum=0;
	while(length--)sum+=*bytes++;
	return sum;
}

/* Extend the published XSDT without modifying the snapshot or its tables. */
static int append_deferred_ram(efi_domain*domain,acpi_region*region,size_t offset){
	acpi_rsdp*root=region->data;
	if(offset<sizeof(*root)||root->revision<2||root->length!=sizeof(*root)||root->xsdt<region->physical)return EINVAL;
	size_t at=root->xsdt-region->physical;
	if(at>offset-sizeof(acpi_header))return EINVAL;
	acpi_header*src=(void*)((uint8_t*)region->data+at);
	if(memcmp(src->signature,"XSDT",4)||src->length<sizeof(*src)||src->length>offset-at||
		src->length>PAGE_SIZE-sizeof(uint64_t)||(src->length-sizeof(*src))%sizeof(uint64_t))return EINVAL;
	acpi_header*xsdt=(void*)((uint8_t*)region->data+offset);
	memcpy(xsdt,src,src->length);
	uint64_t address=region->physical+offset+PAGE_SIZE;
	memcpy((uint8_t*)xsdt+xsdt->length,&address,sizeof(address));
	xsdt->length+=sizeof(address);
	xsdt->checksum-=table_sum(xsdt,xsdt->length);
	root->xsdt=region->physical+offset;
	root->extended_checksum-=table_sum(root,root->length);
	axrm_table*table=(void*)((uint8_t*)xsdt+PAGE_SIZE);
	memset(table,0,sizeof(*table));
	acpi_header header={.signature={'A','X','R','M'},.length=sizeof(*table),.revision=1,
		.oem_id={'C','L','S','F','U','N'},.oem_table_id={'A','U','X','O','S','R','A','M'},.oem_revision=1,.creator_id={'A','X','O','S'},.creator_revision=1};
	header.checksum=0-table_sum(&header,sizeof(header));
	memcpy(table->header,&header,sizeof(header));
	domain->deferred_ram=table;
	return 0;
}

static int keep_table(const acpi_rsdp*rsdp,const char signature[4],struct acpi_header**kept){
	free(*kept);
	*kept=NULL;
	if(memcmp(rsdp->signature,"RSD PTR ",8)||rsdp->revision<2||!rsdp->xsdt)return 0;
	const acpi_header*xsdt=(void*)mm_phys_to_virt(rsdp->xsdt);
	size_t count=xsdt->length>sizeof(*xsdt)?(xsdt->length-sizeof(*xsdt))/sizeof(uint64_t):0;
	for(size_t i=0;i<count;i++){
		uint64_t entry;
		memcpy(&entry,(const uint8_t*)(xsdt+1)+i*sizeof(entry),sizeof(entry));
		const acpi_header*table=(void*)mm_phys_to_virt(entry);
		if(memcmp(table->signature,signature,4))continue;
		if(table->length<sizeof(*table))return EINVAL;
		if(!(*kept=malloc(table->length)))return ENOMEM;
		memcpy(*kept,table,table->length);
		return 0;
	}
	return 0;
}

/* The kernel's own copies of the tables that say which registers a Runtime may have. */
static int keep_tables(efi_domain*domain,const acpi_rsdp*rsdp){
	int error=keep_table(rsdp,"SPCR",&domain->console_table);
	return error?:keep_table(rsdp,"DBG2",&domain->debug_table);
}

static int populate_acpi(efi_domain*domain,uintn_t*copies,size_t*pages){
	uint64_t generation = 0;
	acpi_snapshot*source;
	if(domain->handoff==EFI_HANDOFF_VM){
#if defined(__aarch64__)
		source=efi_vm_acpi_snapshot(domain->generation);
		if(!source)return errno?:EINVAL;
		generation = domain->generation;
#else
		return ENOTSUP;
#endif
	} else {
		source = acpi_snapshot_get(&generation);
	}
	if(!source)return 0;
	acpi_region regions[ACPI_REGION_COUNT]={0};
	size_t extra_at=0;
	int error=0;
	for(unsigned kind=0;kind<ACPI_REGION_COUNT;kind++){
		size_t size=acpi_snapshot_size(source,kind);
		if(!size)continue;
		unsigned index=EFI_CONFIG_COPY_ACPI_RECLAIM+kind;
		pages[index]=round_up(size,PAGE_SIZE)/PAGE_SIZE;
		if(kind==ACPI_REGION_RECLAIM&&efi_configuration_axrm&&domain->handoff!=EFI_HANDOFF_VM&&mm_unusable_active()){
			extra_at=pages[index]*PAGE_SIZE;
			pages[index]+=1+round_up(sizeof(axrm_table),PAGE_SIZE)/PAGE_SIZE;
		}
		efi_memory_type type=kind==ACPI_REGION_NVS?efi_acpi_memory_nvs:efi_acpi_reclaim_memory;
		/* Windows resume reads the 32-bit FIRMWARE_CTRL even on ACPI 6.
		 * Prefer low NVS so both FADT pointers can name the same FACS.
		 * Keep the extended pointer usable on machines without low RAM. */
		efi_status status=EFI_OUT_OF_RESOURCES;
		if(kind==ACPI_REGION_NVS){
			uintn_t limit=UINT32_MAX;
			status=efi_allocate_locked(domain,allocate_max_address,type,pages[index],
				EFI_ALLOCATION_OWNED,VM_READ|VM_WRITE,&limit);
			if(status==EFI_SUCCESS)copies[index]=limit;
		}
		if(status==EFI_OUT_OF_RESOURCES)
			status=efi_allocate_locked(domain,allocate_any_pages,type,pages[index],
				EFI_ALLOCATION_OWNED,VM_READ|VM_WRITE,&copies[index]);
		if(status!=EFI_SUCCESS){
			error=ENOMEM;
			goto done;
		}
		regions[kind]=(acpi_region){.data=(void*)mm_phys_to_virt(copies[index]),.size=size,.physical=copies[index]};
	}
	error=acpi_snapshot_materialize(source,regions);
#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
	if (!error)
		efi_acpi_test_observe(domain, source, generation, regions);
#endif
	if(!error&&extra_at&&append_deferred_ram(domain,&regions[ACPI_REGION_RECLAIM],extra_at)){
		domain->deferred_ram=NULL;
		log_warn("ACPI root cannot be extended, skipping AXRM");
	}
	/* Before any image has the pages: from then on the tables are its to write. */
	if(!error&&regions[ACPI_REGION_RECLAIM].data)error=keep_tables(domain,regions[ACPI_REGION_RECLAIM].data);
done:
	acpi_snapshot_unref(source);
	return error;
}

/* ACPI 6.6 table 5.22: the SPCR base address GAS starts at byte 40. */
#define SPCR_BASE_ADDRESS (40U+4U)

int efi_configuration_console(efi_domain*domain,uint64_t*address){
	int error=ENOENT;
	mutex_lock_uninterruptible(&domain->lock);
	const acpi_header*table=domain->console_table;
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

#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
const acpi_header*efi_configuration_test_dbg2;
#endif

int efi_configuration_debug_port(efi_domain*domain,uint64_t base,uint64_t size){
	if(!size||base>UINT64_MAX-size)return EINVAL;
	mutex_lock_uninterruptible(&domain->lock);
	const acpi_header*dbg2=domain->debug_table;
#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
	if(efi_configuration_test_dbg2)dbg2=efi_configuration_test_dbg2;
#endif
	bool described=efi_dbg2_describes(dbg2,base,size);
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
	/* The machine's tables hold its serial numbers and say where its devices are. */
	for(unsigned format=0;format<ARRAY_SIZE(configuration_guids);format++){
		if(domain->handoff==EFI_HANDOFF_VM||domain->private)break;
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
	int error=domain->private?0:populate_acpi(domain,copies,pages);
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
	if(prepare&&(status=prepare(domain,data))!=EFI_SUCCESS){
		goto done;
	}
	efi_execution_tables*tables=(void*)mm_phys_to_virt(domain->tables);
	efi_configuration_table*configuration=(void*)mm_phys_to_virt(domain->configuration_view);
	if(!address){
		for(size_t i=index+1;i<domain->configuration_count;i++){
			domain->configuration_guids[i-1]=domain->configuration_guids[i];
			domain->configuration_addresses[i-1]=domain->configuration_addresses[i];
			configuration[i-1]=configuration[i];
		}
		domain->configuration_count--;
		memzero(&domain->configuration_guids[domain->configuration_count],sizeof(guid));
		domain->configuration_addresses[domain->configuration_count]=0;
		memzero(&configuration[domain->configuration_count],sizeof(*configuration));
	}else{
		if(index==domain->configuration_count)
			domain->configuration_count++;
		domain->configuration_guids[index]=guid;
		domain->configuration_addresses[index]=address;
		configuration[index].guid=guid;
		__atomic_store_n(&configuration[index].table,(void*)address,__ATOMIC_RELEASE);
	}
	__atomic_store_n(&tables->system.entries,domain->configuration_count,__ATOMIC_RELEASE);
	tables->system.header.crc32=0;
	tables->system.header.crc32=crc32(&tables->system,sizeof(tables->system));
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
