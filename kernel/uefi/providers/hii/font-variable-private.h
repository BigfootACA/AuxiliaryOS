/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_HII_FONT_VARIABLE_PRIVATE_H
#define KERNEL_UEFI_HII_FONT_VARIABLE_PRIVATE_H

#include"font-private.h"
#include<efi/protocols/hii_font_ex.h>
#include<efi/protocols/hii_font_glyph_generator.h>

typedef struct efi_hii_variable_glyph{
	efi_hii_glyph_info cell;
	uint8_t bits;
	const uint8_t*bitmap;
	size_t size;
	size_t block_size;
}efi_hii_variable_glyph;

/* Variable bitmaps are generator-defined; these helpers only determine bounds. */
extern efi_status efi_hii_variable_payload_size(const efi_hii_glyph_info*cell,unsigned bits,size_t*size);
extern efi_status efi_hii_variable_glyph_read(const uint8_t*bytes,size_t capacity,efi_hii_variable_glyph*glyph);
extern efi_status efi_hii_variable_font_package(
	const efi_font_info*font,uint16_t character,const efi_guid*guid,const uint8_t*block,size_t capacity,uint8_t**bytes,size_t*size
);

#endif
