/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_HII_FONT_TEXT_PRIVATE_H
#define KERNEL_UEFI_HII_FONT_TEXT_PRIVATE_H

#include"font-render-private.h"
struct efi_hii_string_package;
struct efi_font_info;
extern efi_status efi_hii_font_ex_string_id_resolve(
	struct efi_hii_string_package*package,uint64_t id,struct efi_font_info**font
);

typedef struct efi_hii_font_text_result{
	uintn_t row_address;
	uintn_t count_address;
	uintn_t column_address;
	uintn_t pool;
	efi_hii_row_info*rows;
	size_t count;
	uintn_t*columns;
	size_t units;
}efi_hii_font_text_result;

extern efi_status efi_hii_font_text_complete(efi_domain*domain,void*data,efi_status status);
extern efi_status efi_hii_font_string_resolve(
	efi_hii_database*state,const uint64_t*args,efi_hii_strings*strings,efi_hii_string_package**package,char16**text,size_t*units
);
extern efi_status efi_hii_font_text_paint(
	efi_hii_text_layout*layout,const efi_hii_font_request*request,uint32_t flags,size_t width,size_t height,
	size_t margin,efi_image_input*image,uint8_t**coverage,efi_hii_font_text_result*result
);
extern void efi_hii_font_paint_item(
	const efi_hii_text_layout*layout,const efi_hii_text_item*item,uint32_t flags,size_t margin,efi_image_input*image,uint8_t*coverage,bool background_only
);

#endif
