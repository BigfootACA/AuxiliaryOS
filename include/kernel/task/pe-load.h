/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TASK_PE_LOAD_H
#define KERNEL_TASK_PE_LOAD_H

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<pe.h>

typedef enum pe_directory_index{
	PE_DIRECTORY_IMPORT=1,
	PE_DIRECTORY_RESOURCE=2,
	PE_DIRECTORY_BASE_RELOCATION=5,
	PE_DIRECTORY_TLS=9,
	PE_DIRECTORY_DELAY_IMPORT=13,
}pe_directory_index;

typedef enum pe_image_format{
	PE_IMAGE_PE,
	PE_IMAGE_TE,
}pe_image_format;

typedef struct pe_reader{
	int(*read)(void*context,uint64_t offset,void*buffer,size_t size);
	void*context;
	uint64_t size;
}pe_reader;

typedef struct pe_image{
	uint64_t preferred_base;
	uint32_t size;
	uint32_t headers_size;
	uint32_t entry;
	uint32_t alignment;
	uint16_t subsystem;
	uint16_t section_count;
	pe_image_format format;
	/* TE section offsets are normalized, but relocation blocks retain PE RVAs. */
	uint32_t rva_bias;
	bool relocations_stripped;
	pe_data_dir relocations;
	pe_data_dir resources;
	pe_section_header*sections;
}pe_image;

/* Outputs must be empty; close releases only parser metadata, never backing. */
extern int pe_image_parse(const pe_reader*reader,pe_image*image);
extern void pe_image_close(pe_image*image);
extern int pe_image_load(const pe_reader*reader,const pe_image*image,void*backing,size_t capacity,uint64_t address);

#endif
