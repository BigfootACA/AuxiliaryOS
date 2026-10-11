/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_FORM_BROWSER2_H
#define EFI_PROTOCOL_FORM_BROWSER2_H

#include"hii_browser_types.h"

#define EFI_FORM_BROWSER2_PROTOCOL_GUID {0xb9d4c360,0xbcfb,0x4f9b,{0x92,0x98,0x53,0xc1,0x36,0x98,0x22,0x58}}
#define EFI_HII_PLATFORM_SETUP_FORMSET_GUID {0x93039971,0x8545,0x4b04,{0xb4,0x5e,0x32,0xeb,0x83,0x26,0x04,0x0e}}
#define EFI_HII_DRIVER_HEALTH_FORMSET_GUID {0xf22fc20c,0x8cf4,0x45eb,{0x8e,0x06,0xad,0x4e,0x50,0xb9,0x5d,0xd3}}
#define EFI_HII_USER_CREDENTIAL_FORMSET_GUID {0x337f4407,0x5aee,0x4b83,{0xb2,0xa7,0x4e,0xad,0xca,0x30,0x88,0xcd}}
#define EFI_HII_REST_STYLE_FORMSET_GUID {0x790217bd,0xbecf,0x485b,{0x91,0x70,0x5f,0xf7,0x11,0x31,0x8b,0x27}}

typedef struct efi_form_browser2_protocol efi_form_browser2_protocol;
typedef struct efi_screen_descriptor{
	uintn_t left_column;
	uintn_t right_column;
	uintn_t top_row;
	uintn_t bottom_row;
}efi_screen_descriptor;

typedef efi_status(efiapi*efi_send_form2)(
	const efi_form_browser2_protocol*protocol,efi_hii_handle*handles,uintn_t count,const efi_guid*formset,efi_form_id form,
	const efi_screen_descriptor*dimensions,efi_browser_action_request*action
);
typedef efi_status(efiapi*efi_browser_callback2)(
	const efi_form_browser2_protocol*protocol,uintn_t*size,efi_string data,bool retrieve,const efi_guid*guid,const char16*name
);

struct efi_form_browser2_protocol{
	efi_send_form2 send_form;
	efi_browser_callback2 browser_callback;
};

static_assert(sizeof(efi_form_browser2_protocol)==2*sizeof(void*),"FormBrowser2 protocol ABI mismatch");
static_assert(sizeof(efi_screen_descriptor)==4*sizeof(uintn_t),"FormBrowser2 screen descriptor ABI mismatch");
extern const efi_guid gEfiFormBrowser2ProtocolGuid;

#endif
