/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "acpi-tables"
#include"acpi-private.h"
#include<kernel/firmware/acpi-boot.h>
#include<efi/efi_spec.h>
#include<kernel/firmware/efi-rt.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/mm/fault.h>

#define ACPI_EFI_PAGE_SIZE 4096U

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

static int source_range(uint64_t address,size_t size){
	if(!efi_rt.map.map||efi_rt.map.desc_size<sizeof(efi_memory_descriptor))return ENOENT;
	if(!address||!size||address>UINTN_MAX-size)return EOVERFLOW;
	while(size){
		efi_memory_descriptor*descriptor;
		size_t count=0;
		FOREACH_MAP(descriptor,&efi_rt.map){
			uint64_t start=descriptor->physical_start.uintn;
			if(descriptor->pages>UINT64_MAX/ACPI_EFI_PAGE_SIZE)continue;
			uint64_t bytes=descriptor->pages*ACPI_EFI_PAGE_SIZE;
			if(address<start||address-start>=bytes)continue;
			if(!source_type(descriptor->type)||(descriptor->attribute&EFI_MEMORY_RP))return EACCES;
			count=MIN(size,bytes-(address-start));
			break;
		}
		if(!count)return EFAULT;
		address+=count;
		size-=count;
	}
	return 0;
}

static int preserve_node(void*context,acpi_region_kind kind,uint64_t address,size_t size){
	(void)context;
	(void)kind;
	size_t offset=address%PAGE_SIZE;
	if(size>SIZE_MAX-offset-(PAGE_SIZE-1))return EOVERFLOW;
	return mm_add_phy_mem_simple(
		"firmware-acpi",MEM_FIRMWARE,round_down(address,PAGE_SIZE),
		round_up(offset+size,PAGE_SIZE),MEM_FLAG_READABLE
	);
}

static int early_read(void*context,uint64_t address,void*buffer,size_t size){
	(void)context;
	int error=source_range(address,size);
	if(error)return error;
	uintn_t mapping=mm_map_kernel_phy_mem(address,size,MEM_FIRMWARE,(memory_map_flags){.num=MEM_FLAG_READABLE});
	if(!mapping)return ENOMEM;
	memcpy(buffer,(void*)mapping,size);
	return 0;
}

static int read_source(void*context,uint64_t address,void*buffer,size_t size){
	(void)context;
	int error=source_range(address,size);
	if(error)return error;
	size_t offset=address%PAGE_SIZE;
	if(size>SIZE_MAX-offset-(PAGE_SIZE-1))return EOVERFLOW;
	void*mapping=vmap_phys(
		round_down(address,PAGE_SIZE),round_up(offset+size,PAGE_SIZE),
		MEM_FIRMWARE,(memory_map_flags){.num=MEM_FLAG_READABLE}
	);
	if(!mapping)return ENOMEM;
	memcpy(buffer,(uint8_t*)mapping+offset,size);
	vfree(mapping);
	return 0;
}

void acpi_preserve_boot_root(uint64_t root){
	int error=acpi_source_walk(root,early_read,preserve_node,NULL);
	if(error)log_warn("cannot preserve ACPI source at 0x%"FMT_H64": %s",root,strerror(error));
	else log_info("preserved ACPI source at 0x%"FMT_H64,root);
}

int acpi_capture_boot_root(uint64_t root){
	acpi_snapshot*snapshot=acpi_snapshot_capture(root,read_source,NULL);
	if(!snapshot){
		int error=errno?:EINVAL;
		log_warn("ACPI source validation failed at 0x%"FMT_H64": %s",root,strerror(error));
		return error;
	}
	int error=acpi_snapshot_publish(snapshot);
	if(!error)log_info(
		"inherited ACPI source at 0x%"FMT_H64" reclaim=%zu NVS=%zu",root,
		acpi_snapshot_size(snapshot,ACPI_REGION_RECLAIM),acpi_snapshot_size(snapshot,ACPI_REGION_NVS)
	);
	acpi_snapshot_unref(snapshot);
	return error;
}
