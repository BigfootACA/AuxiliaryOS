/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_ABOOTIMG_IMAGE_H
#define AUXILIARYOS_USER_ABOOTIMG_IMAGE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define ABOOTIMG_NAME_MAX 16U
#define ABOOTIMG_CMDLINE_MAX 512U
#define ABOOTIMG_EXTRA_CMDLINE_MAX 1024U
#define ABOOTIMG_ID_MAX 8U
#define ABOOTIMG_PAGE_MIN 2048U
#define ABOOTIMG_PAGE_MAX 65536U
#define ABOOTIMG_VERSION_MAX 2U
#define ABOOTIMG_BASE_HEADER_SIZE 1632U
#define ABOOTIMG_V1_HEADER_SIZE 1648U
#define ABOOTIMG_V2_HEADER_SIZE 1660U
#define ABOOTIMG_SECTION_MAX (256U*1024U*1024U)
#define ABOOTIMG_FILE_MAX (512U*1024U*1024U)
/* Limit live input, prior sections and output during in-memory operations. */
#define ABOOTIMG_MEMORY_MAX ABOOTIMG_FILE_MAX

/* A section's bytes, owned by the image that holds it. */
typedef struct abootimg_section{
	uint8_t*data;
	size_t size;
}abootimg_section;

/*
 * An Android boot image header version 0, 1 or 2. Version 1 adds the
 * recovery DTBO and version 2 the DTB; both keep their own addresses.
 */
typedef struct abootimg_image{
	uint32_t header_version;
	uint32_t page_size;
	uint32_t kernel_address;
	uint32_t ramdisk_address;
	uint32_t second_address;
	uint32_t tags_address;
	uint64_t dtb_address;
	uint32_t os_version;
	uint64_t recovery_dtbo_offset;
	char name[ABOOTIMG_NAME_MAX+1U];
	char cmdline[ABOOTIMG_CMDLINE_MAX+1U];
	uint8_t id[ABOOTIMG_ID_MAX];
	char extra_cmdline[ABOOTIMG_EXTRA_CMDLINE_MAX+1U];
	abootimg_section kernel;
	abootimg_section ramdisk;
	abootimg_section second;
	abootimg_section recovery_dtbo;
	abootimg_section dtb;
}abootimg_image;

/* The header bytes a version occupies inside the first page. */
extern uint32_t abootimg_header_size(uint32_t version);
/* Page sizes are powers of two from 2048 to 65536. */
extern bool abootimg_page_size_valid(uint32_t page_size);
int abootimg_modern_unpack(const char *path, const char *dir);
int abootimg_modern_repack(const char *dir, const char *path);
/* How many bytes the page-aligned image takes with its sections. */
extern size_t abootimg_total_size(const abootimg_image*image);
extern void abootimg_image_init(abootimg_image*image);
extern void abootimg_image_free(abootimg_image*image);
extern void abootimg_section_clear(abootimg_section*section);
extern int abootimg_section_load(
	abootimg_section*section,const char*path,char*error,size_t length
);
extern int abootimg_image_update_sections(
	abootimg_image*image,const char*kernel,const char*initrd,const char*second,
	const char*dtbo,const char*dtb,char*error,size_t length
);
extern int abootimg_image_load(
	const void*data,size_t size,abootimg_image*image,char*error,size_t length
);
extern int abootimg_image_load_file(
	const char*path,abootimg_image*image,char*error,size_t length
);
extern int abootimg_image_validate(
	const abootimg_image*image,char*error,size_t length
);
extern int abootimg_image_build(
	const abootimg_image*image,void**data,size_t*size,char*error,size_t length
);
extern int abootimg_image_save_file(
	const char*path,const abootimg_image*image,char*error,size_t length
);
/* Writes every section that has both bytes and a path; none is an error. */
extern int abootimg_image_extract(
	const abootimg_image*image,const char*kernel,const char*initrd,
	const char*second,const char*dtbo,const char*dtb,char*error,size_t length
);
extern int abootimg_extract_path(
	const char*image,const char*name,char*path,size_t capacity
);
extern void abootimg_summary(const abootimg_image*image,char*text,size_t length);

#endif
