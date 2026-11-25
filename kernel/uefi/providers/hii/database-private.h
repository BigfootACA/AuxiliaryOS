/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_HII_DATABASE_PRIVATE_H
#define KERNEL_UEFI_HII_DATABASE_PRIVATE_H

#include"../provider-private.h"
#include"../../execution/execution-private.h"
#include"../../domain/memory-region.h"
#include<efi/protocols/hii_database.h>
#include<efi/protocols/hii_package_list.h>

#define EFI_HII_DATABASE_LIST_LIMIT (4U*1024U*1024U)
#define EFI_HII_DATABASE_BYTES_LIMIT (16U*1024U*1024U)
#define EFI_HII_DATABASE_HANDLE_LIMIT 4096U

typedef enum efi_hii_database_method{
	EFI_HII_NEW_LIST,
	EFI_HII_REMOVE_LIST,
	EFI_HII_UPDATE_LIST,
	EFI_HII_LIST_LISTS,
	EFI_HII_EXPORT_LISTS,
	EFI_HII_REGISTER_NOTIFY,
	EFI_HII_UNREGISTER_NOTIFY,
	EFI_HII_FIND_LAYOUTS,
	EFI_HII_GET_LAYOUT,
	EFI_HII_SET_LAYOUT,
	EFI_HII_GET_DRIVER,
	EFI_HII_DATABASE_METHOD_COUNT,
	EFI_HII_NEW_STRING=EFI_HII_DATABASE_METHOD_COUNT,
	EFI_HII_GET_STRING,
	EFI_HII_SET_STRING,
	EFI_HII_GET_LANGUAGES,
	EFI_HII_GET_SECONDARY_LANGUAGES,
	EFI_HII_NEW_IMAGE,
	EFI_HII_GET_IMAGE,
	EFI_HII_SET_IMAGE,
	EFI_HII_DRAW_IMAGE,
	EFI_HII_DRAW_IMAGE_ID,
	EFI_HII_NEW_IMAGE_EX,
	EFI_HII_GET_IMAGE_EX,
	EFI_HII_SET_IMAGE_EX,
	EFI_HII_DRAW_IMAGE_EX,
	EFI_HII_DRAW_IMAGE_ID_EX,
	EFI_HII_GET_IMAGE_INFO_EX,
	EFI_HII_DECODER_GET_NAME,
	EFI_HII_DECODER_GET_INFO,
	EFI_HII_DECODER_DECODE,
	EFI_HII_FONT_STRING,
	EFI_HII_FONT_STRING_ID,
	EFI_HII_FONT_GET_GLYPH,
	EFI_HII_FONT_GET_INFO,
	EFI_HII_FONT_STRING_EX,
	EFI_HII_FONT_STRING_ID_EX,
	EFI_HII_FONT_GET_GLYPH_EX,
	EFI_HII_FONT_GET_INFO_EX,
	EFI_HII_FONT_GET_GLYPH_INFO,
	EFI_HII_CONFIG_EXTRACT,
	EFI_HII_CONFIG_EXPORT,
	EFI_HII_CONFIG_ROUTE,
	EFI_HII_CONFIG_BLOCK_TO,
	EFI_HII_CONFIG_TO_BLOCK,
	EFI_HII_CONFIG_ALT,
	EFI_HII_KEYWORD_SET,
	EFI_HII_KEYWORD_GET,
	EFI_HII_METHOD_COUNT,
}efi_hii_database_method;

typedef struct efi_hii_list{
	list node;
	uintn_t handle;
	uintn_t driver;
	uint8_t*bytes;
	size_t size;
	void*mutation;
	bool live;
}efi_hii_list;

typedef struct efi_hii_notify{
	list node;
	uintn_t handle;
	uint64_t sequence;
	uint8_t type;
	efi_guid guid;
	bool has_guid;
	bool live;
	uintn_t function;
	efi_hii_database_notify_type mask;
	efi_image_record*image;
}efi_hii_notify;

