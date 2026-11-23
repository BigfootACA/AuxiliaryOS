/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_SETTINGS_SERVICES_H
#define AUXILIARYOS_USER_SETTINGS_SERVICES_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<ipcbus.h>
#include"../notification/protocol.h"

#ifndef SETTINGS_KERNEL_ROOT
#define SETTINGS_WIFI_ROOT "/system/network/Wifi"
#define SETTINGS_DEVICE_ROOT "/system/device"
#define SETTINGS_POWER_ROOT "/system/power"
#define SETTINGS_KERNEL_ROOT "/kernel"
#else
#define SETTINGS_WIFI_ROOT SETTINGS_KERNEL_ROOT "/wifi"
#define SETTINGS_DEVICE_ROOT SETTINGS_KERNEL_ROOT "/device"
#define SETTINGS_POWER_ROOT SETTINGS_KERNEL_ROOT "/power"
#endif

#define SETTINGS_SERVICE_ROOT_MAX 64U
#define SETTINGS_SERVICE_PATH_MAX 96U
#define SETTINGS_WIFI_MAX 32U
#define SETTINGS_WIFI_PATH_MAX 96U
#define SETTINGS_WIFI_SSID_MAX 32U
#define SETTINGS_DVFS_MAX 16U
#define SETTINGS_DVFS_PATH_MAX 64U
#define SETTINGS_BOOT_MAX 32U
#define SETTINGS_TEXT_MAX 128U
#define SETTINGS_DETAIL_MAX 256U

#define SETTINGS_DIRTY_WIFI       (1U<<0)
#define SETTINGS_DIRTY_DVFS       (1U<<1)
#define SETTINGS_DIRTY_RATE       (1U<<2)
#define SETTINGS_DIRTY_LOG_LEVEL  (1U<<3)
#define SETTINGS_DIRTY_LOG_SIZE   (1U<<4)
#define SETTINGS_DIRTY_BOOT       (1U<<5)
#define SETTINGS_DIRTY_DEVICES    (1U<<6)
#define SETTINGS_DIRTY_SECRET     (1U<<7)
#define SETTINGS_DIRTY_SMBIOS     (1U<<8)
#define SETTINGS_DIRTY_NOTIFICATIONS (1U<<9)

typedef struct settings_wifi_ap{
	uint8_t bssid[6];
	int64_t frequency;
	int64_t signal_mbm;
	char ssid[SETTINGS_WIFI_SSID_MAX+1U];
	size_t ssid_length;
	char security[16];
	bool open;
}settings_wifi_ap;

typedef struct settings_wifi{
	settings_wifi_ap aps[SETTINGS_WIFI_MAX];
	char path[SETTINGS_WIFI_PATH_MAX];
	char interface[16];
	char state[24];
	char authentication[24];
	char ssid[SETTINGS_WIFI_SSID_MAX+1U];
	size_t count;
	int64_t error;
	bool present;
	bool valid;
	bool results_valid;
	bool scanning;
	/* The radio can join a CCMP network under a legacy TKIP group. */
	bool tkip;
	bool claimed;
	bool authorized;
}settings_wifi;

typedef struct settings_dvfs_policy{
	char path[SETTINGS_DVFS_PATH_MAX];
	char device[16];
	char governor[24];
	char available[96];
	int64_t min;
	int64_t max;
	int64_t current;
	bool devfreq;
}settings_dvfs_policy;

typedef struct settings_boot_entry{
	char id[SETTINGS_TEXT_MAX];
	char title[SETTINGS_TEXT_MAX];
	char detail[SETTINGS_DETAIL_MAX];
	char version[64];
	char backend[16];
	bool efi;
	bool bad;
}settings_boot_entry;

typedef struct settings_smbios{
	char source[64];
	char bios_vendor[64];
	char bios_version[64];
	char system_vendor[64];
	char product[64];
	char version[64];
	char serial[64];
	char board_vendor[64];
	char board_name[64];
	size_t table_size;
	unsigned release_major;
	unsigned release_minor;
	bool present;
	bool valid;
	bool release_valid;
}settings_smbios;

typedef struct settings_services{
	notification_policy notifications;
	settings_wifi wifi;
	settings_dvfs_policy dvfs[SETTINGS_DVFS_MAX];
	settings_boot_entry boot[SETTINGS_BOOT_MAX];
	settings_smbios smbios;
	size_t dvfs_count;
	size_t boot_count;
	int bus;
	int wifi_subscription;
	int level;
	int console_level;
	int log_capacity;
	int log_size;
	int secret_error;
	int notification_error;
	int64_t blocks;
	uint64_t boot_generation;
	unsigned dirty;
	bool log_present;
	bool boot_present;
	bool secret_present;
	bool secret_migrating;
	bool blocks_present;
	bool notifications_present;
	int refresh_error;
	char wireless_root[SETTINGS_SERVICE_PATH_MAX];
	char cpufreq_root[SETTINGS_SERVICE_PATH_MAX];
	char devfreq_root[SETTINGS_SERVICE_PATH_MAX];
	char device_root[SETTINGS_SERVICE_PATH_MAX];
	char power_root[SETTINGS_SERVICE_PATH_MAX];
}settings_services;

extern settings_services*settings_services_state(void);
/* Selects the kernel service root before the UI opens its bus. */
extern int settings_services_set_root(const char*root);
/* Opens the shared bus; an unavailable bus leaves the service pages empty. */
extern void settings_services_init(void);
extern void settings_services_destroy(void);
/* Dispatches bus work, and returns the SETTINGS_DIRTY_* sources that changed. */
extern int settings_services_poll(void);

extern void settings_services_refresh_wifi(void);
extern int settings_services_wifi_scan(void);
extern int settings_services_wifi_connect(size_t index,const char*password);
extern int settings_services_wifi_connect_ap(
	const settings_wifi_ap*ap,const char*password
);
extern bool settings_services_wifi_password_valid(
	const char*security,const char*password,size_t length
);
extern int settings_services_wifi_disconnect(void);
extern void settings_services_refresh_dvfs(void);
extern int settings_services_set_governor(size_t index,const char*governor);
extern void settings_services_refresh_log(void);
extern int settings_services_set_level(bool console,int level);
extern void settings_services_refresh_boot(void);
extern int settings_services_rescan_boot(void);
extern void settings_services_refresh_smbios(void);
extern void settings_services_refresh_secrets(void);
extern void settings_services_refresh_notifications(void);
extern void settings_services_refresh_blocks(void);

/* Fills the record fields from a SMBIOS structure table. */
extern void settings_services_parse_smbios(
	const uint8_t*table,size_t size,settings_smbios*info
);

/* What a BSS's capability and information elements say it needs. */
extern void settings_services_parse_security(
	uint16_t capability,const uint8_t*ies,size_t size,char*security,size_t string_size,
	bool*open
);
/* The names a policy's AvailableGovernors property carries, one at a time. */
extern size_t settings_services_governor_at(
	const settings_dvfs_policy*policy,size_t index,char*name,size_t size
);

#endif
