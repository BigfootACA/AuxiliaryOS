/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_WALLPAPERD_H
#define AUXILIARYOS_WALLPAPERD_H

#include<gui/shell-prefs.h>
#include<ipcbus.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>

#define WALLPAPER_BUS_PATH "/desktop/wallpaper"
#define WALLPAPER_STATE_DIR "/var/lib/auxiliaryos/wallpaper"
#define WALLPAPER_ID_LENGTH 32U
#define WALLPAPER_DISK_MAGIC UINT32_C(0x41575052)
#define WALLPAPER_DISK_VERSION 1U

typedef struct wallpaper_record{
	char id[WALLPAPER_ID_LENGTH+1U];
	shell_prefs_wallpaper preset;
	bool image;
	uint32_t width;
	uint32_t height;
}wallpaper_record;

typedef enum wallpaper_store_fault{
	WALLPAPER_STORE_FAULT_NONE,
	WALLPAPER_STORE_FAULT_NO_SPACE,
	WALLPAPER_STORE_FAULT_FILE_SYNC,
	WALLPAPER_STORE_FAULT_RENAME,
	WALLPAPER_STORE_FAULT_DIR_SYNC,
	WALLPAPER_STORE_FAULT_PARENT_SYNC,
	WALLPAPER_STORE_FAULT_RECOVERY_SYNC,
}wallpaper_store_fault;

typedef struct wallpaper_store{
	int dirfd;
	bool strict;
	bool uncertain;
	wallpaper_store_fault fault;
}wallpaper_store;

extern int wallpaper_store_open(wallpaper_store*store,const char*path,bool strict);
extern void wallpaper_store_close(wallpaper_store*store);
extern int wallpaper_store_load(
	wallpaper_store*store,wallpaper_record*record,bool*exists
);
extern int wallpaper_store_commit(
	wallpaper_store*store,const wallpaper_record*record
);
/* Set an unreadable record aside, once: the first one kept is never replaced. */
extern int wallpaper_store_keep_invalid(wallpaper_store*store);
extern void wallpaper_store_set_fault(wallpaper_store*store,wallpaper_store_fault fault);

typedef struct wallpaperd{
	int bus;
	int state_property;
	int events;
	int set_preset;
	wallpaper_store store;
	wallpaper_record record;
	const char*state_dir;
	bool strict;
	bool owns_bus;
	bool invalid_current;
	bool unsaved;
	bool failed;
	bool property_fault;
}wallpaperd;

extern int wallpaperd_open(wallpaperd*state,int bus,const char*state_dir,bool strict);
extern void wallpaperd_close(wallpaperd*state);
extern int wallpaperd_step(wallpaperd*state,int timeout_ms);
extern int wallpaperd_run(wallpaperd*state,volatile sig_atomic_t*stopping);

#endif
