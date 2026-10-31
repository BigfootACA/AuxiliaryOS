/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_WIFI2_H
#define EFI_PROTOCOL_WIFI2_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>

#define EFI_WIRELESS_MAC_CONNECTION_II_PROTOCOL_GUID {0x1b0fb9bf,0x699d,0x4fdd,{0xa7,0xc3,0x25,0x46,0x68,0x1b,0xf6,0x3b}}

typedef struct efi_wireless_mac_connection_ii_protocol efi_wireless_mac_connection_ii_protocol;

typedef enum efi_80211_bss_type{
	ieee_infrastructure_bss,
	ieee_independent_bss,
	ieee_mesh_bss,
	ieee_any_bss,
}efi_80211_bss_type;

typedef enum efi_80211_connect_network_result_code{
	connect_success,
	connect_refused,
	connect_failed,
	connect_failure_timeout,
	connect_failed_reason_unspecified,
}efi_80211_connect_network_result_code;

typedef struct efi_80211_mac_address{
	uint8_t addr[6];
}efi_80211_mac_address;

typedef struct efi_80211_ssid{
	uint8_t ssid_len;
	uint8_t ssid[32];
}efi_80211_ssid;

typedef struct efi_80211_get_networks_data{
	uint32_t num_of_ssid;
	efi_80211_ssid ssid_list[1];
}efi_80211_get_networks_data;

typedef struct efi_80211_suite_selector{
	uint8_t oui[3];
	uint8_t suite_type;
}efi_80211_suite_selector;

typedef struct efi_80211_akm_suite_selector{
	uint16_t akm_suite_count;
	efi_80211_suite_selector akm_suite_list[1];
}efi_80211_akm_suite_selector;

typedef struct efi_80211_cipher_suite_selector{
	uint16_t cipher_suite_count;
	efi_80211_suite_selector cipher_suite_list[1];
}efi_80211_cipher_suite_selector;

typedef struct efi_80211_network{
	efi_80211_bss_type bss_type;
	efi_80211_ssid ssid;
	efi_80211_akm_suite_selector *akm_suite;
	efi_80211_cipher_suite_selector *cipher_suite;
}efi_80211_network;

typedef struct efi_80211_network_description{
	efi_80211_network network;
	uint8_t network_quality;
}efi_80211_network_description;

typedef struct efi_80211_get_networks_result{
	uint8_t num_of_network_desc;
	efi_80211_network_description network_desc[1];
}efi_80211_get_networks_result;

typedef struct efi_80211_get_networks_token{
	efi_event event;
	efi_status status;
	efi_80211_get_networks_data *data;
	efi_80211_get_networks_result *result;
}efi_80211_get_networks_token;

typedef struct efi_80211_connect_network_data{
	efi_80211_network *network;
	uint32_t failure_timeout;
}efi_80211_connect_network_data;

typedef struct efi_80211_connect_network_token{
	efi_event event;
	efi_status status;
	efi_80211_connect_network_data *data;
	efi_80211_connect_network_result_code result_code;
}efi_80211_connect_network_token;

typedef struct efi_80211_disconnect_network_token{
	efi_event event;
	efi_status status;
}efi_80211_disconnect_network_token;

typedef efi_status(efiapi*efi_wireless_mac_connection_ii_get_networks)(
	efi_wireless_mac_connection_ii_protocol *protocol,efi_80211_get_networks_token *token
);
typedef efi_status(efiapi*efi_wireless_mac_connection_ii_connect_network)(
	efi_wireless_mac_connection_ii_protocol *protocol,efi_80211_connect_network_token *token
);
typedef efi_status(efiapi*efi_wireless_mac_connection_ii_disconnect_network)(
	efi_wireless_mac_connection_ii_protocol *protocol,efi_80211_disconnect_network_token *token
);

struct efi_wireless_mac_connection_ii_protocol{
	efi_wireless_mac_connection_ii_get_networks get_networks;
	efi_wireless_mac_connection_ii_connect_network connect_network;
	efi_wireless_mac_connection_ii_disconnect_network disconnect_network;
};

extern const efi_guid gEfiWiFi2ProtocolGuid;

#endif
