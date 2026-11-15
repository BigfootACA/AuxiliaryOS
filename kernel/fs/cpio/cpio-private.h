/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_FS_CPIO_PRIVATE_H
#define KERNEL_FS_CPIO_PRIVATE_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/initdata.h>
#include<kernel/core/fdt.h>

/* The largest fixed header a registered variant may declare. */
#define CPIO_HEADER_MAX 128U
#define CPIO_MAGIC_LEN  6U

/* One fixed header, already decoded into host fields. */
typedef struct cpio_header{
	uint32_t mode;
	uint32_t uid;
	uint32_t gid;
	uint32_t filesize;
	uint32_t devmajor;
	uint32_t devminor;
	uint32_t rdevmajor;
	uint32_t rdevminor;
	uint32_t namesize;
	uint32_t check;
}cpio_header;

/* Layout and field decoding of one archive header. */
typedef struct cpio_format{
	size_t header_size;
	size_t align;
	bool(*decode)(const void*raw,cpio_header*out);
	bool(*trailer)(const char*name);
}cpio_format;

/* One archive variant: the magic it is recognised by and its format. */
typedef struct cpio_variant{
	const char*name;
	char magic[CPIO_MAGIC_LEN+1];
	const cpio_format*format;
}cpio_variant;

/* The newc layout, shared by the variants that only differ by magic. */
extern const cpio_format cpio_ascii_format;

extern int cpio_variant_register(const cpio_variant*variant);
extern bool initramfs_range_ok(fdt tree,uint64_t start,uint64_t size);
extern const cpio_variant*cpio_variant_find(const void*image,size_t size);
extern int initramfs_validate(const void*image,size_t size,size_t expected_size,const char*magic);
extern int initramfs_payload_size(const void*image,size_t size,size_t*payload);
extern int initramfs_bootconfig_text(const void*image,size_t size,const char**text,size_t*length);
extern int initramfs_map_payload(void*phys,size_t size,const void**image,size_t*payload);
struct cpio_parser;
extern void cpio_parser_use_fs_config(struct cpio_parser*parser);

#if defined(INITDATA)&&defined(HAVE_initdata_type)
#define REGISTER_CPIO_VARIANT(_variant) \
	INITDATA(cpio_variant_##_variant,INITDATA_CPIO_VARIANT,&(_variant))
#else
#define REGISTER_CPIO_VARIANT(_variant) \
	static void cpio_variant_register_##_variant(void) __attribute__((constructor));\
	static void cpio_variant_register_##_variant(void){\
		(void)cpio_variant_register(&(_variant));\
	}
#endif

#endif
