/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_BOOT_CONFIG_STORE_H
#define AUXILIARYOS_USER_BOOT_CONFIG_STORE_H

#include<bcdedit.h>

enum{
	BOOT_DATA_BOOT,
	BOOT_DATA_GPT_PARTITION,
	BOOT_DATA_MBR_PARTITION,
	BOOT_DATA_WIM,
	BOOT_DATA_LOCATE,
	BOOT_DATA_VHD,
	BOOT_DATA_GPT_DISK,
	BOOT_DATA_MBR_DISK,
};

/* The parts of a device as the boot data form shows them. */
typedef struct boot_device_fields{
	uint32_t form;
	char disk[40],partition[40],signature[16],offset[32];
	char*container,*path,*options;
}boot_device_fields;

/* What an application item form holds; a null part stays as it is stored. */
typedef struct boot_app_item{
	const char*title,*path,*root,*locale,*inherited,*pass,*failure;
	int resume_custom,resume_debug;
}boot_app_item;

/* Model steps shared by the LVGL and the XML boot configuration. */
extern bcd_object**boot_order(bcd_store*store,size_t*count);
extern bool boot_object_is_entry(bcd_object*object);
extern void boot_device_fields_load(bcd_device*device,boot_device_fields*fields);
extern void boot_device_fields_clear(boot_device_fields*fields);
extern char*boot_device_compose(const boot_device_fields*fields);
extern int boot_device_save(bcd_object*object,uint32_t type,const char*text);
extern int boot_app_item_apply(bcd_object*object,const boot_app_item*item);

#endif
