/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_CONFIG_ACCESS_CONTRACT_H
#define EFI_FIXTURE_CONFIG_ACCESS_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/hii_config_routing.h>
#include<efi/protocols/hii_config_access.h>
#include<efi/protocols/hii_database.h>
#include<efi/protocols/hii_popup.h>

#define CONFIG_FIXTURE_GUID_TEXT L"GUID=443322116655887799aabbccddeeff00&NAME=0054006500730074&PATH="
#define CONFIG_FIXTURE_HEADER_A CONFIG_FIXTURE_GUID_TEXT L"0101060000017fff0400"
#define CONFIG_FIXTURE_HEADER_B CONFIG_FIXTURE_GUID_TEXT L"0101060000027fff0400"
#define CONFIG_BROWSER_FORMSET_GUID {0x84277712,0x0981,0x4cca,{0x9e,0x65,0xd5,0x10,0x71,0xab,0x19,0x22}}

typedef enum config_access_mode{
	CONFIG_ACCESS_NORMAL,
	CONFIG_ACCESS_FAIL,
	CONFIG_ACCESS_BAD_RESULT,
	CONFIG_ACCESS_BAD_PROGRESS,
	CONFIG_ACCESS_WRONG_PATH,
	CONFIG_ACCESS_REMOVE,
	CONFIG_ACCESS_FAULT,
	CONFIG_ACCESS_ROUTE_FAULT,
	CONFIG_ACCESS_PATH_MUTATION,
	CONFIG_ACCESS_NON_POOL_RESULT,
	CONFIG_ACCESS_UNTERMINATED_RESULT,
	CONFIG_ACCESS_BROWSER_REQUEST,
	CONFIG_ACCESS_BROWSER_STRING,
	CONFIG_ACCESS_KEYWORD,
	CONFIG_ACCESS_BROWSER_POPUP,
}config_access_mode;

typedef struct config_access_contract{
	efi_handle driver;
	efi_handle handles[2];
	efi_hii_handle lists[2];
	unsigned extracts[2];
	unsigned routes[2];
	unsigned callbacks[6];
	unsigned callback_questions[3][6];
	uint8_t callback_events[32];
	unsigned callback_event_count;
	uint8_t callback_change_values[2];
	efi_status nested_status;
	efi_browser_action_request browser_request;
	efi_string_id browser_tokens[2];
	efi_event browser_events[2];
	uint8_t callback_value;
	uint8_t open_first_value;
	uint8_t close_first_value;
	uint8_t routed_first_value;
	uint8_t routed_values[2];
	unsigned unloads;
	bool failed;
	bool callback_failed;
	bool browser_remove;
	bool browser_concurrent;
	bool browser_buffer;
	bool browser_names;
	bool browser_empty_names;
	bool browser_alias;
	bool browser_route_pause;
	bool browser_extract_fail;
	bool browser_extract_pause;
	bool browser_retrieve_pause;
	bool browser_extract_invalid;
	bool browser_route_fail;
	bool browser_route_write_fail;
	bool browser_not_ready;
	bool no_config_access;
	bool keyword_broken;
	bool keyword_unsupported;
	unsigned changing_popup_calls;
	efi_status changing_popup_status;
	efi_hii_popup_selection changing_popup_selection;
	config_access_mode mode;
}config_access_contract;

#endif
