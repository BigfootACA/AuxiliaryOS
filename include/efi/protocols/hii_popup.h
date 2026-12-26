/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_HII_POPUP_H
#define EFI_PROTOCOL_HII_POPUP_H

#include<efi/efi_hii.h>

#define EFI_HII_POPUP_PROTOCOL_GUID {0x4311edc0,0x6054,0x46d4,{0x9e,0x40,0x89,0x3e,0xa9,0x52,0xfc,0xcc}}
#define EFI_HII_POPUP_PROTOCOL_REVISION 1

typedef enum efi_hii_popup_style{
	EFI_HII_POPUP_STYLE_INFO,
	EFI_HII_POPUP_STYLE_WARNING,
	EFI_HII_POPUP_STYLE_ERROR,
}efi_hii_popup_style;

typedef enum efi_hii_popup_type{
	EFI_HII_POPUP_TYPE_OK,
	EFI_HII_POPUP_TYPE_OK_CANCEL,
	EFI_HII_POPUP_TYPE_YES_NO,
	EFI_HII_POPUP_TYPE_YES_NO_CANCEL,
}efi_hii_popup_type;

typedef enum efi_hii_popup_selection{
	EFI_HII_POPUP_SELECTION_OK,
	EFI_HII_POPUP_SELECTION_CANCEL,
	EFI_HII_POPUP_SELECTION_YES,
	EFI_HII_POPUP_SELECTION_NO,
}efi_hii_popup_selection;

typedef struct efi_hii_popup_protocol efi_hii_popup_protocol;
typedef efi_status(efiapi*efi_hii_create_popup)(
	const efi_hii_popup_protocol*protocol,efi_hii_popup_style style,efi_hii_popup_type type,
	efi_hii_handle handle,efi_string_id message,efi_hii_popup_selection*selection
);

struct efi_hii_popup_protocol{
	uint64_t revision;
	efi_hii_create_popup create_popup;
};

/*
 * UEFI Specification v2.10, Section 34.10 (EFI_HII_POPUP_PROTOCOL) and
 * Section 2.3.1 (natural data alignment): UINT64 Revision (align 8) +
 * EFI_HII_CREATE_POPUP CreatePopup (pointer) pads to 16 bytes on both
 * 64-bit and 32-bit (AAPCS / RV32) ABIs.
 */
static_assert(sizeof(efi_hii_popup_protocol)==16,"HII Popup ABI mismatch");
extern const efi_guid gEfiHiiPopupProtocolGuid;

#endif
