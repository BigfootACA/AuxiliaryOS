/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_LIBS_LIBCDEDIT_BCDEDIT_H
#define AUXILIARYOS_LIBS_LIBCDEDIT_BCDEDIT_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define BCD_GUID_SIZE 16U
#define BCD_DEVICE_SIZE 0x58U
/* Windows LOCALE_NAME_MAX_LENGTH is 85 wide characters including the NUL. */
#define BCD_LOCALE_MAX_LENGTH 84U

typedef struct bcd_guid{
	uint8_t bytes[BCD_GUID_SIZE];
}bcd_guid;

typedef enum bcd_format{
	BCD_FORMAT_DEVICE=0x1,
	BCD_FORMAT_STRING=0x2,
	BCD_FORMAT_OBJECT=0x3,
	BCD_FORMAT_OBJECT_LIST=0x4,
	BCD_FORMAT_INTEGER=0x5,
	BCD_FORMAT_BOOLEAN=0x6,
	BCD_FORMAT_INTEGER_LIST=0x7,
}bcd_format;

typedef enum bcd_class{
	BCD_CLASS_LIBRARY=0x1,
	BCD_CLASS_APPLICATION=0x2,
	BCD_CLASS_DEVICE=0x3,
	BCD_CLASS_OEM=0x5,
}bcd_class;

typedef enum bcd_device_type{
	BCD_DEVICE_DISK=0,
	BCD_DEVICE_LEGACY_PARTITION=2,
	BCD_DEVICE_SERIAL=3,
	BCD_DEVICE_UDP=4,
	BCD_DEVICE_BOOT=5,
	BCD_DEVICE_PARTITION=6,
	BCD_DEVICE_LOCATE=8,
}bcd_device_type;

typedef enum bcd_local_device_type{
	BCD_LOCAL_DEVICE=0,
	BCD_LOCAL_FLOPPY=1,
	BCD_LOCAL_CDROM=2,
	BCD_LOCAL_RAMDISK=3,
	BCD_LOCAL_FILE=5,
	BCD_LOCAL_VIRTUAL_DISK=6,
}bcd_local_device_type;

typedef struct bcd_device{
	bcd_guid parent;
	uint8_t type;
	uint8_t local_type;
	uint64_t flags;
	uint64_t size;
	bcd_guid partition;
	bcd_guid disk;
	uint32_t partition_style;
	uint32_t disk_signature;
	uint64_t partition_offset;
	uint8_t raw[BCD_DEVICE_SIZE];
	uint8_t*payload;
	size_t length;
}bcd_device;

typedef enum bcd_device_kind{
	BCD_DEVICE_KIND_UNKNOWN,
	BCD_DEVICE_KIND_BOOT,
	BCD_DEVICE_KIND_GPT_PARTITION,
	BCD_DEVICE_KIND_MBR_PARTITION,
	BCD_DEVICE_KIND_GPT_DISK,
	BCD_DEVICE_KIND_MBR_DISK,
	BCD_DEVICE_KIND_WIM,
	BCD_DEVICE_KIND_VHD,
	BCD_DEVICE_KIND_LOCATE,
}bcd_device_kind;

typedef struct bcd_boot_info{
	char*description;
	char*locale;
	bool has_timeout;
	uint32_t timeout;
	bool display_boot_menu;
	bool no_error_display;
	bool attempt_resume;
	bool process_custom_actions_first;
	bool persist_boot_sequence;
	bool disable_integrity_checks;
	bool display_advanced_options;
	bool display_options_edit;
	bool has_default_object;
	bcd_guid default_object;
	bool has_resume_object;
	bcd_guid resume_object;
	bool has_display_order;
	bcd_guid*display_order;
	size_t display_order_count;
	bool has_boot_sequence;
	bcd_guid*boot_sequence;
	size_t boot_sequence_count;
	bool has_tools_display_order;
	bcd_guid*tools_display_order;
	size_t tools_display_order_count;
}bcd_boot_info;

typedef struct bcd_store bcd_store;
typedef struct bcd_object bcd_object;
typedef struct bcd_element bcd_element;

extern bool bcd_guid_parse(const char*text,bcd_guid*guid);
extern char*bcd_guid_format(const bcd_guid*guid,char*text,size_t size);
extern bool bcd_guid_equal(const bcd_guid*a,const bcd_guid*b);
extern bool bcd_guid_generate(bcd_guid*guid);
extern int bcd_guid_list_parse(
	const char*text,bcd_guid**guids,size_t*count
);
extern char*bcd_guid_list_text(const bcd_guid*guids,size_t count);
extern void bcd_guid_list_free(bcd_guid*guids);
/* The lower-case fixed alias for a well-known GUID, without braces. */
extern const char*bcd_guid_name(const bcd_guid*guid);
extern bool bcd_object_type_parse(const char*name,uint32_t*type);
extern bool bcd_element_type_parse(const char*name,uint32_t*type);

