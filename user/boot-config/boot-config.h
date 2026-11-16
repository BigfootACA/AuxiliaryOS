/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_BOOT_CONFIG_H
#define AUXILIARYOS_USER_BOOT_CONFIG_H

#include<bcdedit.h>
#include<gui/lvgl-app-host.h>
#include<lvgl.h>

#define BOOT_CONFIG_PATH_MAX 1024U
#define BOOT_CONFIG_TEXT_MAX 512U
#define BOOT_CONFIG_PATH_COUNT_MAX 8U
#define BOOT_CONFIG_REGION_COUNT_MAX 6U

typedef struct boot_config_memory_region{
	uint64_t base;
	uint64_t size;
}boot_config_memory_region;

typedef struct boot_config_linux_data{
	char abootimg[BOOT_CONFIG_PATH_MAX];
	char kernel[BOOT_CONFIG_PATH_MAX];
	char initrd[BOOT_CONFIG_PATH_COUNT_MAX][BOOT_CONFIG_PATH_MAX];
	size_t initrd_count;
	char dtbo[BOOT_CONFIG_PATH_COUNT_MAX][BOOT_CONFIG_PATH_MAX];
	size_t dtbo_count;
	char dtb[BOOT_CONFIG_PATH_MAX];
	char cmdline[BOOT_CONFIG_TEXT_MAX];
	boot_config_memory_region framebuffer;
	boot_config_memory_region memory;
	bool use_efi;
	bool skip_dtb;
	bool skip_dtbo;
	bool skip_initrd;
	bool skip_efi_memory_map;
	bool skip_kernel_fdt_memory;
	bool skip_kernel_fdt_cmdline;
	bool match_kernel_fdt_model;
	bool ignore_dtbo_error;
	bool update_framebuffer;
	bool load_custom_addresses;
	boot_config_memory_region load_address;
	boot_config_memory_region kernel_address;
	boot_config_memory_region initrd_address;
	boot_config_memory_region dtb_address;
}boot_config_linux_data;

typedef struct boot_config_efi_data{
	char path[BOOT_CONFIG_PATH_MAX];
	char firmware_volume_guid[40];
	char options[BOOT_CONFIG_TEXT_MAX];
	bool options_widechar;
}boot_config_efi_data;

typedef enum boot_config_dialog_kind{
	BOOT_CONFIG_DIALOG_NONE,
	BOOT_CONFIG_DIALOG_CREATE,
	BOOT_CONFIG_DIALOG_COPY,
	BOOT_CONFIG_DIALOG_DESCRIPTION,
	BOOT_CONFIG_DIALOG_PATH,
	BOOT_CONFIG_DIALOG_DEVICE,
	BOOT_CONFIG_DIALOG_LOCALE,
	BOOT_CONFIG_DIALOG_TIMEOUT,
	BOOT_CONFIG_DIALOG_OPEN,
	BOOT_CONFIG_DIALOG_APP_ITEM,
	BOOT_CONFIG_DIALOG_INFO,
	BOOT_CONFIG_DIALOG_BOOT_DATA,
	BOOT_CONFIG_DIALOG_EFI_EXTRA,
	BOOT_CONFIG_DIALOG_LINUX_EXTRA,
	BOOT_CONFIG_DIALOG_MEMORY_REGION,
	BOOT_CONFIG_DIALOG_UEFI_OPTION,
}boot_config_dialog_kind;

typedef struct boot_config_app{
	bcd_store*store;
	bool open;
	char path[BOOT_CONFIG_PATH_MAX];
	char selected[40];
	char status[256];
	bcd_object**order;
	size_t order_count;
	lv_obj_t*screen;
	lv_obj_t*list;
	lv_obj_t*detail;
	lv_obj_t*dialog;
	lv_obj_t*input;
	lv_obj_t*dialog_error;
	lv_obj_t*app_item_select;
	lv_obj_t*app_item_title;
	lv_obj_t*app_item_path;
	lv_obj_t*app_item_root;
	lv_obj_t*app_item_language;
	lv_obj_t*app_item_inherited;
	lv_obj_t*app_item_pass_count;
	lv_obj_t*app_item_failure_count;
	lv_obj_t*app_item_resume_custom;
	lv_obj_t*app_item_resume_debug;
	lv_obj_t*info_description;
	lv_obj_t*info_timeout;
	lv_obj_t*info_language;
	lv_obj_t*info_boot_menu;
	lv_obj_t*info_integrity;
	lv_obj_t*info_no_error;
	lv_obj_t*info_attempt_resume;
	lv_obj_t*info_process_actions;
	lv_obj_t*info_persist_sequence;
	lv_obj_t*info_advanced_options;
	lv_obj_t*info_options_edit;
	lv_obj_t*info_default;
	lv_obj_t*info_resume;
	lv_obj_t*info_display_order;
	lv_obj_t*info_boot_sequence;
	lv_obj_t*info_tools_order;
	lv_obj_t*data_element;
	lv_obj_t*data_type;
	lv_obj_t*data_disk;
	lv_obj_t*data_partition;
	lv_obj_t*data_signature;
	lv_obj_t*data_offset;
	lv_obj_t*data_container;
	lv_obj_t*data_path;
	lv_obj_t*data_options;
	boot_config_dialog_kind dialog_kind;
	bcd_object*edit_object;
	bcd_object**app_items;
	size_t app_item_count;
	bcd_object*app_item;
	uint32_t data_element_type;
	lv_obj_t*extra_kind;
	lv_obj_t*extra_path;
	lv_obj_t*extra_guid;
	lv_obj_t*extra_options;
	lv_obj_t*extra_widechar;
	lv_obj_t*extra_kernel;
	lv_obj_t*extra_initrd;
	lv_obj_t*extra_dtbo;
	lv_obj_t*extra_dtb;
	lv_obj_t*extra_cmdline;
	lv_obj_t*extra_region_base;
	lv_obj_t*extra_region_size;
	lv_obj_t*extra_uefi_option;
	boot_config_memory_region extra_region;
	bool pending;
}boot_config_app;

extern int boot_config_memory_region_validate(
	const boot_config_memory_region*region
);
extern int boot_config_efi_data_validate(const boot_config_efi_data*data);
extern int boot_config_linux_data_validate(const boot_config_linux_data*data);

extern int boot_config_init(boot_config_app*app,const char*path);
extern int boot_config_open(boot_config_app*app,const char*path);
extern void boot_config_destroy(boot_config_app*app);
extern void boot_config_build(lv_obj_t*screen,void*opaque);

#endif
