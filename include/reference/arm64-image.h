/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef REFERENCE_ARM64_IMAGE_H
#define REFERENCE_ARM64_IMAGE_H

#include<defines.h>
#include<stdint.h>
#include<assert.h>

#define ARM64_IMAGE_MAGIC UINT32_C(0x644d5241)
#define ARM64_IMAGE_PLACEMENT UINT64_C(0x200000)

typedef enum arm64_image_flag{
	ARM64_IMAGE_BIG_ENDIAN=0x01,
	ARM64_IMAGE_PAGE_SIZE=0x06,
	ARM64_IMAGE_ANY_PHYSICAL_BASE=0x08,
}arm64_image_flag;

typedef struct arm64_image_header{
	uint32_t code[2];
	uint64_t text_offset;
	uint64_t image_size;
	uint64_t flags;
	uint64_t reserved[3];
	uint32_t magic;
	uint32_t pe_offset;
}cdecl_attr_packed arm64_image_header;

static_assert(sizeof(arm64_image_header)==64,"ARM64 Linux Image header ABI");

#endif
