/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_MM_BOOT_MEMORY_H
#define KERNEL_MM_BOOT_MEMORY_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>

typedef struct mm_boot_memory_source{
	const char*name;
	/* 0 supplies RAM; ENOENT leaves the map untouched; other errors abort. */
	int(*scan)(void);
}mm_boot_memory_source;

#define REGISTER_MM_BOOT_MEMORY_SOURCE(source) INITDATA(source,INITDATA_MM_BOOT_MEMORY_SOURCE,&source)

#endif
