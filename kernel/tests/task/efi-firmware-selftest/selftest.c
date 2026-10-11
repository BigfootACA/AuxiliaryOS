/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-firmware-test"
#include"firmware-test-private.h"
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>

static unsigned passed,failed;
const efi_guid efi_firmware_fixture_guid={0x103c17ea,0x9e53,0x42be,{0xab,0xa7,0xf1,0x53,0x84,0xa6,0xa7,0x39}};

bool efi_firmware_check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

void efi_firmware_fixture_header(firmware_fixture*fixture){
	efi_fv_header*header=(void*)fixture->bytes;
	header->checksum=0;
	uint16_t sum=0;
	for(size_t i=0;i<header->header_length;i+=2){
		uint16_t value;
		memcpy(&value,fixture->bytes+i,sizeof(value));
		sum+=value;
	}
	header->checksum=-sum;
}

void efi_firmware_fixture_init(firmware_fixture*fixture,bool polarity){
	memset(fixture->bytes,polarity?0xff:0,sizeof(fixture->bytes));
	fixture->polarity=polarity;
	efi_fv_header header={
		.filesystem=EFI_FIRMWARE_FILE_SYSTEM2_GUID,
		.length=sizeof(fixture->bytes),
		.signature=EFI_FV_HEADER_SIGNATURE,
		.attributes=EFI_FVB_READ_STATUS|(polarity?EFI_FVB_ERASE_POLARITY:0),
		.header_length=sizeof(header)+2*sizeof(efi_fv_block_map),
		.revision=EFI_FV_HEADER_REVISION,
	};
	memcpy(fixture->bytes,&header,sizeof(header));
	efi_fv_block_map blocks[]={{1,sizeof(fixture->bytes)},{0,0}};
	memcpy(fixture->bytes+sizeof(header),blocks,sizeof(blocks));
	fixture->at=header.header_length;
	efi_firmware_fixture_header(fixture);
}

void efi_firmware_file_checksum(firmware_fixture*fixture,size_t offset){
	efi_ffs_header*header=(void*)(fixture->bytes+offset);
	size_t size=efi_fv_size24(header->size);
	size_t fixed=header->attributes&EFI_FFS_LARGE_FILE?sizeof(efi_ffs_header2):sizeof(*header);
	header->header_checksum=0;
	uint8_t sum=0;
	for(size_t i=0;i<fixed;i++)sum+=fixture->bytes[offset+i];
	header->header_checksum=-(sum-header->data_checksum-header->state);
	if(header->attributes&EFI_FFS_CHECKSUM){
		sum=0;
		for(size_t i=fixed;i<size;i++)sum+=fixture->bytes[offset+i];
		header->data_checksum=-sum;
	}
}

size_t efi_firmware_fixture_file(firmware_fixture*fixture,efi_ffs_file_state state,bool checksum,const void*data,size_t size){
	size_t at=fixture->at,total=sizeof(efi_ffs_header)+size;
	efi_ffs_header header={
		.name=efi_firmware_fixture_guid,
		.data_checksum=EFI_FFS_FIXED_CHECKSUM,
		.type=EFI_FV_FILE_DRIVER,
		.attributes=checksum?EFI_FFS_CHECKSUM:0,
		.size={total,total>>8,total>>16},
		.state=state|(state-1),
	};
	if(fixture->polarity)header.state=~header.state;
	memcpy(fixture->bytes+at,&header,sizeof(header));
	memcpy(fixture->bytes+at+sizeof(header),data,size);
	efi_firmware_file_checksum(fixture,at);
	fixture->at=round_up(at+total,8);
	return at;
}

static int firmware_selftest(void){
	file*fixture=NULL;
	if(file_open(NULL,&fixture,"/efi/fv-sample.fv",FILE_READ))return ENODEV;
	file_unref(fixture);
	passed=failed=0;
	efi_firmware_volume_tests();
	efi_firmware_section_tests();
	efi_firmware_dependency_tests();
	efi_firmware_edk2_tests();
	log_info("EFI firmware volume self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_firmware,"efi-firmware","Owned PI firmware volumes, sections and DXE dependencies",firmware_selftest,SELFTEST_ALLOW_ENODEV);
