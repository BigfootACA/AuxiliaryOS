/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "firmware-tables"
#include"table-private.h"
#include<kernel/firmware/acpi-boot.h>
#include<kernel/firmware/acpi-generate.h>
#include<kernel/firmware/smbios-dt.h>
#include<libfdt.h>
#include<efi/efi_spec.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/firmware/efi-rt.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/mm/fault.h>
#include<kernel/task/sync.h>

static mutex boot_lock=mutex_initiator("firmware-tables");
static bool initialized;
static const efi_guid smbios2_guid={0xEB9D2D31,0x2D88,0x11D3,{0x9A,0x16,0x00,0x90,0x27,0x3F,0xC1,0x4D}};
static const efi_guid smbios3_guid={0xF2FD1544,0x9794,0x4A2C,{0x99,0x2E,0xE5,0xBB,0xCF,0x20,0xE3,0x94}};
static const efi_guid acpi_guid={0x8868E871,0xE4F1,0x11D3,{0xBC,0x22,0x00,0x80,0xC7,0x3C,0x88,0x81}};

static bool source_type(efi_memory_type type){
	switch(type){
		case efi_bs_data:
		case efi_rs_data:
		case efi_loader_data:
		case efi_acpi_reclaim_memory:
		case efi_acpi_memory_nvs:return true;
		default:return false;
	}
}

int firmware_source_range(const efi_memory_descriptor*map,size_t map_size,
	size_t desc_size,uint64_t address,size_t size){
	uint64_t start,end,cursor;
	if(!map||!map_size||desc_size<sizeof(*map)||map_size%desc_size)return EINVAL;
	if(!address||!size||address>UINT64_MAX-size)return EOVERFLOW;
	start=round_down(address,PAGE_SIZE);
	end=address+size;
	if(end>UINT64_MAX-(PAGE_SIZE-1))return EOVERFLOW;
	end=round_up(end,PAGE_SIZE);
	if(end<=start)return EOVERFLOW;
	cursor=start;
	while(cursor<end){
		uint64_t covered=0;
		for(size_t offset=0;offset<map_size;offset+=desc_size){
			const efi_memory_descriptor*descriptor=(const void*)
				((const uint8_t*)map+offset);
			uint64_t bytes,descriptor_end;
			if(descriptor->pages>UINT64_MAX/PAGE_SIZE)return EOVERFLOW;
			bytes=descriptor->pages*PAGE_SIZE;
			if(descriptor->physical_start.uintn>UINT64_MAX-bytes)return EOVERFLOW;
			descriptor_end=descriptor->physical_start.uintn+bytes;
			if(cursor<descriptor->physical_start.uintn||cursor>=descriptor_end)continue;
			if(!source_type(descriptor->type)||(descriptor->attribute&EFI_MEMORY_RP))
				return EACCES;
			covered=MIN(end-cursor,descriptor_end-cursor);
			break;
		}
		if(!covered)return EFAULT;
		cursor+=covered;
	}
	return 0;
}

static int preserve_range(const char*name,uintn_t address,size_t size){
	size_t offset=address%PAGE_SIZE;
	int error=firmware_source_range(efi_rt.map.map,efi_rt.map.map_size,
		efi_rt.map.desc_size,address,size);
	if(error)return error;
	if(size>SIZE_MAX-offset-(PAGE_SIZE-1))return EOVERFLOW;
	error=mm_add_phy_mem_simple(name,MEM_FIRMWARE,round_down(address,PAGE_SIZE),round_up(offset+size,PAGE_SIZE),MEM_FLAG_READABLE);
	/* The entry and what it points to may share the pages. */
	return error==EEXIST?0:error;
}

