/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_HII_IFR_PRIVATE_H
#define KERNEL_UEFI_HII_IFR_PRIVATE_H

#include"database-private.h"
#include<efi/efi_ifr.h>

#define EFI_HII_IFR_METADATA_LIMIT (8U*1024U*1024U)
#define EFI_HII_IFR_SCOPE_LIMIT 128U
#define EFI_HII_IFR_OPCODE_LIMIT 65536U

typedef enum efi_hii_varstore_kind{
	EFI_HII_VARSTORE_BUFFER,
	EFI_HII_VARSTORE_NAME_VALUE,
	EFI_HII_VARSTORE_EFI,
}efi_hii_varstore_kind;

typedef struct efi_hii_ifr_store{
	list node;
	efi_hii_varstore_kind kind;
	efi_varstore_id id;
	efi_guid guid;
	uint16_t size;
	uint32_t attributes;
	char16*name;
}efi_hii_ifr_store;

typedef struct efi_hii_ifr_form{
	list node;
	efi_form_id id;
	efi_string_id title;
}efi_hii_ifr_form;

typedef struct efi_hii_ifr_set{
	list node;
	efi_guid guid;
	efi_string_id title;
	efi_string_id help;
	efi_guid classes[3];
	unsigned class_count;
	list*stores;
	list*forms;
}efi_hii_ifr_set;

typedef struct efi_hii_ifr{
	list*sets;
	size_t metadata;
	size_t opcodes;
}efi_hii_ifr;

extern efi_status efi_hii_ifr_parse(const uint8_t*bytes,size_t size,efi_hii_ifr*ifr);
extern void efi_hii_ifr_free(efi_hii_ifr*ifr);
extern efi_hii_ifr_store*efi_hii_ifr_store_find(const efi_hii_ifr_set*set,efi_varstore_id id);

#endif
