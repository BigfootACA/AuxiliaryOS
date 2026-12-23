/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_SMBIOS_H
#define KERNEL_FIRMWARE_SMBIOS_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>

typedef struct smbios3_entry{
	uint8_t anchor[5];
	uint8_t checksum;
	uint8_t length;
	uint8_t major;
	uint8_t minor;
	uint8_t document;
	uint8_t revision;
	uint8_t reserved;
	uint32_t maximum_size;
	uint64_t address;
}cdecl_attr_packed smbios3_entry;

typedef struct smbios2_entry{
	uint8_t anchor[4];
	uint8_t checksum;
	uint8_t length;
	uint8_t major;
	uint8_t minor;
	uint16_t maximum_record;
	uint8_t revision;
	uint8_t formatted[5];
	uint8_t intermediate[5];
	uint8_t intermediate_checksum;
	uint16_t table_length;
	uint32_t address;
	uint16_t structures;
	uint8_t bcd;
}cdecl_attr_packed smbios2_entry;

typedef struct smbios_record{
	uint8_t type;
	uint8_t length;
	uint16_t handle;
}cdecl_attr_packed smbios_record;

_Static_assert(sizeof(smbios3_entry)==24,"SMBIOS3 entry layout");
_Static_assert(sizeof(smbios2_entry)==31,"SMBIOS2 entry layout");
_Static_assert(sizeof(smbios_record)==4,"SMBIOS structure layout");

extern int smbios_validate_records(const void*data,size_t size,size_t*used,size_t*count);
/* The chassis type of the first system enclosure structure, zero when firmware gives none. */
extern uint8_t smbios_chassis_type(void);

#endif
