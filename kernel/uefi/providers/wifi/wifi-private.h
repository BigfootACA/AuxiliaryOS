/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_WIFI_PRIVATE_H
#define KERNEL_UEFI_PROVIDER_WIFI_PRIVATE_H

#include"../provider-private.h"
#include"../../domain/event-private.h"
#include<kernel/ipc/ipcbus.h>
#include<kernel/firmware/efi-protocol.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/shmem.h>
#include<kernel/task/task.h>
#include<kernel/crypt/crypto.h>
#include<efi/protocols/wifi2.h>
#include<efi/protocols/supplicant.h>
#include<efi/protocols/adapter_information.h>
#include<efi/protocols/service_binding.h>

#define EFI_WIFI_HIDDEN_LIMIT 10U
#define EFI_WIFI_PASSPHRASE_LIMIT 256U
#define EFI_WIFI_SCAN_TIMEOUT_MS 8000U
#define EFI_WIFI_DISCONNECT_TIMEOUT_MS 3000U
#define EFI_WIFI_DEFAULT_CONNECT_TIMEOUT_MS 15000U
#define EFI_WIFI_POLL_MS 100U
#define EFI_WIFI_MEDIA_TYPE_WIRELESS 2U
#define EFI_WIFI_NETWORK_LIMIT 48U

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
	uintn_t token;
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
	uintn_t handle;
	uintn_t supplicant;
	uintn_t backing;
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
	ipcbus_kconn*bus;
	ipcbus_ksub*events;
	efi_wifi_credential credential;
	list*children;
	bool busy;
};

struct efi_wifi_state{
	efi_domain*domain;
	mutex lock;
	list*stations;
	list*operations;
	unsigned operation_count;
	bool stopping;
};

extern int efi_wifi_discover(efi_domain*domain,efi_wifi_state*state);
extern void efi_wifi_destroy_stations(efi_domain*domain,efi_wifi_state*state);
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
extern efi_status efi_wifi_link_state(efi_domain*domain,efi_wifi_station*station,efi_80211_link_state*state);
extern efi_status efi_wifi_media_state(efi_domain*domain,efi_wifi_station*station,efi_status*media);
extern efi_status efi_wifi_media_type(efi_domain*domain,efi_wifi_station*station,uint8_t*type);
extern void efi_wifi_quiesce(efi_domain*domain,void*data);

#endif