void firmware_tables_preserve_boot(void){
	int r;
	if(!efi_rt.st||!efi_rt.st->entries||efi_rt.st->entries>256)return;
	size_t size=efi_rt.st->entries*sizeof(efi_configuration_table);
	uintn_t physical=(uintn_t)efi_rt.st->cfg_table;
	if(!physical||physical>UINTN_MAX-size)return;
	if((r=preserve_range("firmware-config",physical,size))!=0){
		log_warn("firmware configuration table 0x%"FMT_HN" unavailable: %s",
			physical,strerror(r));
		return;
	}
	efi_configuration_table*entries=(void*)mm_map_kernel_phy_mem(physical,size,MEM_FIRMWARE,(memory_map_flags){.num=MEM_FLAG_READABLE});
	if(!entries)return;
	for(size_t i=0;i<efi_rt.st->entries;i++){
		if(!memcmp(&entries[i].guid,&acpi_guid,sizeof(efi_guid))){
			acpi_preserve_boot_root((uintn_t)entries[i].table);
			continue;
		}
		bool version3=!memcmp(&entries[i].guid,&smbios3_guid,sizeof(efi_guid));
		if(!version3&&memcmp(&entries[i].guid,&smbios2_guid,sizeof(efi_guid)))continue;
		uintn_t entry_physical=(uintn_t)entries[i].table;
		log_info("firmware supplied SMBIOS%u entry at 0x%"FMT_HN,version3?3:2,entry_physical);
		size_t header_size=version3?sizeof(smbios3_entry):sizeof(smbios2_entry);
		if(!entry_physical||entry_physical>UINTN_MAX-header_size){
			log_warn("SMBIOS%u entry at 0x%"FMT_HN" is truncated",
				version3?3:2,entry_physical);
			continue;
		}
		if((r=firmware_source_range(efi_rt.map.map,efi_rt.map.map_size,
			efi_rt.map.desc_size,entry_physical,header_size))!=0){
			log_warn("SMBIOS%u entry at 0x%"FMT_HN" is not preserved: %s",
				version3?3:2,entry_physical,strerror(r));
			continue;
		}
		const void*header=(void*)mm_map_kernel_phy_mem(entry_physical,header_size,
			MEM_FIRMWARE,(memory_map_flags){.num=MEM_FLAG_READABLE});
		if(!header)continue;
		uint64_t address;
		size_t length,payload;
		if(version3){
			const smbios3_entry*entry_header=header;
			if(memcmp(entry_header->anchor,"_SM3_",5)||
				entry_header->length<sizeof(*entry_header))continue;
			length=entry_header->length,address=entry_header->address;
			payload=entry_header->maximum_size;
		}else{
			const smbios2_entry*entry_header=header;
			if(memcmp(entry_header->anchor,"_SM_",4)||
				entry_header->length<sizeof(*entry_header))continue;
			length=entry_header->length,address=entry_header->address;
			payload=entry_header->table_length;
		}
		if(length<header_size||length>64||!payload||
			payload>FIRMWARE_TABLE_MAX_SIZE-64||address>UINTN_MAX-payload)continue;
		if((r=firmware_source_range(efi_rt.map.map,efi_rt.map.map_size,
			efi_rt.map.desc_size,entry_physical,length))!=0){
			log_warn("SMBIOS%u entry at 0x%"FMT_HN" is truncated: %s",
				version3?3:2,entry_physical,strerror(r));
			continue;
		}
		const void*entry=header;
		if(length>header_size){
			entry=(void*)mm_map_kernel_phy_mem(entry_physical,length,
				MEM_FIRMWARE,(memory_map_flags){.num=MEM_FLAG_READABLE});
			if(!entry)continue;
		}
		if(firmware_checksum(entry,length))continue;
		if((r=preserve_range("firmware-smbios-entry",entry_physical,length))!=0){
			log_warn("SMBIOS%u entry at 0x%"FMT_HN" is not preserved: %s",
				version3?3:2,entry_physical,strerror(r));
			continue;
		}
		if((r=preserve_range("firmware-smbios-data",address,payload))!=0)
			log_warn("SMBIOS%u payload at 0x%"FMT_H64" is not preserved: %s",
				version3?3:2,address,strerror(r));
		else
			log_verb("preserved SMBIOS%u source payload at 0x%"FMT_H64,version3?3:2,address);
	}
}

static void publish_release(firmware_table*table){
	if(!table)return;
	int r=firmware_table_publish(table);
	if(r&&r!=EEXIST)log_warn("cannot publish source table: %s",strerror(r));
	firmware_table_unref(table);
}

static void*map_source(uintn_t address,size_t size,void**mapping){
	size_t offset=address%PAGE_SIZE;
	int r;
	if(!mapping||!size||size>SIZE_MAX-offset-(PAGE_SIZE-1)||address>UINTN_MAX-size)return NULL;
	if((r=firmware_source_range(efi_rt.map.map,efi_rt.map.map_size,
		efi_rt.map.desc_size,address,size))!=0){
		log_warn("firmware source 0x%"FMT_HN" (%zu bytes) unavailable: %s",
			address,size,strerror(r));
		return NULL;
	}
	*mapping=vmap_phys(
		round_down(address,PAGE_SIZE),round_up(offset+size,PAGE_SIZE),
		MEM_FIRMWARE,(memory_map_flags){.num=MEM_FLAG_READABLE}
	);
	if(!*mapping)return NULL;
	return (uint8_t*)*mapping+offset;
}

