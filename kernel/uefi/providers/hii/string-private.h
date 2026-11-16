/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_HII_STRING_PRIVATE_H
#define KERNEL_UEFI_HII_STRING_PRIVATE_H

#include"database-private.h"
#include<efi/protocols/hii_string.h>

#define EFI_HII_STRING_UNIT_LIMIT (128U*1024U)
#define EFI_HII_LANGUAGE_LIMIT 4096U
#define EFI_HII_FONT_COUNT 256U
#define EFI_HII_STRING_DECODE_LIMIT (16U*1024U*1024U)

typedef enum efi_hii_text_control{
	EFI_HII_CONTROL_ESCAPE=0x7f,
	EFI_HII_CONTROL_FONT=0,
	EFI_HII_CONTROL_SIZE=1,
	EFI_HII_CONTROL_BOLD_ON=0x20,
	EFI_HII_CONTROL_DOUBLE_UNDERLINE_OFF=0x2b,
	EFI_HII_CONTROL_STYLE_BASE=0xf600,
	EFI_HII_CONTROL_FONT_BASE=0xf700,
	EFI_HII_CONTROL_SIZE_BASE=0xf800,
	EFI_HII_RESERVED_CHARACTER_FIRST=0xf000,
	EFI_HII_RESERVED_CHARACTER_LAST=0xfcff,
}efi_hii_text_control;

typedef struct efi_hii_string_entry{
	char16*text;
	size_t units;
	size_t allocation;
	uint16_t alias;
	uint8_t font;
}efi_hii_string_entry;

typedef struct efi_hii_string_extension{
	list node;
	size_t size;
	size_t before;
	uint8_t bytes[];
}efi_hii_string_extension;

typedef struct efi_hii_string_package{
	list node;
	struct efi_hii_strings*owner;
	uint8_t*prefix;
	size_t prefix_size;
	char*languages;
	efi_string_id language_name;
	efi_hii_string_entry*entries;
	size_t count;
	size_t capacity;
	efi_font_info*fonts[EFI_HII_FONT_COUNT];
	size_t font_sizes[EFI_HII_FONT_COUNT];
	list*extensions;
}efi_hii_string_package;

typedef struct efi_hii_strings{
	list*packages;
	size_t maximum;
	size_t decoded_bytes;
}efi_hii_strings;

extern efi_status efi_hii_scsu_decode(
	const uint8_t*bytes,size_t size,const char16*windows,char16**text,size_t*units,size_t*used,size_t*allocation
);
extern efi_status efi_hii_ucs2_decode(const uint8_t*bytes,size_t size,char16**text,size_t*units,size_t*used);
extern bool efi_hii_character_valid(uint32_t character);
extern bool efi_hii_text_unit_valid(const char16*text,size_t at,size_t units,bool pair);
extern efi_status efi_hii_strings_parse(const uint8_t*bytes,size_t size,efi_hii_strings*strings);
extern void efi_hii_strings_free(efi_hii_strings*strings);
extern efi_hii_string_entry*efi_hii_string_resolve(efi_hii_string_package*package,unsigned id);
extern efi_status efi_hii_string_entries_reserve(efi_hii_string_package*package,size_t count);
extern bool efi_hii_strings_charge(efi_hii_strings*strings,size_t size);
extern efi_status efi_hii_strings_serialize(efi_hii_list*record,efi_hii_strings*strings,uint8_t**bytes,size_t*size);
extern efi_status efi_hii_strings_create_package(efi_hii_strings*strings,const char*language,const char16*name,size_t units,unsigned id);
extern efi_status efi_hii_strings_font(efi_hii_database*state,efi_hii_string_package*package,const efi_font_info*font,size_t size,uint8_t*id);
extern bool efi_hii_language_valid(const char*language,bool array);
extern efi_hii_string_package*efi_hii_string_language(efi_hii_strings*strings,const char*language,bool fallback);
extern efi_status efi_hii_string_method(efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args);
extern efi_status efi_hii_browser_string_write(
	efi_hii_database*state,uintn_t handle,efi_string_id*id,const char16*text,size_t capacity
);
extern efi_status efi_hii_browser_string_read(
	efi_hii_database*state,uintn_t handle,efi_string_id id,char16*text,size_t capacity
);

#endif