typedef struct efi_hii_database{
	efi_domain*domain;
	list*lists;
	list*notifications;
	uintn_t stubs;
	uintn_t interface;
	uintn_t string_interface;
	uintn_t image_interface;
	uintn_t image_ex_interface;
	uintn_t decoder_interface;
	uintn_t decoder_names;
	uintn_t font_interface;
	uintn_t font_ex_interface;
	uintn_t config_interface;
	uintn_t keyword_interface;
	list*font_cursors;
	size_t font_cursor_count;
	list*image_views;
	size_t image_view_bytes;
	uintn_t handle;
	uint64_t sequence;
	size_t handles;
	size_t notification_handles;
	size_t bytes;
	size_t keyword_elements;
}efi_hii_database;

typedef struct efi_hii_package_event{
	struct efi_hii_package_event*next;
	efi_hii_list*record;
	uint8_t*bytes;
	size_t size;
	efi_hii_database_notify_type action;
}efi_hii_package_event;

typedef enum efi_hii_operation_phase{
	EFI_HII_OPERATION_NOTIFY,
	EFI_HII_OPERATION_COMMIT,
	EFI_HII_OPERATION_FINISH,
}efi_hii_operation_phase;

typedef struct efi_hii_operation{
	efi_hii_database_method method;
	efi_hii_operation_phase phase;
	efi_hii_list*record;
	uint8_t*replacement;
	size_t replacement_size;
	efi_hii_package_event*events;
	efi_hii_package_event**tail;
	efi_hii_package_event*next;
	uint64_t notify_limit;
	uint64_t notify_cursor;
	efi_memory_region*arguments;
	uintn_t size_address;
	uintn_t output;
	size_t capacity;
	efi_hii_list**exports;
	size_t export_count;
}efi_hii_operation;

extern uintn_t efi_hii_handle_new(void);
extern efi_hii_list*efi_hii_list_find(efi_hii_database*state,uintn_t handle);
extern bool efi_hii_filter_valid(uint64_t type,uintn_t guid,bool wildcard);
extern bool efi_hii_package_matches(const uint8_t*package,uint8_t type,const efi_guid*guid);
extern size_t efi_hii_package_size(const uint8_t*package);
extern uint8_t efi_hii_package_type(const uint8_t*package);
extern efi_status efi_hii_packages_read(efi_hii_database*state,uintn_t address,uint8_t**bytes,size_t*size);
extern efi_status efi_hii_packages_update(efi_hii_list*record,const uint8_t*input,size_t size,uint8_t**bytes,size_t*length);
extern efi_status efi_hii_packages_path(efi_hii_database*state,uintn_t driver,uint8_t**bytes,size_t*size);
extern efi_status efi_hii_events_append(
	efi_hii_operation*operation,efi_hii_list*record,const uint8_t*bytes,size_t size,
	const uint8_t*filter,size_t filter_size,efi_hii_database_notify_type action
);
extern efi_status efi_hii_event_package_append(
	efi_hii_operation*operation,efi_hii_list*record,const uint8_t*bytes,size_t size,efi_hii_database_notify_type action
);
extern void efi_hii_operation_release(efi_domain*domain,void*state,void*data);
extern efi_status efi_hii_operation_advance(efi_provider_call*call,void*state,void*data,efi_status status);
extern efi_status efi_hii_notifications_method(efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args);
extern void efi_hii_notifications_image_remove(efi_hii_database*state,efi_image_record*image);
extern bool efi_hii_keyboard_valid(const uint8_t*package,size_t size);
extern void efi_hii_keyboard_clear(efi_domain*domain);
extern efi_status efi_hii_keyboard_check_list(efi_hii_database*state,const efi_hii_list*skip,const uint8_t*bytes,size_t size);
extern efi_status efi_hii_keyboard_method(efi_hii_database*state,unsigned method,const uint64_t*args);
extern efi_status efi_hii_export_copy(efi_hii_database*state,efi_hii_operation*operation);
extern efi_status efi_hii_publish_packages(
	efi_provider_call*call,efi_hii_database*state,efi_hii_list*record,uint8_t**bytes,size_t size,
	const uint8_t*new_package,size_t new_size,efi_hii_database_method method
);

static inline bool efi_hii_output(efi_hii_database*state,uintn_t address,size_t size){
	return efi_service_protocol_output(state->domain->mm,address,size);
}

static inline bool efi_hii_runtime_available(efi_domain*domain){
	return domain&&__atomic_load_n(&domain->runtime_phase,__ATOMIC_ACQUIRE)==EFI_DOMAIN_BOOT_SERVICES;
}

#endif
