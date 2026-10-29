/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_DXE_FIXTURE_CONTRACT_H
#define EFI_DXE_FIXTURE_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/dxe_services.h>
#include<efi/protocols/loaded_image.h>
#include<efi/protocols/firmware_volume2.h>
#include<efi/protocols/security_arch.h>

#define DXE_CONTROL_GUID {0x73d0f415,0xab32,0x4899,{0xb1,0x55,0xc3,0xf6,0x3c,0xd4,0x62,0x5a}}
#define DXE_TOKEN_GUID {0x12345678,0x1111,0x2222,{0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa}}
#define DXE_FILE_GUID(id) {0x53a1de00,0x1111,0x2222,{0x33,0x44,0x55,0x66,0x77,0x88,0x99,(id)}}

typedef enum dxe_fixture_driver{
	DXE_CONSUMER=1,
	DXE_BEFORE,
	DXE_PROVIDER,
	DXE_AFTER,
	DXE_SOR,
	DXE_BARRIER,
	DXE_DENIED,
	DXE_FAILURE,
	DXE_CHILD,
	DXE_APRIORI,
	DXE_TE=12,
}dxe_fixture_driver;

typedef struct dxe_fixture_control{
	efi_dxe_services*services;
	efi_handle parent;
	unsigned entries[32];
	efi_handle images[32];
	unsigned count;
	unsigned authentication_calls;
	unsigned denied_calls;
	unsigned notifications;
	unsigned unloads;
	efi_status recursive_status;
	efi_status validation_status;
	bool unload_failure;
}dxe_fixture_control;

extern void*memcpy(void*destination,const void*source,size_t size);
extern void*memset(void*destination,int value,size_t size);

#endif
