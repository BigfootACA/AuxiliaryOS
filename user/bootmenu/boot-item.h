#ifndef AUXILIARYOS_USER_BOOT_ITEM_H
#define AUXILIARYOS_USER_BOOT_ITEM_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<ipcbus-value.h>

#define BOOT_CONFIG_PATH_MAX 1024U
#define BOOT_CONFIG_TEXT_MAX 512U
#define BOOT_CONFIG_PATH_COUNT_MAX 8U
#define BOOT_CONFIG_REGION_COUNT_MAX 6U
#define BOOT_ITEM_ID_MAX 128U
#define BOOT_ITEM_NAME_MAX 128U
#define BOOT_ITEM_DESCRIPTION_MAX 256U
#define BOOT_ITEM_ICON_MAX 128U
#define BOOT_ITEM_NAMESPACE "service/bootmgr"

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

typedef enum boot_item_mode{
	BOOT_ITEM_FOLDER,
	BOOT_ITEM_EFI,
	BOOT_ITEM_LINUX,
	BOOT_ITEM_UEFI_OPTION,
}boot_item_mode;

typedef struct boot_item{
	char id[BOOT_ITEM_ID_MAX];
	char name[BOOT_ITEM_NAME_MAX];
	char description[BOOT_ITEM_DESCRIPTION_MAX];
	char icon[BOOT_ITEM_ICON_MAX];
	char parent[BOOT_ITEM_ID_MAX];
	bool enabled;
	bool shown;
	bool persist;
	boot_item_mode mode;
	union{
		boot_config_efi_data efi;
		boot_config_linux_data linux_data;
		uint16_t uefi_option;
	}extra;
}boot_item;

extern int boot_config_memory_region_validate(const boot_config_memory_region*region);
extern int boot_config_efi_data_validate(const boot_config_efi_data*data);
extern int boot_config_linux_data_validate(const boot_config_linux_data*data);
extern int boot_item_validate(const boot_item*item);
extern ipcbus_value*boot_item_encode(const boot_item*item);
extern int boot_item_decode(boot_item*item,const ipcbus_value*value);
extern int boot_item_load(int bus,const char*id,boot_item*item);
extern int boot_item_save(int bus,const boot_item*item);
extern int boot_item_delete(int bus,const char*id);
extern int boot_item_manage(int bus,const boot_item*original,const boot_item*item);

#endif
