/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_WIFI_PRIVATE_H
#define KERNEL_UEFI_PROVIDER_WIFI_PRIVATE_H

#include"../provider-private.h"
#include"../../domain/event-private.h"
#include<kernel/ipc/ipcbus.h>
#include<kernel/net/cfg80211.h>
#include<kernel/firmware/efi-protocol.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/user-pages.h>
#include<kernel/task/task.h>
#include<kernel/crypt/crypto.h>
#include<efi/protocols/wifi2.h>
#include<efi/protocols/supplicant.h>
#include<efi/protocols/adapter_information.h>
#include<efi/protocols/service_binding.h>

#define EFI_WIFI_HIDDEN_LIMIT 10U
/* Failed station starts a Runtime retries per netdev or release generation. */
#define EFI_WIFI_DISCOVERY_RETRIES 3U
#define EFI_WIFI_PASSPHRASE_LIMIT 256U
#define EFI_WIFI_SCAN_TIMEOUT_MS 8000U
#define EFI_WIFI_SCAN_ATTEMPTS 3U
#define EFI_WIFI_SCAN_DRAIN_TIMEOUT_MS 8000U
#define EFI_WIFI_DISCONNECT_TIMEOUT_MS 3000U
#define EFI_WIFI_DEFAULT_CONNECT_TIMEOUT_MS 15000U
#define EFI_WIFI_POLL_MS 100U
#define EFI_WIFI_MEDIA_TYPE_WIRELESS 2U
#define EFI_WIFI_NETWORK_LIMIT 48U
#define EFI_WIFI_SUITE_LIMIT 16U

typedef enum efi_wifi_method{
	EFI_WIFI_GET_NETWORKS,
	EFI_WIFI_CONNECT_NETWORK,
	EFI_WIFI_DISCONNECT_NETWORK,
	EFI_WIFI_SUPPLICANT_BUILD,
	EFI_WIFI_SUPPLICANT_PROCESS,
	EFI_WIFI_SUPPLICANT_SET,
	EFI_WIFI_SUPPLICANT_GET,
	EFI_WIFI_ADAPTER_GET,
	EFI_WIFI_ADAPTER_SET,
	EFI_WIFI_ADAPTER_TYPES,
	EFI_WIFI_SUPPLICANT_CREATE_CHILD,
	EFI_WIFI_SUPPLICANT_DESTROY_CHILD,
	EFI_WIFI_METHOD_COUNT,
}efi_wifi_method;

typedef struct efi_wifi_credential{
	uint8_t ssid[32];
	uint8_t ssid_len;
	uint8_t bssid[6];
	uint8_t passphrase[EFI_WIFI_PASSPHRASE_LIMIT];
	size_t passphrase_len;
}efi_wifi_credential;

typedef struct efi_wifi_scan_security{
	uint8_t akm[8];
	uint8_t akm_count;
	uint8_t cipher[4];
	uint8_t cipher_count;
}efi_wifi_scan_security;

typedef enum efi_wifi_scan_ie_status{
	EFI_WIFI_SCAN_IE_OPEN,
	EFI_WIFI_SCAN_IE_SUPPORTED,
	EFI_WIFI_SCAN_IE_UNSUPPORTED,
	EFI_WIFI_SCAN_IE_MALFORMED,
}efi_wifi_scan_ie_status;

typedef enum efi_wifi_operation_kind{
	EFI_WIFI_OPERATION_SCAN,
	EFI_WIFI_OPERATION_CONNECT,
	EFI_WIFI_OPERATION_DISCONNECT,
}efi_wifi_operation_kind;

typedef struct efi_wifi_station efi_wifi_station;
typedef struct efi_wifi_state efi_wifi_state;

typedef struct efi_wifi_operation{
	list node;
	efi_wifi_station*station;
	efi_domain_event*event;
	mm_user_pages*token_pages;
	uintn_t token;
	uintn_t result;
	size_t token_offset;
	size_t token_size;
	bool has_event;
	efi_wifi_operation_kind kind;
	/* Scan hidden SSIDs. */
	uint8_t hidden[EFI_WIFI_HIDDEN_LIMIT][32];
	uint8_t hidden_len[EFI_WIFI_HIDDEN_LIMIT];
	unsigned hidden_count;
	/* Connect target and credential. */
	uint8_t ssid[32];
	size_t ssid_len;
	char security[11];
	uint8_t credential[EFI_WIFI_PASSPHRASE_LIMIT];
	size_t credential_len;
	unsigned timeout_ms;
	bool cancelled;
}efi_wifi_operation;

typedef struct efi_wifi_child{
	list node;
	efi_wifi_station*station;
	uintn_t handle;
	uintn_t supplicant;
	uintn_t backing;
	unsigned refs;
}efi_wifi_child;

