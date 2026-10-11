/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TEST_EFI_FIRMWARE_PRIVATE_H
#define KERNEL_TEST_EFI_FIRMWARE_PRIVATE_H

#include"../../../uefi/dxe/firmware-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/task/pe-load.h>
#include<errno.h>

typedef struct firmware_fixture{
	uint8_t bytes[2048];
	size_t at;
	bool polarity;
}firmware_fixture;

extern const efi_guid efi_firmware_fixture_guid;
extern bool efi_firmware_check(bool success,const char*description);
extern void efi_firmware_fixture_init(firmware_fixture*fixture,bool polarity);
extern size_t efi_firmware_fixture_file(firmware_fixture*fixture,efi_ffs_file_state state,bool checksum,const void*data,size_t size);
extern void efi_firmware_fixture_header(firmware_fixture*fixture);
extern void efi_firmware_file_checksum(firmware_fixture*fixture,size_t offset);
extern void efi_firmware_volume_tests(void);
extern void efi_firmware_section_tests(void);
extern void efi_firmware_dependency_tests(void);
extern void efi_firmware_edk2_tests(void);

#endif
