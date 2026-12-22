/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef USER_BOOTMGRD_H
#define USER_BOOTMGRD_H

#include"../bootmenu/bootmenu-private.h"
#include<aux/efi.h>
#include<aux/permissions.h>
#include"../bootmenu/boot-item.h"
#include"../boot-linux/boot-linux.h"
#include<ipcbus.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<sys/types.h>

/* Where the kernel counts block device nodes coming and going. */
#define BOOTMGRD_DEVICES_PATH "/kernel/devices"
#define BOOTMGRD_DEVICES_NAME "Blocks"
/* The group allowed to choose the next image and read boot variables. */
#define BOOTMGRD_BOOT_GID AUX_EFI_BOOT_GID
#define BOOTMGRD_KEXEC_GID AUX_KEXEC_GID

typedef struct bootmgrd_dma_survey{
	size_t stores;
	size_t mapping;
}bootmgrd_dma_survey;

typedef struct bootmgrd_dma_disk_ops{
	int(*survey_store)(const char*root,bootmgrd_dma_survey*survey);
	int(*mount_ntfs)(const char*source,const char*target,const char*options);
	int(*unmount)(const char*target);
}bootmgrd_dma_disk_ops;

/* How entries are found and started, and where devices are counted; a test swaps in its own. */
typedef struct bootmgrd_ops{
	int(*scan)(bootmenu_list*list);
	int(*scan_items)(int bus,bootmenu_list*list);
	int(*boot)(const bootmenu_entry*entry,int32_t*exit_code,uint64_t*status);
	/* EFI variables as the kernel reports them, and a checked write for the hardware; 0 or -errno. */
	int(*efi_variables)(int bus,ipcbus_writer*writer);
	int(*efi_set_variable)(int bus,ipcbus_writer*writer);
	int(*dma_survey)(bootmgrd_dma_survey*survey);
	int(*efi_set_variables)(int bus,const ipcbus_message*const*messages,size_t count);
	int(*update_items)(int bus,ipcbus_view request);
	int(*read_items)(int bus,ipcbus_writer*writer);
	/* Reboot after an unattended boot cannot be completed. Tests may replace it. */
	int(*reboot)(void);
	const char*efi;
	const char*devices;
	const char*block;
}bootmgrd_ops;

extern const bootmgrd_ops bootmgrd_default_ops;
extern int bootmgrd_boot_efi(const bootmenu_entry*entry,int32_t*exit_code,uint64_t*status);
/* Exercise runner return handling without changing production reset semantics. */
extern int bootmgrd_boot_efi_test(const bootmenu_entry*entry,int32_t*exit_code,uint64_t*status);
extern int bootmgrd_dma_survey_store(const char*root,bootmgrd_dma_survey*survey);
extern int bootmgrd_dma_survey_partition(
	const char*name,const bootmgrd_dma_disk_ops*ops,bootmgrd_dma_survey*survey
);
extern int bootmgrd_dma_survey_disks(bootmgrd_dma_survey*survey);
extern aux_efi_dma_handoff bootmgrd_windows_dma_handoff(const bootmgrd_ops*ops,const char*path);
typedef struct bcd_store bcd_store;
/* Whether the BCD starts a boot debugger over USB, on a store that is open. */
extern bool bootmgrd_bcd_usb_boot_debugger(bcd_store*store);
/* Where the BCD lies for a bootmgfw.efi path; false for any other image. */
extern bool bootmgrd_windows_bcd_path(const char*loader,char*path,size_t size);
/* Whether AuxOS must let go of the USB debug port before this loader runs. */
extern bool bootmgrd_windows_debug_yield(const char*loader);
extern int bootmgrd_boot_entry(const bootmenu_entry*entry,int32_t*exit_code,uint64_t*status);
extern int bootmgrd_efi_variables(int bus,ipcbus_writer*writer);
/* Keep only what the boot menu needs from the kernel's variable database. */
extern int bootmgrd_efi_filter_variables(ipcbus_view source,ipcbus_writer*writer);
extern int bootmgrd_efi_runtimes(int bus,ipcbus_writer*writer);
extern int bootmgrd_efi_runtimes_at(int bus,const char*path,ipcbus_writer*writer);
/* Apply the EFI write policy and serialize exactly what a backend may receive. */
extern int bootmgrd_efi_check_variable(const ipcbus_message*message,ipcbus_writer*writer);
extern int bootmgrd_efi_check_references(
	ipcbus_view request,ipcbus_view staged,ipcbus_view snapshot
);
extern int bootmgrd_efi_set_variable(int bus,ipcbus_writer*writer);
extern int bootmgrd_efi_set_variables_from_view(
	const bootmgrd_ops*ops,int bus,ipcbus_view values
);
extern int bootmgrd_update_items(int bus,ipcbus_view request);
extern int bootmgrd_read_items(int bus,ipcbus_writer*writer);
extern int bootmgrd_scan_items(int bus,bootmenu_list*list);
extern int bootmgrd_item_linux_config(const boot_item*item,linux_boot_config*config);
/* Parse bootmgr.autoboot arguments from one kernel command line. */
extern int bootmgrd_autoboot_parse(
	const char*cmdline,char*entry,size_t entry_size,unsigned*delay
);

typedef struct bootmgrd{
	const bootmgrd_ops*ops;
	const char*path;
	int bus;
	int entries;
	int runtimes;
	int devices_watch;
	int config_watch;
	int config_method_watch;
	/* The kernel's EFI change channel, and whether runtimes came since. */
	int runtimes_watch;
	bool runtimes_dirty;
	bootmenu_list list;
	/* Moves each time the published entries change. */
	uint64_t generation;
	/* The kernel's device count the last scan answered to. */
	int64_t devices_seen;
	/* Devices changed, or someone asked: scan again once nothing is booting. */
	bool rescan;
	/* An entry being started: its child, the pipe it answers on, and the call that waits for it. */
	pid_t child;
	int child_pipe;
	ipcbus_call*boot_call;
	/* The unattended boot deadline and its terminal result. */
	char autoboot_id[BOOTMENU_ID_MAX];
	uint64_t autoboot_deadline_ms;
	uint64_t autoboot_wait_deadline_ms;
	bool autoboot_pending;
	bool autoboot_cancelled;
	bool autoboot_started;
	bool autoboot_failed;
	bool autoboot_waiting;
}bootmgrd;

/* Serves at path (BOOTMGR_BUS_PATH for NULL) once a first scan is done. */
extern int bootmgrd_open(bootmgrd*state,const char*path,const bootmgrd_ops*ops);
extern void bootmgrd_close(bootmgrd*state);
/* Waits up to timeout_ms for the bus or a booting child, then does what came. */
extern int bootmgrd_step(bootmgrd*state,int timeout_ms);
/* Scans now and publishes what changed. */
extern int bootmgrd_scan(bootmgrd*state);
extern int bootmgrd_set_policy(bootmgrd*state,const bootmenu_view_policy*policy);
extern int bootmgrd_run(bootmgrd*state,volatile sig_atomic_t*stopping);
/* Starts an entry from a child; 0, or -errno. */
extern int bootmgrd_start(bootmgrd*state,const bootmenu_entry*entry);

#endif
