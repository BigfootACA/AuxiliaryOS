/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_HII_IMAGE_EX_H
#define EFI_PROTOCOL_HII_IMAGE_EX_H

#include<efi/protocols/hii_image.h>

#define EFI_HII_IMAGE_EX_PROTOCOL_GUID {0x1a1241e6,0x8f19,0x41a9,{0xbc,0x0e,0xe8,0xef,0x39,0xe0,0x65,0x46}}

typedef struct efi_hii_image_ex_protocol efi_hii_image_ex_protocol;

struct efi_hii_image_ex_protocol{
	efi_status(efiapi*new_image)(const efi_hii_image_ex_protocol*,efi_hii_handle,efi_image_id*,const efi_image_input*);
	efi_status(efiapi*get_image)(const efi_hii_image_ex_protocol*,efi_hii_handle,efi_image_id,efi_image_input*);
	efi_status(efiapi*set_image)(const efi_hii_image_ex_protocol*,efi_hii_handle,efi_image_id,const efi_image_input*);
	efi_status(efiapi*draw_image)(const efi_hii_image_ex_protocol*,efi_hii_draw_flags,const efi_image_input*,efi_image_output**,uintn_t,uintn_t);
	efi_status(efiapi*draw_image_id)(const efi_hii_image_ex_protocol*,efi_hii_draw_flags,efi_hii_handle,efi_image_id,efi_image_output**,uintn_t,uintn_t);
	efi_status(efiapi*get_image_info)(const efi_hii_image_ex_protocol*,efi_hii_handle,efi_image_id,efi_image_output*);
};

static_assert(sizeof(efi_hii_image_ex_protocol)==6*sizeof(void*),"HII ImageEx method ABI mismatch");

#endif