extern bool bcd_device_parse(const void*data,size_t length,bcd_device*device);
extern void bcd_device_init(bcd_device*device,bcd_device_type type);
extern int bcd_device_set_partition(
	bcd_device*device,const bcd_guid*partition,const bcd_guid*disk
);
extern int bcd_device_set_mbr(bcd_device*device,uint32_t signature,uint64_t offset);
extern int bcd_device_set_disk_gpt(bcd_device*device,const bcd_guid*disk);
extern int bcd_device_set_disk_mbr(bcd_device*device,uint32_t signature);
extern int bcd_device_parse_text(const char*text,bcd_device*device);
extern int bcd_device_set_locate(bcd_device*device,bcd_local_device_type local);
extern int bcd_device_set_ramdisk(
	bcd_device*device,const bcd_guid*options,const bcd_device*container,const char*path
);
extern int bcd_device_set_wim(
	bcd_device*device,const bcd_guid*options,const bcd_device*container,const char*path
);
extern int bcd_device_set_vhd(
	bcd_device*device,const bcd_device*container,const char*path
);
extern int bcd_device_validate(const bcd_device*device);
extern bcd_device_kind bcd_device_get_kind(const bcd_device*device);
extern char*bcd_device_path(const bcd_device*device);
extern char*bcd_device_text(const bcd_device*device);
extern void bcd_device_clear(bcd_device*device);
extern void bcd_device_free(bcd_device*device);
extern int bcd_element_set_device_text(bcd_element*element,const char*text);
extern int bcd_object_set_device_text(bcd_object*object,uint32_t type,const char*text);
extern const char*bcd_device_type_name(uint8_t type);
extern const char*bcd_device_local_name(uint8_t type);

extern bcd_store*bcd_store_open(const char*path,bool write);
extern void bcd_store_close(bcd_store*store);
extern int bcd_store_commit(bcd_store*store);
extern const char*bcd_store_path(bcd_store*store);
extern bool bcd_store_dirty(bcd_store*store);

extern bcd_object*bcd_store_object(bcd_store*store,const char*identifier);
extern bcd_object**bcd_store_objects(bcd_store*store);
extern bcd_object*bcd_store_create_object(
	bcd_store*store,const bcd_guid*guid,uint32_t type,const char*description
);
extern bcd_object*bcd_store_copy_object(
	bcd_store*store,bcd_object*source,const bcd_guid*guid,const char*description
);
extern int bcd_store_delete_object(bcd_store*store,bcd_object*object);
extern bcd_object*bcd_store_default_object(bcd_store*store);
extern bcd_object*bcd_store_boot_manager(bcd_store*store);
extern bool bcd_object_is_app_item(bcd_object*object);
extern bcd_object**bcd_store_app_items(bcd_store*store);
extern int bcd_store_set_default(bcd_store*store,bcd_object*object);
extern int bcd_store_timeout(bcd_store*store,uint32_t*value);
extern int bcd_store_set_timeout(bcd_store*store,uint32_t value);
extern bcd_object**bcd_store_display_order(bcd_store*store);
extern int bcd_store_set_display_order(
	bcd_store*store,bcd_object*const*objects,size_t count
);
extern bcd_object**bcd_store_boot_sequence(bcd_store*store);
extern int bcd_store_set_boot_sequence(
	bcd_store*store,bcd_object*const*objects,size_t count
);

extern const char*bcd_object_key(bcd_object*object);
extern const bcd_guid*bcd_object_guid(bcd_object*object);
extern const char*bcd_object_alias(bcd_object*object);
extern uint32_t bcd_object_type(bcd_object*object);
extern const char*bcd_object_type_name(bcd_object*object);
extern char*bcd_object_description(bcd_object*object);
extern int bcd_object_set_description(bcd_object*object,const char*description);
extern int bcd_object_set_string(bcd_object*object,uint32_t type,const char*text);
extern int bcd_object_set_strings(
	bcd_object*object,uint32_t type,const char*const*strings,size_t count
);
/* Validate a BCP 47 (RFC 5646) locale tag over an explicit byte length:
   a primary language of 2-3 letters (or the reserved 5-8 letters), then
   in order an optional 4 letter script, a 2 letter or 3 digit region,
   5-8 alphanumeric variants (or 4 starting with a digit), extensions of
   a unique non x singleton followed by 2-8 alphanumeric subtags, and a
   final x private use sequence; every subtag holds 1-8 ASCII alphanumerics,
   any NUL byte inside the range and any length above BCD_LOCALE_MAX_LENGTH
   is rejected, and extlang or grandfathered forms are unsupported. */
