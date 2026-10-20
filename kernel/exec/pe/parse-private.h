/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_EXEC_PE_PARSE_PRIVATE_H
#define KERNEL_EXEC_PE_PARSE_PRIVATE_H

#include<kernel/task/pe-load.h>

#define PE_SECTION_LIMIT 96U

extern bool pe_range_valid(uint64_t start,uint64_t size,uint64_t limit);
extern int pe_read_header(const pe_reader*reader,uint64_t offset,void*buffer,size_t size);
extern int pe_validate_sections(const pe_reader*reader,const pe_image*image,uint32_t file_alignment);
extern int pe_image_parse_te(const pe_reader*reader,pe_image*image);

#endif
