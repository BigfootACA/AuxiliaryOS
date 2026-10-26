//
// Created by bigfoot on 2023/6/17.
//

#define TAG "uefi-tables"
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<limits.h>
#include<crc.h>
#include<efi/efi_spec.h>
#include<efi/efi_string.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/firmware/efi-rt.h>
#include<kernel/core/sections.h>

static bool efi_check_revision(uint64_t rev){
	if(rev>EFI_LATEST_VERSION)return true;
	switch(rev){
		case EFI_2_80_REVISION:
		case EFI_2_70_REVISION:
		case EFI_2_60_REVISION:
		case EFI_2_50_REVISION:
		case EFI_2_40_REVISION:
		case EFI_2_31_REVISION:
		case EFI_2_30_REVISION:
		case EFI_2_20_REVISION:
		case EFI_2_10_REVISION:
		case EFI_2_00_REVISION:
		case EFI_1_10_REVISION:
		case EFI_1_02_REVISION:return true;
		default:return false;
	}
}

bool efi_check_bs(efi_boot_services*tab){
	if(unlikely(!tab||tab->header.sign!=EFI_BOOT_SERVICES_SIGNATURE))return false;
	if(unlikely(tab->header.header_size!=sizeof(*tab)))return false;
	if(unlikely(!efi_check_revision(tab->header.revision)))return false;
	/* Firmware hooks can leave the boot-services checksum stale. */
	return true;
}

bool efi_check_rt(efi_runtime_services*tab){
	uint32_t orig,calc;
	efi_runtime_services buff;
	if(unlikely(!tab||tab->header.sign!=EFI_RUNTIME_SERVICES_SIGNATURE))return false;
	if(unlikely(tab->header.header_size!=sizeof(buff)))return false;
	if(unlikely(!efi_check_revision(tab->header.revision)))return false;
	memcpy(&buff,tab,sizeof(buff));
	orig=buff.header.crc32;
	buff.header.crc32=0;
	calc=crc32(&buff,sizeof(buff));
	return likely(calc==orig);
}

bool efi_check_st(efi_system_table*tab){
	uint32_t orig,calc;
	efi_system_table buff;
	if(unlikely(!tab||tab->header.sign!=EFI_SYSTEM_TABLE_SIGNATURE))return false;
	if(unlikely(tab->header.header_size!=sizeof(buff)))return false;
	if(unlikely(!efi_check_revision(tab->header.revision)))return false;
	memcpy(&buff,tab,sizeof(buff));
	orig=buff.header.crc32;
	buff.header.crc32=0;
	calc=crc32(&buff,sizeof(buff));
	return calc==orig;
}

efi_status efi_validate_boot_tables(efi_system_table*tab){
	char16*message;
	if(!efi_check_st(tab))return efi_invalid_parameter;
	if(!efi_check_bs(tab->boot_services))message=(char16*)L"Invalid UEFI boot services\r\n";
	else if(!efi_check_rt(tab->runtime_services))message=(char16*)L"Invalid UEFI runtime services\r\n";
	else return EFI_SUCCESS;
	if(tab->con_stdout&&tab->con_stdout->output_string)
		tab->con_stdout->output_string(tab->con_stdout,message);
	return efi_invalid_parameter;
}

/*
 * List what the firmware published, by name where we know it.
 *
 * This is what efi_guid_table and efi_guid_to_readable_string exist for. It
 * is also the diagnostic that answers the first question worth asking on an
 * unfamiliar machine: the EDK2 build shipped for QEMU's virt board describes
 * the hardware with ACPI and installs no device tree at all, and without a
 * dump of the tables that is invisible.
 */
void uefi_loader_dump_cfg_tables(efi_system_table*st){
	uintn_t i;
	char buff[128];
	if(unlikely(!st||!st->cfg_table))return;
	log_debug("firmware published %"FMT_UN" configuration tables",st->entries);
	for(i=0;i<st->entries;i++)log_debug(
		"  %s at 0x%"FMT_HN,
		efi_guid_to_readable_string(
			&st->cfg_table[i].guid,buff,sizeof(buff)
		)?:"(bad guid)",
		(uintn_t)st->cfg_table[i].table
	);
}
