/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_HII_FONT_RENDER_PRIVATE_H
#define KERNEL_UEFI_HII_FONT_RENDER_PRIVATE_H

#include"font-private.h"
#include"string-private.h"
#include"image-private.h"
#include<kernel/video/font.h>

#define EFI_HII_TEXT_UNIT_LIMIT 16384U
#define EFI_HII_CATALOG_LIMIT 1024U

typedef struct efi_hii_font_request{
	efi_graphics_output_blt_pixel foreground;
	efi_graphics_output_blt_pixel background;
	efi_font_info_mask mask;
	efi_hii_font_style style;
	uint16_t size;
	char16 name[EFI_HII_FONT_NAME_UNIT_LIMIT];
}efi_hii_font_request;

typedef struct efi_hii_font_choice{
	list node;
	efi_hii_font_package*package;
	uintn_t handle;
	size_t offset;
}efi_hii_font_choice;

typedef struct efi_hii_font_catalog{
	efi_hii_fonts fonts;
	list*choices;
	list*copies;
	size_t count;
}efi_hii_font_catalog;

typedef struct efi_hii_font_cursor{
	list node;
	uintn_t token;
	uintn_t handle;
	size_t offset;
	uint64_t fingerprint;
	bool system;
}efi_hii_font_cursor;

typedef struct efi_hii_render_glyph{
	efi_hii_glyph_info cell;
	uint8_t*coverage;
	unsigned ink_right;
	unsigned ink_bottom;
	bool nonspacing;
	bool unknown;
}efi_hii_render_glyph;

typedef struct efi_hii_text_item{
	efi_hii_render_glyph glyph;
	efi_graphics_output_blt_pixel foreground;
	efi_graphics_output_blt_pixel background;
	int64_t x;
	size_t row;
	bool visible;
	bool line_break;
	bool break_before;
	bool break_after;
}efi_hii_text_item;

typedef struct efi_hii_text_row{
	size_t start;
	size_t end;
	int64_t width;
	int64_t ascent;
	int64_t descent;
	size_t y;
}efi_hii_text_row;

typedef struct efi_hii_text_layout{
	efi_hii_text_item*items;
	size_t units;
	efi_hii_text_row*rows;
	size_t row_count;
	size_t width;
	size_t height;
}efi_hii_text_layout;

extern efi_status efi_hii_font_catalog_create(efi_hii_database*state,efi_hii_font_catalog*catalog);
extern efi_status efi_hii_font_catalog_snapshot(efi_hii_database*state,efi_hii_font_catalog*catalog);
extern void efi_hii_font_catalog_free(efi_hii_font_catalog*catalog);
extern efi_status efi_hii_font_request_read(efi_hii_database*state,uintn_t address,efi_hii_font_request*request);
/* Style, size and name of font, the name cut to what a request holds. */
extern void efi_hii_font_request_set(efi_hii_font_request*request,const efi_font_info*font);
extern efi_status efi_hii_font_text_read(efi_hii_database*state,uintn_t address,char16**text,size_t*units);
extern const efi_hii_font_choice*efi_hii_font_select(const efi_hii_font_catalog*catalog,const efi_hii_font_request*request);
extern bool efi_hii_font_choice_first(const efi_hii_font_catalog*catalog,const efi_hii_font_choice*choice);
extern const efi_hii_glyph*efi_hii_font_catalog_glyph(const efi_hii_font_catalog*catalog,const efi_hii_font_choice*choice,uint16_t code);
extern efi_status efi_hii_font_render_glyph(
	const efi_hii_font_catalog*catalog,const efi_hii_font_request*request,uint16_t character,bool replace,efi_hii_render_glyph*glyph
);
extern efi_status efi_hii_font_glyph_metrics(
	const efi_hii_font_catalog*catalog,const efi_hii_font_request*request,uint16_t character,efi_hii_glyph_info*cell
);
extern efi_status efi_hii_font_method(efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args);
extern efi_status efi_hii_font_info(efi_hii_database*state,const uint64_t*args);
extern efi_status efi_hii_font_get_glyph(efi_hii_database*state,const uint64_t*args);
extern efi_status efi_hii_font_string(efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args);
extern void efi_hii_font_cursors_clear(efi_hii_database*state);
extern efi_status efi_hii_text_prepare(
	const efi_hii_font_catalog*catalog,const efi_hii_font_request*request,const char16*text,size_t units,
	const efi_hii_string_package*package,uint32_t flags,size_t width,efi_hii_text_layout*layout
);
extern void efi_hii_text_layout_free(efi_hii_text_layout*layout);
extern efi_status efi_hii_text_initialize(size_t units,efi_hii_text_layout*layout);
extern bool efi_hii_text_character(
	efi_hii_font_request*request,const char16*text,size_t index,size_t units,const efi_hii_string_package*package,uint32_t flags,efi_hii_text_item*item
);
extern efi_status efi_hii_text_arrange(efi_hii_text_layout*layout,size_t default_height,uint32_t flags,size_t width);

#endif
