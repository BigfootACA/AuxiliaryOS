/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef EFI_FIXTURE_EL1_CONTRACT_H
#define EFI_FIXTURE_EL1_CONTRACT_H

#include<efi/efi_types.h>

#define EFI_EL1_READY_GUID {0xc385d9f1,0x65ad,0x4f7e,{0xa4,0xd9,0x0a,0x7e,0x94,0xa9,0xb1,0x58}}
#define EFI_EL1_FOREIGN_GUID {0xcb021e9b,0x79d2,0x4b17,{0x98,0xa5,0x4b,0x23,0xa6,0x18,0xd1,0xc2}}
typedef enum efi_el1_machine_value{
	EFI_EL1_CURRENT_EL=1U<<2,
	EFI_EL1_DAIF_MASK=15U<<6,
	EFI_EL1_SCTLR_M=1U<<0,
	EFI_EL1_SCTLR_C=1U<<2,
	EFI_EL1_SCTLR_I=1U<<12,
	EFI_EL1_PAGE_SIZE=4096,
	EFI_EL1_ALLOCATION_PAGES=512,
}efi_el1_machine_value;

typedef struct efi_el1_ready{
	uint64_t current_el;
	uint64_t daif;
}efi_el1_ready;

typedef struct efi_el1_foreign{
	uint64_t address;
}efi_el1_foreign;

#endif
