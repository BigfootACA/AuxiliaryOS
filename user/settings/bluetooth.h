/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SETTINGS_BLUETOOTH_H
#define _SETTINGS_BLUETOOTH_H
#include<ipcbus.h>
#include<stdbool.h>

typedef struct settings_bluetooth{
	int bus,error;
	bool watched,dirty;
	uint64_t version;
	ipcbus_value*state;
}settings_bluetooth;

extern void settings_bluetooth_close(settings_bluetooth*bt);
extern int settings_bluetooth_refresh(settings_bluetooth*bt);
/* Reads the state again only after btd announced a change. */
extern int settings_bluetooth_poll(settings_bluetooth*bt);
extern int settings_bluetooth_call(settings_bluetooth*bt,const char*adapter,const char*method,const ipcbus_value*args);
#endif
