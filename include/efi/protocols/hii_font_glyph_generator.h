/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_HII_FONT_GLYPH_GENERATOR_H
#define EFI_PROTOCOL_HII_FONT_GLYPH_GENERATOR_H

#include"hii_font.h"

#define EFI_HII_FONT_GLYPH_GENERATOR_PROTOCOL_GUID {0xf7102853,0x7787,0x4dc2,{0xa8,0xa8,0x21,0xb5,0xdd,0x05,0xc8,0x9b}}

typedef struct efi_hii_font_glyph_generator_protocol efi_hii_font_glyph_generator_protocol;

typedef enum efi_hii_variable_glyph_bits{
	GIBT_VARIABILITY_BLOCK_1_BIT=1,
	GIBT_VARIABILITY_BLOCK_2_BIT=2,
	GIBT_VARIABILITY_BLOCK_4_BIT=4,
	GIBT_VARIABILITY_BLOCK_8_BIT=8,
	GIBT_VARIABILITY_BLOCK_16_BIT=16,
	GIBT_VARIABILITY_BLOCK_24_BIT=24,
	GIBT_VARIABILITY_BLOCK_32_BIT=32,
}efi_hii_variable_glyph_bits;

typedef efi_status(efiapi*efi_hii_generate_glyph)(
	const efi_hii_font_glyph_generator_protocol*protocol,char16 character,const efi_font_display_info*font,efi_hii_gibt_variability_block*block
);
typedef efi_status(efiapi*efi_hii_generate_glyph_image)(
	const efi_hii_font_glyph_generator_protocol*protocol,const efi_hii_glyph_info*cell,uint8_t*bitmap,
	const efi_font_display_info*font,efi_image_output*image,int32_t*x,int32_t*y,bool transparent
);

struct efi_hii_font_glyph_generator_protocol{
	efi_hii_generate_glyph generate_glyph;
	efi_hii_generate_glyph_image generate_glyph_image;
};

static_assert(sizeof(efi_hii_font_glyph_generator_protocol)==2*sizeof(void*),"HII glyph generator method ABI mismatch");
static_assert(offsetof(efi_hii_gibt_variability_block,bitmap)==12,"HII variable bitmap offset mismatch");
extern const efi_guid gEfiHiiFontGlyphGeneratorProtocolGuid;

#endif
