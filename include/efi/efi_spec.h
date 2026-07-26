//
// Created by bigfoot on 2023/4/1.
//

#ifndef EFI_WRAPPER_EFI_SPEC_H
#define EFI_WRAPPER_EFI_SPEC_H
#include<string.h>
#include"efi_types.h"
#include"efi_status.h"
#include"dxe_services.h"
#include"runtime_services.h"
#include"system_table.h"
#include"boot_services.h"
#define EFI_2_80_REVISION ((2<<16)|(80))
#define EFI_2_70_REVISION ((2<<16)|(70))
#define EFI_2_60_REVISION ((2<<16)|(60))
#define EFI_2_50_REVISION ((2<<16)|(50))
#define EFI_2_40_REVISION ((2<<16)|(40))
#define EFI_2_31_REVISION ((2<<16)|(31))
#define EFI_2_30_REVISION ((2<<16)|(30))
#define EFI_2_20_REVISION ((2<<16)|(20))
#define EFI_2_10_REVISION ((2<<16)|(10))
#define EFI_2_00_REVISION ((2<<16)|(00))
#define EFI_1_10_REVISION ((1<<16)|(10))
#define EFI_1_02_REVISION ((1<<16)|(02))
#define EFI_LATEST_VERSION EFI_2_80_REVISION
#define EFI_SPECIFICATION_VERSION EFI_2_70_REVISION
static inline bool efi_guid_equals(const efi_guid*guid1,const efi_guid*guid2){
	return guid1&&guid2&&memcmp(guid1,guid2,sizeof(efi_guid))==0;
}
extern bool efi_timestamp_to_time(time_t in,efi_time*out);
typedef efiapi efi_status(*efi_image_entry_point)(
	efi_handle image_handle,
	efi_system_table*system_table
);
#endif //EFI_WRAPPER_EFI_SPEC_H
