/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_HII_CONFIG_ACCESS_H
#define EFI_PROTOCOL_HII_CONFIG_ACCESS_H

#include"hii_browser_types.h"

#define EFI_HII_CONFIG_ACCESS_PROTOCOL_GUID {0x330d4706,0xf2a0,0x4e4f,{0xa3,0x69,0xb6,0x6f,0xa8,0xd5,0x43,0x85}}

typedef struct efi_hii_config_access_protocol efi_hii_config_access_protocol;
typedef efi_status(efiapi*efi_hii_access_extract_config)(
	const efi_hii_config_access_protocol*protocol,const efi_string request,efi_string*progress,efi_string*results
);
/* On route failure the browser retains the storage's committed data and
 * dirty edits and returns the error. Providers own partial external writes.
 */
typedef efi_status(efiapi*efi_hii_access_route_config)(
	const efi_hii_config_access_protocol*protocol,const efi_string configuration,efi_string*progress
);
typedef efi_status(efiapi*efi_hii_access_form_callback)(
	const efi_hii_config_access_protocol*protocol,efi_browser_action action,efi_question_id question,uint8_t type,
	efi_ifr_type_value*value,efi_browser_action_request*request
);

struct efi_hii_config_access_protocol{
	efi_hii_access_extract_config extract_config;
	efi_hii_access_route_config route_config;
	efi_hii_access_form_callback callback;
};

static_assert(sizeof(efi_hii_config_access_protocol)==3*sizeof(void*),"HII ConfigAccess ABI mismatch");
extern const efi_guid gEfiHiiConfigAccessProtocolGuid;

#endif
