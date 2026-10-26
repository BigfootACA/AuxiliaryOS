/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_PORTAL_H
#define AUXILIARYOS_PORTAL_H
#include<ipcbus.h>
#include<gui/lvgl-window.h>

#define PORTAL_PATH "/system/portal"
#define PORTAL_QUEUE_MAX 16
#define PORTAL_CHOICES_MAX 4
#define PORTAL_TIMEOUT_MAX 120000

typedef struct portal_request{
	char kind[32],title[129],body[1025],icon[97],requester[65];
	char choices[PORTAL_CHOICES_MAX][65];
	unsigned count,timeout;
	bool remember;
}portal_request;

typedef struct portal_item{
	portal_request request;
	ipcbus_call*call;
	uint64_t id,bus,deadline,adb_id;
	uid_t uid;
	pid_t pid;
	char origin[IPCBUS_PATH_MAX],key[1025];
}portal_item;

typedef struct portal{
	int bus,backend,events;
	uint64_t next_id,shown,last_tick,adb_check;
	portal_item items[PORTAL_QUEUE_MAX];
	size_t count;
	aux_lv_window*window;
	void*remember;
	bool raise,adb_dirty,answer,remember_choice;
	unsigned choice;
	const char*path;
	const gui_window_client_ops*ops;
	void*ops_opaque;
}portal;

extern uint64_t portal_now(void);
extern int portal_request_read(ipcbus_view value,portal_request*request);
extern void portal_request_write(ipcbus_writer*writer,const portal_request*request);
extern int portal_open(portal*service,const char*path);
extern void portal_close(portal*service);
extern int portal_step(portal*service,int timeout);
extern void portal_finish(portal*service,size_t index,unsigned choice,bool remember,const char*reason);
extern void portal_announce(portal*service,const portal_item*item,const char*state);
extern int portal_ui_show(portal*service);
extern void portal_ui_close(portal*service);
extern int portal_adb_refresh(portal*service);
extern int portal_adb_answer(portal*service,const portal_item*item,unsigned choice,bool remember);
extern int portal_adb_fingerprint(const char*key,char*text,size_t size);
extern int portal_adb_remember(const char*directory,const char*key);
extern int portal_adb_trust(int bus,const char*key,bool save);
#endif
