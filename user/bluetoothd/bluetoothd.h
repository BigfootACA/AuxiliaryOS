/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _BLUETOOTHD_H
#define _BLUETOOTHD_H
#include<ipcbus.h>
#include<stdbool.h>
#include<stdint.h>
#include<limits.h>

#define BLUETOOTH_KEYS 32U
#define BLUETOOTH_DEVICES 64U
#define BLUETOOTH_ADAPTERS 8U
struct bt_store{
	ipcbus_value*keys[BLUETOOTH_KEYS];
	unsigned count;
	int bus;
	bool secret;
};

extern bool bt_key_valid(ipcbus_view key);
extern int bt_store_open_secret(struct bt_store*store,int bus);
extern int bt_store_reopen_secret(struct bt_store*store,int bus);
extern int bt_store_add(struct bt_store*store,ipcbus_view key);
extern int bt_store_save(struct bt_store*store);
extern void bt_store_close(struct bt_store*store);
extern int bluetoothd_backend_status(int client,int*error);
extern bool bluetoothd_backend_pending(int error);
extern int bluetoothd_run(void);
extern bool bt_address_from_bytes(const uint8_t*data,size_t length,char out[18]);
extern bool bt_vendor_address(char out[18]);
#endif