static firmware_table*capture_smbios(uint64_t physical,bool version3){
	uint8_t header[64]={0};
	void*mapping,*source;
	firmware_table*table;
	uint64_t address;
	size_t size,length,header_size;
	header_size=version3?sizeof(smbios3_entry):sizeof(smbios2_entry);
	if(physical>UINTN_MAX-header_size)return NULL;
	if(!(source=map_source(physical,header_size,&mapping)))return NULL;
	memcpy(header,source,header_size);
	vfree(mapping);
	if(version3){
		const smbios3_entry*entry=(const void*)header;
		length=entry->length,address=entry->address,size=entry->maximum_size;
		if(memcmp(header,"_SM3_",5)||length<sizeof(*entry))return NULL;
	}else{
		const smbios2_entry*entry=(const void*)header;
		length=entry->length,address=entry->address,size=entry->table_length;
		if(memcmp(header,"_SM_",4)||length<sizeof(*entry))return NULL;
	}
	if(length>sizeof(header)||!size||size>FIRMWARE_TABLE_MAX_SIZE-64||address>UINTN_MAX-size)return NULL;
	if(length>header_size){
		if(physical>UINTN_MAX-length)return NULL;
		if(!(source=map_source(physical,length,&mapping)))return NULL;
		memcpy(header,source,length);
		vfree(mapping);
	}
	if(firmware_checksum(header,length))return NULL;
	if(!(source=map_source(address,size,&mapping)))return NULL;
	table=firmware_table_capture_smbios(header,sizeof(header),source,size);
	vfree(mapping);
	if(table)log_info("inherited SMBIOS%u source at 0x%"FMT_H64,version3?3:2,physical);
	else log_warn("SMBIOS%u source validation failed: %s",version3?3:2,strerror(errno));
	return table;
}

int firmware_tables_init(void){
	int r=0;
	mutex_lock_uninterruptible(&boot_lock);
	if(initialized)goto done;
	if(fdt_address&&!fdt_check_header(fdt_address))publish_release(firmware_table_capture_fdt(fdt_address,fdt_totalsize(fdt_address)));
	if(efi_rt.st&&efi_rt.st->entries&&efi_rt.st->entries<=256){
		size_t size=efi_rt.st->entries*sizeof(efi_configuration_table);
		uintn_t address=(uintn_t)efi_rt.st->cfg_table;
		if(address&&address<=UINTN_MAX-size){
			void*mapping;
			efi_configuration_table*entries=map_source(address,size,&mapping);
			if(entries){
				for(size_t i=0;i<efi_rt.st->entries;i++){
					if(!memcmp(&entries[i].guid,&acpi_guid,sizeof(efi_guid)))(void)acpi_capture_boot_root((uintn_t)entries[i].table);
					if(!memcmp(&entries[i].guid,&smbios2_guid,sizeof(efi_guid)))publish_release(capture_smbios((uintn_t)entries[i].table,false));
					if(!memcmp(&entries[i].guid,&smbios3_guid,sizeof(efi_guid)))publish_release(capture_smbios((uintn_t)entries[i].table,true));
				}
				vfree(mapping);
			}
		}
	}
	firmware_table*existing=firmware_table_get(FIRMWARE_TABLE_SMBIOS3);
	firmware_table*legacy=firmware_table_get(FIRMWARE_TABLE_SMBIOS2);
	if(!existing&&!legacy){
		firmware_table*generated=firmware_table_generate_smbios();
		if(!generated){
			r=errno?:ENOMEM;
			goto done;
		}
		log_info("generated baseline SMBIOS3 source");
		publish_release(generated);
	}
	firmware_table_unref(existing),firmware_table_unref(legacy);
	if((r=smbios_description_start()))goto done;
	#if defined(__riscv)
	r=0;
	#else
	r=acpi_generate_boot_source();
	#endif
	if(r==EBUSY||r==EAGAIN)goto done;
	if(r){
		log_warn("cannot generate a complete ACPI source: %s",strerror(r));
		r=0;
	}
	initialized=true;
done:
	mutex_unlock(&boot_lock);
	return r;
}
