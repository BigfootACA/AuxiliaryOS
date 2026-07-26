//
// Created by bigfoot on 2023/6/17.
//

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<limits.h>
#include<crc.h>
#include<efi/efi_spec.h>
#include<kernel/fdt.h>
#include<kernel/efi-rt.h>
#include<kernel/sections.h>

void efi_table_calc_sum(void*table,size_t len){
	uint32_t sum;
	efi_table_header*hdr=table;
	if(unlikely(!table||len<sizeof(efi_table_header)))return;
	hdr->crc32=0;
	sum=crc32(hdr,len);
	hdr->crc32=sum;
}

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
	uint32_t orig,calc;
	efi_boot_services buff;
	if(unlikely(!tab||tab->header.sign!=EFI_BOOT_SERVICES_SIGNATURE))return false;
	if(unlikely(tab->header.header_size!=sizeof(buff)))return false;
	if(unlikely(!efi_check_revision(tab->header.revision)))return false;
	memcpy(&buff,tab,sizeof(buff));
	orig=buff.header.crc32;
	buff.header.crc32=0;
	calc=crc32(&buff,sizeof(buff));
	return likely(calc==orig);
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