extern int bcd_locale_validate(const char*text,size_t length);
/* Validate a raw UTF-16LE REG_SZ payload: even byte length, exactly one
   terminating NUL code unit at the end and no data after it. */
extern int bcd_locale_validate_utf16(const void*data,size_t length);
extern int bcd_object_set_guid_list(
	bcd_object*object,uint32_t type,const bcd_guid*guids,size_t count
);
extern int bcd_object_set_guid_list_text(
	bcd_object*object,uint32_t type,const char*text
);
extern bool bcd_object_boolean(
	bcd_object*object,uint32_t type,bool fallback
);
extern int bcd_object_set_boolean(
	bcd_object*object,uint32_t type,bool value
);
extern bcd_element**bcd_object_elements(bcd_object*object);
extern bcd_element*bcd_object_element_by_type(bcd_object*object,uint32_t type);
extern bcd_element*bcd_object_element(bcd_object*object,const char*name);
extern bool bcd_object_element_type_parse(bcd_object*object,const char*name,uint32_t*type);
extern bcd_element*bcd_object_create_element(bcd_object*object,uint32_t type);
extern int bcd_object_delete_element(bcd_object*object,bcd_element*element);

extern int bcd_store_read_boot_info(bcd_store*store,bcd_boot_info*info);
extern int bcd_boot_info_validate(bcd_store*store,const bcd_boot_info*info);
extern int bcd_store_write_boot_info(bcd_store*store,const bcd_boot_info*info);
/* The parts of the boot information that one write is to change. */
enum{
	BCD_INFO_DESCRIPTION=1<<0,BCD_INFO_LOCALE=1<<1,BCD_INFO_TIMEOUT=1<<2,
	BCD_INFO_DISPLAY_MENU=1<<3,BCD_INFO_NO_ERROR_DISPLAY=1<<4,
	BCD_INFO_ATTEMPT_RESUME=1<<5,BCD_INFO_PROCESS_ACTIONS=1<<6,
	BCD_INFO_PERSIST_SEQUENCE=1<<7,BCD_INFO_INTEGRITY_CHECKS=1<<8,
	BCD_INFO_ADVANCED_OPTIONS=1<<9,BCD_INFO_OPTIONS_EDIT=1<<10,
	BCD_INFO_DEFAULT=1<<11,BCD_INFO_RESUME=1<<12,BCD_INFO_DISPLAY_ORDER=1<<13,
	BCD_INFO_BOOT_SEQUENCE=1<<14,BCD_INFO_TOOLS_ORDER=1<<15,
	BCD_INFO_ALL=(1<<16)-1,
};
extern int bcd_store_write_boot_info_fields(
	bcd_store*store,const bcd_boot_info*info,unsigned fields
);
extern void bcd_boot_info_clear(bcd_boot_info*info);

extern uint32_t bcd_element_type(bcd_element*element);
extern const char*bcd_element_key(bcd_element*element);
extern const char*bcd_element_name(bcd_element*element);
extern bcd_format bcd_element_format(bcd_element*element);
extern bcd_class bcd_element_class(bcd_element*element);
extern uint32_t bcd_element_subtype(bcd_element*element);
extern void*bcd_element_data(bcd_element*element,size_t*length);
extern char*bcd_element_string(bcd_element*element);
extern char**bcd_element_strings(bcd_element*element);
extern char*bcd_element_guid_list_text(bcd_element*element);
extern uint64_t bcd_element_number(bcd_element*element,uint64_t fallback);
extern bool bcd_element_guid(bcd_element*element,bcd_guid*guid);
extern bcd_device*bcd_element_device(bcd_element*element);
extern int bcd_element_set_binary(
	bcd_element*element,const void*data,size_t length
);
extern int bcd_element_set_string(bcd_element*element,const char*text);
extern int bcd_element_set_strings(
	bcd_element*element,const char*const*strings,size_t count
);
extern int bcd_element_set_number(bcd_element*element,uint64_t value);
extern int bcd_element_set_guid(bcd_element*element,const bcd_guid*guid);
extern int bcd_element_set_guid_list(
	bcd_element*element,const bcd_guid*guids,size_t count
);
extern int bcd_element_set_device(bcd_element*element,const bcd_device*device);

#endif
