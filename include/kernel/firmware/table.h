/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_TABLE_H
#define KERNEL_FIRMWARE_TABLE_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>

typedef enum firmware_table_format{
	FIRMWARE_TABLE_FDT,
	FIRMWARE_TABLE_SMBIOS2,
	FIRMWARE_TABLE_SMBIOS3,
	FIRMWARE_TABLE_FORMAT_COUNT,
}firmware_table_format;

typedef struct firmware_table firmware_table;

/* Registry owns immutable source snapshots, independent of EFI or VM objects. */
extern firmware_table*firmware_table_ref(firmware_table*table);
extern void firmware_table_unref(firmware_table*table);
extern firmware_table*firmware_table_get(firmware_table_format format);
extern int firmware_table_publish(firmware_table*table);
extern firmware_table_format firmware_table_kind(const firmware_table*table);
extern size_t firmware_table_size(const firmware_table*table);
/* The retained immutable source bytes, valid while the reference is held. */
extern const void*firmware_table_data(const firmware_table*table);
extern int firmware_table_materialize(const firmware_table*table,void*buffer,size_t size,uint64_t physical);
extern firmware_table*firmware_table_capture_fdt(const void*data,size_t size);
extern firmware_table*firmware_table_capture_smbios(const void*entry,size_t entry_size,const void*data,size_t size);
extern firmware_table*firmware_table_generate_smbios(void);
/* The same baseline SMBIOS described from fdt, which may be NULL, instead of the boot device tree. */
extern firmware_table*firmware_table_generate_smbios_fdt(const void*fdt);
extern int firmware_table_replace(firmware_table*table);
extern int firmware_table_remove(firmware_table_format format);
extern int firmware_tables_init(void);
/* Advances after every successful firmware table set replacement. */
extern uint64_t firmware_table_generation(void);
/* Called before boot-services RAM is handed to the page allocator. */
extern void firmware_tables_preserve_boot(void);

#endif
