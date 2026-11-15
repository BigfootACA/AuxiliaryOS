/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_UEFI_DXE_LOAD_PRIVATE_H
#define AUXILIARYOS_USER_UEFI_DXE_LOAD_PRIVATE_H

#include"uefi-dxe-load.h"
#include<gui/file-chooser.h>
#include<gui/lvgl-material.h>
#include<lvgl.h>
#include<sys/window.h>

#define UEFI_DXE_SELECTED_NONE SIZE_MAX

typedef struct uefi_dxe_ui uefi_dxe_ui;
typedef struct uefi_dxe_job uefi_dxe_job;

struct uefi_dxe_ui{
	const char*title;
	char initial_path[UEFI_DXE_PATH_MAX];
	int bus;
	pid_t shell_pid;
	lv_obj_t*screen;
	lv_obj_t*status;
	lv_obj_t*list;
	lv_obj_t*path;
	lv_obj_t*browse_button;
	lv_obj_t*dialog;
	lv_obj_t*dialog_error;
	lv_obj_t*load_button;
	bool dialog_unload;
	size_t selected;
	size_t count;
	size_t item_count;
	size_t item_capacity;
	lv_obj_t**items;
	uefi_dxe_config pending;
	lv_timer_t*jobs;
	uefi_dxe_job*load_job;
	uefi_dxe_job*unload_job;
	gui_file_chooser_call*chooser;
	aux_efi_domain_info runtimes[UEFI_DXE_RUNTIMES_MAX];
};

extern void uefi_dxe_ui_init(uefi_dxe_ui*ui);
extern void uefi_dxe_ui_destroy(uefi_dxe_ui*ui);
extern void uefi_dxe_ui_build(lv_obj_t*screen,void*opaque);
extern int uefi_dxe_ui_event(const struct window_event*event,void*opaque);

#ifdef UEFI_DXE_LOAD_TEST
extern unsigned uefi_dxe_test_job_allocations(void);
extern void uefi_dxe_test_job_allocations_reset(void);
#endif

#endif
