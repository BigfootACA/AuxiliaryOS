/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_HII_CONFIG_PRIVATE_H
#define KERNEL_UEFI_HII_CONFIG_PRIVATE_H

#include"database-private.h"
#include"ifr-private.h"
#include<efi/protocols/hii_config_routing.h>
#include<efi/protocols/hii_config_access.h>

#define EFI_HII_CONFIG_UNIT_LIMIT (256U*1024U)
#define EFI_HII_CONFIG_BLOCK_LIMIT (4U*1024U*1024U)

typedef struct efi_hii_config_header{
	efi_guid guid;
	char16*name;
	uint8_t*path;
	size_t path_size;
	size_t body;
	size_t content;
	size_t end;
	uint16_t alt;
	bool alternate;
}efi_hii_config_header;

typedef struct efi_hii_config_range{
	size_t start;
	size_t offset;
	size_t width;
	size_t value;
	size_t digits;
	size_t end;
}efi_hii_config_range;

typedef struct efi_hii_config_buffer{
	char16*text;
	size_t units;
	size_t capacity;
}efi_hii_config_buffer;

extern int efi_hii_config_hex(char16 character);
extern efi_status efi_hii_config_read(efi_hii_database*state,uintn_t address,char16**text,size_t*units);
extern const uint8_t*efi_hii_config_record_path(const efi_hii_list*record,size_t*size);
extern efi_status efi_hii_config_append(efi_hii_config_buffer*buffer,const char16*text,size_t units);
extern efi_status efi_hii_config_header_build(
	efi_hii_config_buffer*buffer,const efi_hii_ifr_store*store,const uint8_t*path,size_t size
);
extern efi_status efi_hii_config_emit(efi_hii_database*state,const char16*text,size_t units,uintn_t output);
extern efi_status efi_hii_config_header_read(const char16*text,size_t units,size_t start,efi_hii_config_header*header,size_t*error);
extern void efi_hii_config_header_free(efi_hii_config_header*header);
extern efi_status efi_hii_config_body(const char16*text,const efi_hii_config_header*header,bool response,size_t*error);
extern efi_status efi_hii_config_range_read(const char16*text,size_t units,size_t start,bool response,efi_hii_config_range*range);
extern efi_status efi_hii_config_progress(efi_hii_database*state,uintn_t output,uintn_t original,size_t index);
extern uint8_t efi_hii_config_value_byte(const char16*text,const efi_hii_config_range*range,size_t index);
extern efi_status efi_hii_config_range_encode(
	efi_hii_config_buffer*buffer,const char16*text,const efi_hii_config_range*range,const uint8_t*block,size_t size
);
extern efi_status efi_hii_config_variable(
	efi_hii_database*state,const char16*text,size_t start,const efi_hii_config_header*header,bool writing,
	efi_hii_config_buffer*result,size_t*error
);
extern efi_status efi_hii_config_variable_export(efi_hii_database*state,efi_hii_config_buffer*result,size_t*count);
extern efi_status efi_hii_config_variable_write(
	efi_hii_database*state,const efi_hii_ifr_store*store,const char16*text,size_t units,
	const void*initial,size_t initial_size
);
extern efi_status efi_hii_config_block(efi_hii_database*state,unsigned method,const uint64_t*args);
extern efi_status efi_hii_config_alt(efi_hii_database*state,const uint64_t*args);
extern efi_status efi_hii_config_method(efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args);

#endif
