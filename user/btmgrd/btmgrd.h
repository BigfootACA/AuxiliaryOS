/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _BTMGRD_H
#define _BTMGRD_H
#include<ipcbus.h>
#include<stdbool.h>
#include<stdint.h>
#include<limits.h>

#define BTMGR_KEYS 32U
#define BTMGR_DEVICES 64U
#define BTMGR_ADAPTERS 8U
struct bt_store{
	ipcbus_value*keys[BTMGR_KEYS];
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
extern int btmgr_run(void);
#endif
