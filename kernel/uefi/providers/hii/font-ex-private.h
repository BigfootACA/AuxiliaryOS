/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_HII_FONT_EX_PRIVATE_H
#define KERNEL_UEFI_HII_FONT_EX_PRIVATE_H

#include"font-text-private.h"
#include"font-variable-private.h"

typedef enum efi_hii_font_ex_phase{
	EFI_FONT_EX_SCAN,
	EFI_FONT_EX_GENERATE,
	EFI_FONT_EX_NOTIFY,
	EFI_FONT_EX_PROBE_DARK,
	EFI_FONT_EX_PROBE_LIGHT,
	EFI_FONT_EX_READ_SCREEN,
	EFI_FONT_EX_PAINT,
}efi_hii_font_ex_phase;

typedef struct efi_hii_font_generator_info{
	efi_graphics_output_blt_pixel foreground;
	efi_graphics_output_blt_pixel background;
	efi_font_info_mask mask;
	efi_hii_font_style style;
	uint16_t size;
	char16 name[EFI_HII_FONT_NAME_UNIT_LIMIT];
}efi_hii_font_generator_info;

typedef struct efi_hii_font_generator_args{
	efi_hii_glyph_info cell;
	int32_t x;
	int32_t y;
	efi_image_output image;
	efi_hii_font_generator_info font;
}efi_hii_font_generator_args;

static_assert(offsetof(efi_hii_font_generator_info,name)==offsetof(efi_font_display_info,font_info.name),"generator font ABI mismatch");

typedef struct efi_hii_external_glyph{
	efi_hii_font_request request;
	efi_protocol_view view;
	efi_image_record*provider;
	efi_image_record*raster_provider;
	uint8_t*raw;
	size_t size;
	bool selected;
	bool generated;
}efi_hii_external_glyph;

typedef struct efi_hii_font_ex_call{
	efi_hii_font_ex_phase phase;
	unsigned method;
	uint64_t args[12];
	efi_hii_font_request initial;
	efi_hii_font_request current;
	efi_hii_font_catalog catalog;
	efi_hii_strings strings;
	efi_hii_string_package*package;
	char16*text;
	size_t units;
	size_t index;
	size_t charge;
	efi_hii_text_layout layout;
	efi_hii_external_glyph**external;
	efi_protocol_view*views;
	size_t count;
	size_t cursor;
	efi_memory_region*parameters;
	efi_memory_region*raw;
	efi_memory_region*scratch;
	efi_memory_region*screen;
	efi_hii_operation*notification;
	efi_image_record*screen_provider;
	uintn_t screen_function;
	efi_image_output destination;
	efi_image_input canvas;
	uint8_t*coverage;
	efi_hii_font_text_result*result;
	uint32_t flags;
	uintn_t output;
	uintn_t target;
	uintn_t x;
	uintn_t y;
	size_t width;
	size_t height;
	size_t margin;
	bool single;
	bool geometry;
	bool generated;
}efi_hii_font_ex_call;

extern efi_status efi_hii_font_ex_method(efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args);
extern bool efi_hii_font_ex_id_valid(efi_hii_string_package*package,uint64_t id);
extern efi_status efi_hii_font_ex_string_id_resolve(efi_hii_string_package*package,uint64_t id,efi_font_info**font);
extern efi_status efi_hii_font_ex_advance(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation);
extern efi_status efi_hii_font_generator_begin(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation);
extern efi_status efi_hii_font_generator_resume(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation,efi_status status);
extern efi_status efi_hii_font_generator_draw(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation);
extern efi_status efi_hii_font_generated_publish(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation);
extern efi_status efi_hii_font_generated_resume(efi_provider_call*call,efi_hii_database*state,efi_hii_font_ex_call*operation);
extern void efi_hii_font_generator_release(efi_domain*domain,efi_hii_font_ex_call*operation);
extern efi_status efi_hii_font_glyph_emit(
	efi_hii_database*state,const efi_hii_font_request*request,const efi_hii_render_glyph*glyph,
	const efi_graphics_output_blt_pixel*pixels,uintn_t output,uintn_t baseline_address
);

#endif
