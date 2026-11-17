/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_HII_CONFIG_KEYWORD_H
#define EFI_PROTOCOL_HII_CONFIG_KEYWORD_H

#include<efi/efi_hii.h>

#define EFI_CONFIG_KEYWORD_HANDLER_PROTOCOL_GUID {0x0a8badd5,0x03b8,0x4d19,{0xb1,0x28,0x7b,0x8f,0x0e,0xda,0xa5,0x96}}

#define KEYWORD_HANDLER_NO_ERROR 0x00000000
#define KEYWORD_HANDLER_NAMESPACE_ID_NOT_FOUND 0x00000001
#define KEYWORD_HANDLER_MALFORMED_STRING 0x00000002
#define KEYWORD_HANDLER_KEYWORD_NOT_FOUND 0x00000004
#define KEYWORD_HANDLER_INCOMPATIBLE_VALUE_DETECTED 0x00000008
#define KEYWORD_HANDLER_ACCESS_NOT_PERMITTED 0x00000010
#define KEYWORD_HANDLER_UNDEFINED_PROCESSING_ERROR 0x80000000

typedef struct efi_config_keyword_handler_protocol efi_config_keyword_handler_protocol;
typedef efi_status(efiapi*efi_config_keyword_handler_set_data)(
	const efi_config_keyword_handler_protocol*protocol,const char16*keyword_string,
	efi_string*progress,uint32_t*progress_error
);
typedef efi_status(efiapi*efi_config_keyword_handler_get_data)(
	const efi_config_keyword_handler_protocol*protocol,const char16*namespace_id,
	const char16*keyword_string,efi_string*progress,uint32_t*progress_error,efi_string*results
);

struct efi_config_keyword_handler_protocol{
	efi_config_keyword_handler_set_data set_data;
	efi_config_keyword_handler_get_data get_data;
};

static_assert(sizeof(efi_config_keyword_handler_protocol)==2*sizeof(void*),
	"ConfigKeywordHandler ABI mismatch");
extern const efi_guid gEfiConfigKeywordHandlerProtocolGuid;

#endif
