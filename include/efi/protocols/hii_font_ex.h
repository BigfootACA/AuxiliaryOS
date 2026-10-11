/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_HII_FONT_EX_H
#define EFI_PROTOCOL_HII_FONT_EX_H

#include"hii_font.h"

#define EFI_HII_FONT_EX_PROTOCOL_GUID {0x849e6875,0xdb35,0x4df8,{0xb4,0x1e,0xc8,0xf3,0x37,0x18,0x07,0x3f}}

typedef struct efi_hii_font_ex_protocol efi_hii_font_ex_protocol;

typedef efi_status(efiapi*efi_hii_string_to_image_ex)(
	const efi_hii_font_ex_protocol*protocol,efi_hii_out_flags flags,const efi_string string,const efi_font_display_info*info,
	efi_image_output**image,uintn_t x,uintn_t y,efi_hii_row_info**rows,uintn_t*row_count,uintn_t*columns
);
typedef efi_status(efiapi*efi_hii_string_id_to_image_ex)(
	const efi_hii_font_ex_protocol*protocol,efi_hii_out_flags flags,efi_hii_handle list,efi_string_id id,const char8*language,
	const efi_font_display_info*info,efi_image_output**image,uintn_t x,uintn_t y,efi_hii_row_info**rows,uintn_t*row_count,uintn_t*columns
);
typedef efi_status(efiapi*efi_hii_get_glyph_ex)(
	const efi_hii_font_ex_protocol*protocol,char16 character,const efi_font_display_info*info,efi_image_output**image,uintn_t*baseline
);
typedef efi_status(efiapi*efi_hii_get_font_info_ex)(
	const efi_hii_font_ex_protocol*protocol,efi_font_handle*handle,const efi_font_display_info*input,efi_font_display_info**output,const efi_string text
);
typedef efi_status(efiapi*efi_hii_get_glyph_info)(
	const efi_hii_font_ex_protocol*protocol,char16 character,const efi_font_display_info*font,efi_hii_glyph_info*glyph
);

struct efi_hii_font_ex_protocol{
	efi_hii_string_to_image_ex string_to_image_ex;
	efi_hii_string_id_to_image_ex string_id_to_image_ex;
	efi_hii_get_glyph_ex get_glyph_ex;
	efi_hii_get_font_info_ex get_font_info_ex;
	efi_hii_get_glyph_info get_glyph_info;
};

static_assert(sizeof(efi_hii_font_ex_protocol)==5*sizeof(void*),"HII FontEx method ABI mismatch");
static_assert(offsetof(efi_hii_font_ex_protocol,get_glyph_info)==4*sizeof(void*),"HII FontEx geometry method offset mismatch");
extern const efi_guid gEfiHiiFontExProtocolGuid;

#endif
