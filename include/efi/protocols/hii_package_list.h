/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_HII_PACKAGE_LIST_H
#define EFI_PROTOCOL_HII_PACKAGE_LIST_H

#include<efi/efi_hii.h>

#define EFI_HII_PACKAGE_LIST_PROTOCOL_GUID {0x6a1ee763,0xd47a,0x43b4,{0xaa,0xbe,0xef,0x1d,0xe2,0xab,0x56,0xfc}}
#define EFI_HII_PACKAGE_LENGTH_MASK UINT32_C(0x00ffffff)
#define EFI_HII_PACKAGE_TYPE_SHIFT 24U

typedef efi_hii_package_list_header efi_hii_package_list_protocol;

extern const efi_guid gEfiHiiPackageListProtocolGuid;

#endif
