/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_TABLE_PRIVATE_H
#define KERNEL_FIRMWARE_TABLE_PRIVATE_H

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<efi/efi_types.h>
#include<kernel/core/spinlock.h>
#include<kernel/firmware/table.h>
#include<kernel/firmware/smbios.h>

#define FIRMWARE_TABLE_MAX_SIZE (1024U*1024U)
/* Matches Linux arm64 MAX_FDT_SIZE; vendor device trees exceed 1 MiB. */
#define FIRMWARE_TABLE_FDT_MAX_SIZE (2U*1024U*1024U)

struct firmware_table{
	unsigned refs;
	firmware_table_format format;
	size_t size;
	size_t payload;
	size_t payload_size;
	uint8_t bytes[];
};

extern firmware_table*firmware_table_new(firmware_table_format format,size_t size);
extern uint8_t firmware_checksum(const void*buffer,size_t size);
extern const char*firmware_board_name(char*buff,size_t len);
extern bool machine_description_by_board(void);
extern int firmware_source_range(const efi_memory_descriptor*map,size_t map_size,
	size_t desc_size,uint64_t address,size_t size);

#endif