struct efi_wifi_station{
	list node;
	efi_wifi_state*state;
	char path[64];
	uintn_t handle;
	uintn_t backing;
	uintn_t stubs;
	uintn_t wifi2;
	uintn_t supplicant;
	uintn_t adapter;
	uintn_t binding;
	unsigned refs;
	uint64_t seen_generation;
	uint64_t missing_generation;
	unsigned missing_count;
	uintn_t*teardown_guards;
	size_t teardown_guard_count;
	size_t teardown_guard_limit;
	bool teardown_guard_overflow;
	bool removed;
	ipcbus_kconn*bus;
	ipcbus_ksub*events;
	struct cfg80211_scan_tracker*scan_tracker;
	efi_wifi_credential credential;
	list*children;
	bool busy;
};

struct efi_wifi_state{
	efi_domain*domain;
	task*owner;
	mutex lock;
	mutex discovery_lock;
	list*stations;
	list*operations;
	unsigned operation_count;
	uint64_t discovery_generation;
	uint64_t netdev_generation;
	unsigned discovery_retries;
	bool stopping;
};

extern int efi_wifi_discover(efi_domain*domain,efi_wifi_state*state);
#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
/* Station discoveries that failed for a reason other than another owner. */
extern unsigned efi_wifi_test_discovery_failures(void);
/* Claims attempted by station starts so far. */
extern unsigned efi_wifi_test_claims(void);
/* Runs in a start right after its Claim; nonzero fails the start there. */
extern void efi_wifi_test_claimed_hook(int(*claimed)(efi_domain*domain));
#endif
extern void efi_wifi_destroy_stations(efi_domain*domain,efi_wifi_state*state);
extern void efi_wifi_station_put(efi_wifi_station*station);
extern efi_status efi_wifi_child_put(efi_domain*domain,efi_wifi_state*state,efi_wifi_child*child);
extern void efi_wifi_cancel_station(efi_wifi_state*state,efi_wifi_station*station);
extern void efi_wifi_credential_clear(efi_wifi_station*station);
extern void efi_wifi_operation_scrub(efi_wifi_operation*operation);
extern bool efi_wifi_operation_cancelled(efi_wifi_operation*operation);
#ifdef CONFIG_FULL_SELFTEST
extern void efi_wifi_test_fail_scan_cancel(bool fail);
extern unsigned efi_wifi_test_scan_cancel_attempts(void);
extern void efi_wifi_test_fail_scan_reply(void);
extern void efi_wifi_test_hold_scan_drain(bool hold);
extern bool efi_wifi_test_scan_drain_held(void);
#endif
extern efi_wifi_scan_ie_status efi_wifi_parse_scan_ies(
	const uint8_t*ies,size_t length,efi_wifi_scan_security*security
);
extern efi_status efi_wifi_get_networks(efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,uintn_t token);
extern efi_status efi_wifi_connect_network(efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,uintn_t token);
extern efi_status efi_wifi_disconnect_network(efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,uintn_t token);
extern efi_status efi_wifi_supplicant_call(
	efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,efi_wifi_method method,const uint64_t*args
);
extern efi_status efi_wifi_adapter_call(
	efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,efi_wifi_method method,const uint64_t*args
);
extern efi_status efi_wifi_create_child(efi_domain*domain,efi_wifi_station*station,uint64_t output);
extern efi_status efi_wifi_destroy_child(efi_domain*domain,efi_wifi_station*station,uint64_t handle);
extern void efi_wifi_test_set_child_call_hook(void(*hook)(void*),void*data);
#ifdef CONFIG_FULL_SELFTEST
extern void efi_wifi_test_set_token_publish_hook(void(*hook)(void*),void*data);
#endif
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
extern void efi_wifi_test_set_finish_hook(void(*hook)(void*),void*data);
extern unsigned efi_wifi_test_scan_joins,efi_wifi_test_stale_scan_events;
#endif
extern void efi_wifi_test_finish_operation(
	efi_wifi_operation*operation,efi_status status,efi_80211_connect_network_result_code result
);
extern efi_status efi_wifi_link_state(efi_domain*domain,efi_wifi_station*station,efi_80211_link_state*state);
extern efi_status efi_wifi_media_state(efi_domain*domain,efi_wifi_station*station,efi_status*media);
extern efi_status efi_wifi_media_type(efi_domain*domain,efi_wifi_station*station,uint8_t*type);
extern void efi_wifi_quiesce(efi_domain*domain,void*data);
extern void efi_wifi_image_remove(efi_domain*domain,void*data,struct efi_image_record*image);

#endif
