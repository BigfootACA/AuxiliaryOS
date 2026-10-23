/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_SMBIOS_PLATFORM_H
#define KERNEL_FIRMWARE_SMBIOS_PLATFORM_H

#include<stdint.h>
#include<stdbool.h>

/* What platform drivers know beyond the device tree; zero or empty is unknown. */
typedef struct smbios_platform_info{
	char serial[24];
	uint8_t uuid[16];
	bool has_uuid;
	char soc[32];
	char processor[64];
	uint32_t system_cache_kb;
	uint32_t system_cache_ways;
	uint8_t memory_type;
	uint16_t memory_speed;
	uint16_t memory_width;
	char memory_vendor[32];
}smbios_platform_info;

typedef struct smbios_platform_source{
	void(*describe)(smbios_platform_info*info);
}smbios_platform_source;

#define REGISTER_SMBIOS_PLATFORM_SOURCE(_source) INITDATA(smbios_##_source,INITDATA_SMBIOS_SOURCE,&_source)

#endif
