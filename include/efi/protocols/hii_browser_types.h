/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_HII_BROWSER_TYPES_H
#define EFI_PROTOCOL_HII_BROWSER_TYPES_H

#include<efi/efi_hii.h>

typedef uintn_t efi_browser_action;
typedef uintn_t efi_browser_action_request;

typedef enum efi_browser_action_code{
	EFI_BROWSER_ACTION_CHANGING,
	EFI_BROWSER_ACTION_CHANGED,
	EFI_BROWSER_ACTION_RETRIEVE,
	EFI_BROWSER_ACTION_FORM_OPEN,
	EFI_BROWSER_ACTION_FORM_CLOSE,
	EFI_BROWSER_ACTION_SUBMITTED,
	EFI_BROWSER_ACTION_DEFAULT_STANDARD=0x1000,
	EFI_BROWSER_ACTION_DEFAULT_MANUFACTURING=0x1001,
	EFI_BROWSER_ACTION_DEFAULT_SAFE=0x1002,
	EFI_BROWSER_ACTION_DEFAULT_PLATFORM=0x2000,
	EFI_BROWSER_ACTION_DEFAULT_HARDWARE=0x3000,
	EFI_BROWSER_ACTION_DEFAULT_FIRMWARE=0x4000,
}efi_browser_action_code;

typedef enum efi_browser_request_code{
	EFI_BROWSER_ACTION_REQUEST_NONE,
	EFI_BROWSER_ACTION_REQUEST_RESET,
	EFI_BROWSER_ACTION_REQUEST_SUBMIT,
	EFI_BROWSER_ACTION_REQUEST_EXIT,
	EFI_BROWSER_ACTION_REQUEST_FORM_SUBMIT_EXIT,
	EFI_BROWSER_ACTION_REQUEST_FORM_DISCARD_EXIT,
	EFI_BROWSER_ACTION_REQUEST_FORM_APPLY,
	EFI_BROWSER_ACTION_REQUEST_FORM_DISCARD,
	EFI_BROWSER_ACTION_REQUEST_RECONNECT,
	EFI_BROWSER_ACTION_REQUEST_QUESTION_APPLY,
}efi_browser_request_code;

typedef struct efi_hii_time{uint8_t hour,minute,second;}cdecl_attr_packed efi_hii_time;
typedef struct efi_hii_date{uint16_t year;uint8_t month,day;}cdecl_attr_packed efi_hii_date;
typedef struct efi_hii_ref{
	efi_question_id question_id;
	efi_form_id form_id;
	efi_guid form_set_guid;
	efi_string_id device_path;
}cdecl_attr_packed efi_hii_ref;

typedef union efi_ifr_type_value{
	uint8_t u8;
	uint16_t u16;
	uint32_t u32;
	uint64_t u64;
	bool b;
	efi_hii_time time;
	efi_hii_date date;
	efi_string_id string;
	efi_hii_ref ref;
}cdecl_attr_packed efi_ifr_type_value;

static_assert(sizeof(efi_ifr_type_value)==22,"EFI IFR value ABI mismatch");

#endif
