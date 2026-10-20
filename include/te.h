/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef PI_TE_IMAGE_H
#define PI_TE_IMAGE_H

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<pe.h>

#define TE_IMAGE_SIGNATURE UINT16_C(0x5a56)

typedef enum te_directory_index{
	TE_DIRECTORY_RELOCATION,
	TE_DIRECTORY_DEBUG,
	TE_DIRECTORY_COUNT,
}te_directory_index;

typedef struct te_image_header{
	uint16_t signature;
	uint16_t machine;
	uint8_t sections;
	uint8_t subsystem;
	uint16_t stripped_size;
	uint32_t entry;
	uint32_t code_base;
	uint64_t image_base;
	pe_data_dir directories[TE_DIRECTORY_COUNT];
}cdecl_attr_packed te_image_header;

static_assert(sizeof(te_image_header)==40,"PI TE header ABI");
static_assert(offsetof(te_image_header,image_base)==16,"PI TE image base ABI");

#endif
