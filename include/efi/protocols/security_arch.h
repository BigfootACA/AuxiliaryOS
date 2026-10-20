/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_SECURITY_ARCH_H
#define EFI_PROTOCOL_SECURITY_ARCH_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>
#include<efi/protocols/device_path.h>

#define EFI_SECURITY_ARCH_PROTOCOL_GUID {0xa46423e3,0x4617,0x49f1,{0xb9,0xff,0xd1,0xbf,0xa9,0x11,0x58,0x39}}

typedef struct efi_security_arch_protocol efi_security_arch_protocol;
typedef efi_status(efiapi*efi_security_file_authentication)(
	const efi_security_arch_protocol*protocol,uint32_t authentication,const efi_device_path_protocol*file
);

struct efi_security_arch_protocol{
	efi_security_file_authentication file_authentication_state;
};

static_assert(sizeof(efi_security_arch_protocol)==sizeof(void*),"PI Security architectural protocol ABI");
extern const efi_guid gEfiSecurityArchProtocolGuid;

#endif
