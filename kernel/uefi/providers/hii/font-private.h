/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_HII_FONT_PRIVATE_H
#define KERNEL_UEFI_HII_FONT_PRIVATE_H

#include"database-private.h"
#include<efi/protocols/hii_font.h>

#define EFI_HII_FONT_METADATA_LIMIT (16U*1024U*1024U)
#define EFI_HII_GLYPH_PIXEL_LIMIT (1024U*1024U)
#define EFI_HII_FONT_NAME_UNIT_LIMIT 256U

typedef enum efi_hii_glyph_encoding{
	EFI_HII_GLYPH_BIT_ROWS,
	EFI_HII_GLYPH_WIDE_COLUMNS,
	EFI_HII_GLYPH_VARIABLE,
}efi_hii_glyph_encoding;

typedef struct efi_hii_glyph{
	uint16_t code;
	efi_hii_glyph_info cell;
	const uint8_t*bitmap;
	size_t size;
	size_t stride;
	efi_hii_glyph_encoding encoding;
	uint8_t bits;
	uint8_t attributes;
}efi_hii_glyph;

typedef struct efi_hii_font_package{
	list node;
	struct efi_hii_fonts*owner;
	const uint8_t*bytes;
	size_t size;
	char16*name;
	efi_hii_font_style style;
	efi_hii_glyph_info cell;
	efi_hii_glyph*glyphs;
	size_t count;
	size_t capacity;
	bool simple;
}efi_hii_font_package;

typedef struct efi_hii_fonts{
	list*packages;
	size_t metadata;
}efi_hii_fonts;

/* Borrow raw package bytes until the parsed index has been freed. */
extern efi_status efi_hii_fonts_parse(const uint8_t*bytes,size_t size,efi_hii_fonts*fonts);
extern void efi_hii_fonts_free(efi_hii_fonts*fonts);
extern const efi_hii_glyph*efi_hii_font_glyph_find(const efi_hii_font_package*font,uint16_t code);
extern efi_status efi_hii_glyph_coverage(const efi_hii_glyph*glyph,uint8_t**pixels,size_t*size);
extern bool efi_hii_fonts_have(const efi_hii_fonts*fonts,const efi_font_info*information);

#endif
