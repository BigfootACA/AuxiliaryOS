/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_CONFIG_ACCESS_CONTRACT_H
#define EFI_FIXTURE_CONFIG_ACCESS_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/hii_config_routing.h>
#include<efi/protocols/hii_config_access.h>
#include<efi/protocols/hii_database.h>

#define CONFIG_FIXTURE_GUID_TEXT L"GUID=443322116655887799aabbccddeeff00&NAME=0054006500730074&PATH="
#define CONFIG_FIXTURE_HEADER_A CONFIG_FIXTURE_GUID_TEXT L"0101060000017fff0400"
#define CONFIG_FIXTURE_HEADER_B CONFIG_FIXTURE_GUID_TEXT L"0101060000027fff0400"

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
}config_access_mode;

typedef struct config_access_contract{
	efi_handle driver;
	efi_handle handles[2];
	efi_hii_handle lists[2];
	unsigned extracts[2];
	unsigned routes[2];
	unsigned unloads;
	bool failed;
	config_access_mode mode;
}config_access_contract;

#endif
