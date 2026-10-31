/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_SUPPLICANT_H
#define EFI_PROTOCOL_SUPPLICANT_H

#include<efi/protocols/wifi2.h>

#define EFI_SUPPLICANT_SERVICE_BINDING_PROTOCOL_GUID {0x45bcd98e,0x59ad,0x4174,{0x95,0x46,0x34,0x4a,0x07,0x48,0x58,0x98}}
#define EFI_SUPPLICANT_PROTOCOL_GUID {0x54fcc43e,0xaa89,0x4333,{0x9a,0x85,0xcd,0xea,0x24,0x05,0x1e,0x9e}}

typedef struct efi_supplicant_protocol efi_supplicant_protocol;

typedef enum efi_supplicant_crypt_mode{
	efi_supplicant_encrypt,
	efi_supplicant_decrypt,
}efi_supplicant_crypt_mode;

typedef enum efi_supplicant_data_type{
	efi_supplicant_80211_akm_suite,
	efi_supplicant_80211_group_data_cipher_suite,
	efi_supplicant_80211_pairwise_cipher_suite,
	efi_supplicant_80211_psk_password,
	efi_supplicant_80211_target_ssid_name,
	efi_supplicant_80211_station_mac,
	efi_supplicant_80211_target_ssid_mac,
	efi_supplicant_80211_ptk,
	efi_supplicant_80211_gtk,
	efi_supplicant_state,
	efi_supplicant_80211_link_state,
	efi_supplicant_key_refresh,
	efi_supplicant_80211_supported_akm_suites,
	efi_supplicant_80211_supported_software_cipher_suites,
	efi_supplicant_80211_supported_hardware_cipher_suites,
	efi_supplicant_80211_igtk,
	efi_supplicant_80211_pmk,
	efi_supplicant_data_type_maximum,
}efi_supplicant_data_type;

typedef enum efi_80211_link_state{
	ieee80211_unauthenticated_unassociated,
	ieee80211_authenticated_unassociated,
	ieee80211_pending_rsn_authentication,
	ieee80211_authenticated_associated,
}efi_80211_link_state;

typedef enum efi_supplicant_key_type{
	efi_supplicant_group,
	efi_supplicant_pairwise,
	efi_supplicant_peer_key,
	efi_supplicant_igtk,
}efi_supplicant_key_type;

typedef enum efi_supplicant_key_direction{
	efi_supplicant_receive,
	efi_supplicant_transmit,
	efi_supplicant_both,
}efi_supplicant_key_direction;

typedef struct efi_supplicant_key_refresh_info{
	bool gtk_refresh;
}efi_supplicant_key_refresh_info;

typedef struct efi_supplicant_key{
	uint8_t key[64];
	uint8_t key_len;
	uint8_t key_id;
	efi_supplicant_key_type key_type;
	efi_80211_mac_address addr;
	uint8_t rsc[8];
	uint8_t rsc_len;
	bool is_authenticator;
	efi_80211_suite_selector cipher_suite;
	efi_supplicant_key_direction direction;
}efi_supplicant_key;

typedef struct efi_supplicant_gtk_list{
	uint8_t gtk_count;
	efi_supplicant_key gtk_list[1];
}efi_supplicant_gtk_list;

typedef struct efi_supplicant_fragment_data{
	uint32_t fragment_length;
	void *fragment_buffer;
}efi_supplicant_fragment_data;

typedef efi_status(efiapi*efi_supplicant_build_response_packet)(
	efi_supplicant_protocol *protocol,uint8_t *request,uintn_t request_size,uint8_t *buffer,uintn_t *buffer_size
);
typedef efi_status(efiapi*efi_supplicant_process_packet)(
	efi_supplicant_protocol *protocol,efi_supplicant_fragment_data **fragments,uint32_t *count,
	efi_supplicant_crypt_mode mode
);
typedef efi_status(efiapi*efi_supplicant_set_data)(
	efi_supplicant_protocol *protocol,efi_supplicant_data_type type,void *data,uintn_t size
);
typedef efi_status(efiapi*efi_supplicant_get_data)(
	efi_supplicant_protocol *protocol,efi_supplicant_data_type type,uint8_t *data,uintn_t *size
);

struct efi_supplicant_protocol{
	efi_supplicant_build_response_packet build_response_packet;
	efi_supplicant_process_packet process_packet;
	efi_supplicant_set_data set_data;
	efi_supplicant_get_data get_data;
};

extern const efi_guid gEfiSupplicantServiceBindingProtocolGuid;
extern const efi_guid gEfiSupplicantProtocolGuid;

#endif
