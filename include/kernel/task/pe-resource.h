/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TASK_PE_RESOURCE_H
#define KERNEL_TASK_PE_RESOURCE_H

#include<kernel/task/pe-load.h>

#define PE_RESOURCE_NAME_STRING UINT32_C(0x80000000)
#define PE_RESOURCE_DATA_DIRECTORY UINT32_C(0x80000000)
#define PE_RESOURCE_OFFSET_MASK UINT32_C(0x7fffffff)

typedef struct pe_resource_directory{
	uint32_t characteristics;
	uint32_t timestamp;
	uint16_t major;
	uint16_t minor;
	uint16_t named_count;
	uint16_t id_count;
}pe_resource_directory;

typedef struct pe_resource_entry{
	uint32_t name;
	uint32_t offset;
}pe_resource_entry;

typedef struct pe_resource_data{
	uint32_t virtual_address;
	uint32_t size;
	uint32_t code_page;
	uint32_t reserved;
}pe_resource_data;

static_assert(sizeof(pe_resource_directory)==16,"PE resource directory ABI");
static_assert(sizeof(pe_resource_entry)==8,"PE resource entry ABI");
static_assert(sizeof(pe_resource_data)==16,"PE resource data ABI");

/* Returns the first name/language payload for a named type; outputs stay unchanged on errors. */
/* Both directory metadata and payload must be backed by initialized bytes in the parsed image. */
extern int pe_image_resource_find(
	const pe_image*image,const void*backing,size_t capacity,const uint16_t*type,size_t units,pe_resource_data*resource
);

#endif
